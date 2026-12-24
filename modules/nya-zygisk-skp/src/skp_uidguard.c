// skp_uidguard v3 — keep the kernel time_in_state BPF maps clean.
//
// Root cause (2026-12-23): SKRoot's su cred switch occasionally leaves a task
// whose cred->uid reads back as a random 32-bit value for a few ms.  The BPF
// programs attached to sched_switch call bpf_get_current_uid_gid() and store
// that garbage as a key in:
//   map_timeInState_uid_time_in_state_map  (PERCPU_HASH, key 8, val 256)
//   map_timeInState_uid_concurrent_times_map (PERCPU_HASH, key 8, val 128)
//   map_timeInState_uid_last_update_map    (HASH, key 4, val 8)
// BatteryStats (KernelCpuUidBpfTimeInStateReader) opens those pinned maps at
// startup and reads them periodically; a garbage key makes it create a phantom
// uid entry, then AppBatteryTracker.checkBatteryUsageStats() calls
// getPackagesForUid(garbage) -> IllegalArgumentException("Invalid userId")
// inside system_server.
//
// v1/v2 (100 ms polling + delete) still lost the race: the garbage key is
// re-written a few ms later and system_server may sample in that window.
//
// v3: sanitized mirror maps.  On startup (before zygote/system_server start)
// we create clean copies of the three maps and swap the pinned paths so that
// /sys/fs/bpf/cputimeinstate/map_timeInState_uid_* now point at our mirrors.
// The original maps are re-pinned under skp_orig_* and stay owned by the kernel
// BPF programs.  A background loop copies only sane keys (uid < 1000000) and
// their values from the originals into the mirrors every 500 ms, and keeps
// deleting garbage keys from the originals (protects any reader that still
// holds an fd to the original map from before the swap).
#define _GNU_SOURCE
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/resource.h>
#include <linux/bpf.h>

#define MAX_UID 1000000u
#define KEY_MAX 16
#define VALUE_MAX (256 * 64)
#define NMAPS 3

static const char *kMain[NMAPS] = {
    "/sys/fs/bpf/cputimeinstate/map_timeInState_uid_time_in_state_map",
    "/sys/fs/bpf/cputimeinstate/map_timeInState_uid_concurrent_times_map",
    "/sys/fs/bpf/cputimeinstate/map_timeInState_uid_last_update_map",
};
static const char *kOrig[NMAPS] = {
    "/sys/fs/bpf/cputimeinstate/skp_orig_uid_time_in_state_map",
    "/sys/fs/bpf/cputimeinstate/skp_orig_uid_concurrent_times_map",
    "/sys/fs/bpf/cputimeinstate/skp_orig_uid_last_update_map",
};

struct mctx {
    int orig_fd;
    int mirror_fd;
    uint32_t type, key_size, value_size, max_entries, map_flags;
    char name[BPF_OBJ_NAME_LEN];
};
static struct mctx g_m[NMAPS];
static int g_logfd = -1;
static int g_ncpu = 8;

static int bpf_call(enum bpf_cmd cmd, union bpf_attr *attr)
{
    return (int)syscall(__NR_bpf, cmd, attr, sizeof(*attr));
}

static void logline(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_logfd >= 0 && n > 0) (void)write(g_logfd, buf, (size_t)n);
}

static void log_rotate(void)
{
    struct stat st;
    if (g_logfd >= 0 && fstat(g_logfd, &st) == 0 && st.st_size > 262144) {
        close(g_logfd);
        g_logfd = open("/data/local/tmp/skp_uidguard.log",
                       O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    }
}

static int obj_get(const char *path)
{
    union bpf_attr a;
    memset(&a, 0, sizeof(a));
    a.pathname = (uint64_t)(uintptr_t)path;
    return bpf_call(BPF_OBJ_GET, &a);
}

static int obj_pin(int fd, const char *path)
{
    union bpf_attr a;
    memset(&a, 0, sizeof(a));
    a.pathname = (uint64_t)(uintptr_t)path;
    a.bpf_fd = fd;
    return bpf_call(BPF_OBJ_PIN, &a);
}

static int map_info(int fd, struct bpf_map_info *info)
{
    union bpf_attr a;
    memset(info, 0, sizeof(*info));
    memset(&a, 0, sizeof(a));
    a.info.bpf_fd = fd;
    a.info.info_len = sizeof(*info);
    a.info.info = (uint64_t)(uintptr_t)info;
    return bpf_call(BPF_OBJ_GET_INFO_BY_FD, &a);
}

/* returns fd of the original kernel map, sets up mirror + swap if needed */
static int setup_map(int i)
{
    struct mctx *m = &g_m[i];
    int orig = -1;
    int already = (access(kOrig[i], F_OK) == 0);

    if (already) {
        orig = obj_get(kOrig[i]);
        if (orig < 0) return -1;
        m->mirror_fd = obj_get(kMain[i]);
        if (m->mirror_fd < 0) {
            logline("[uidguard] map %d: main pin not a mirror, reopening orig\n", i);
            m->mirror_fd = -1;
        }
    } else {
        orig = obj_get(kMain[i]);
        if (orig < 0) return -1;
    }
    struct bpf_map_info info;
    if (map_info(orig, &info) < 0) { close(orig); return -1; }
    m->type = info.type; m->key_size = info.key_size; m->value_size = info.value_size;
    m->max_entries = info.max_entries; m->map_flags = info.map_flags;
    memcpy(m->name, info.name, BPF_OBJ_NAME_LEN);
    m->orig_fd = orig;

    if (!already) {
        /* keep original reachable for future uidguard runs */
        if (obj_pin(orig, kOrig[i]) != 0) {
            logline("[uidguard] map %d: pin orig failed errno=%d, fallback to poll-only\n", i, errno);
            return 0;
        }
        chmod(kOrig[i], 0600);
        union bpf_attr a;
        memset(&a, 0, sizeof(a));
        a.map_type = m->type;
        a.key_size = m->key_size;
        a.value_size = m->value_size;
        a.max_entries = m->max_entries;
        a.map_flags = m->map_flags;
        memcpy(a.map_name, m->name, BPF_OBJ_NAME_LEN);
        int mfd = bpf_call(BPF_MAP_CREATE, &a);
        if (mfd < 0) {
            logline("[uidguard] map %d: mirror create failed errno=%d, fallback to poll-only\n", i, errno);
            return 0;
        }
        m->mirror_fd = mfd;
        unlink(kMain[i]);
        if (obj_pin(mfd, kMain[i]) != 0) {
            logline("[uidguard] map %d: pin mirror failed errno=%d, restoring orig pin\n", i, errno);
            obj_pin(orig, kMain[i]);
            close(mfd); m->mirror_fd = -1;
            return 0;
        }
        chown(kMain[i], 0, 1000);
        chmod(kMain[i], 0666);
        logline("[uidguard] map %d: mirror installed (type=%u key=%u val=%u max=%u name=%s)\n",
                i, m->type, m->key_size, m->value_size, m->max_entries, m->name);
    }
    return 0;
}

/* iterate orig map: log/delete garbage; optionally sync sane entries to mirror */
static int sweep(int i, int sync)
{
    struct mctx *m = &g_m[i];
    if (m->orig_fd < 0) return 0;
    unsigned char key[KEY_MAX], nxt[KEY_MAX];
    static unsigned char vbuf[VALUE_MAX];
    static unsigned char mbuf[VALUE_MAX];
    uint32_t ks = m->key_size;
    int have = 0, del = 0;
    union bpf_attr a;

    for (;;) {
        memset(&a, 0, sizeof(a));
        a.map_fd = m->orig_fd;
        a.key = have ? (uint64_t)(uintptr_t)key : 0;
        a.next_key = (uint64_t)(uintptr_t)nxt;
        if (bpf_call(BPF_MAP_GET_NEXT_KEY, &a) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        memcpy(key, nxt, ks);
        have = 1;
        uint32_t uid;
        memcpy(&uid, key, sizeof(uid));
        if (uid >= MAX_UID) {
            memset(&a, 0, sizeof(a));
            a.map_fd = m->orig_fd;
            a.key = (uint64_t)(uintptr_t)key;
            if (bpf_call(BPF_MAP_DELETE_ELEM, &a) == 0) {
                del++;
                logline("[uidguard] deleted map=%d uid=%u (0x%08x)\n", i, uid, uid);
            }
            continue;
        }
        if (!sync || m->mirror_fd < 0) continue;
        memset(&a, 0, sizeof(a));
        a.map_fd = m->orig_fd;
        a.key = (uint64_t)(uintptr_t)key;
        a.value = (uint64_t)(uintptr_t)vbuf;
        if (bpf_call(BPF_MAP_LOOKUP_ELEM, &a) < 0) continue;
        memset(&a, 0, sizeof(a));
        a.map_fd = m->mirror_fd;
        a.key = (uint64_t)(uintptr_t)key;
        a.value = (uint64_t)(uintptr_t)mbuf;
        int has = (bpf_call(BPF_MAP_LOOKUP_ELEM, &a) == 0);
        uint32_t cmp = m->value_size * ((m->type == BPF_MAP_TYPE_PERCPU_HASH) ? (uint32_t)g_ncpu : 1u);
        if (cmp > VALUE_MAX) cmp = VALUE_MAX;
        if (has && memcmp(vbuf, mbuf, cmp) == 0) continue;
        memset(&a, 0, sizeof(a));
        a.map_fd = m->mirror_fd;
        a.key = (uint64_t)(uintptr_t)key;
        a.value = (uint64_t)(uintptr_t)vbuf;
        a.flags = 0;
        (void)bpf_call(BPF_MAP_UPDATE_ELEM, &a);
    }
    /* drop mirror keys that no longer exist in the original */
    if (sync && m->mirror_fd >= 0) {
        unsigned char mkey[KEY_MAX], mnxt[KEY_MAX];
        int mh = 0;
        for (;;) {
            memset(&a, 0, sizeof(a));
            a.map_fd = m->mirror_fd;
            a.key = mh ? (uint64_t)(uintptr_t)mkey : 0;
            a.next_key = (uint64_t)(uintptr_t)mnxt;
            if (bpf_call(BPF_MAP_GET_NEXT_KEY, &a) < 0) break;
            memcpy(mkey, mnxt, ks);
            mh = 1;
            memset(&a, 0, sizeof(a));
            a.map_fd = m->orig_fd;
            a.key = (uint64_t)(uintptr_t)mkey;
            a.value = (uint64_t)(uintptr_t)vbuf;
            if (bpf_call(BPF_MAP_LOOKUP_ELEM, &a) < 0 && errno == ENOENT) {
                memset(&a, 0, sizeof(a));
                a.map_fd = m->mirror_fd;
                a.key = (uint64_t)(uintptr_t)mkey;
                (void)bpf_call(BPF_MAP_DELETE_ELEM, &a);
            }
        }
    }
    return del;
}

int main(void)
{
    struct rlimit rl = { RLIM_INFINITY, RLIM_INFINITY };
    setrlimit(RLIMIT_MEMLOCK, &rl);
    g_logfd = open("/data/local/tmp/skp_uidguard.log",
                   O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    { long nc = sysconf(_SC_NPROCESSORS_CONF); if (nc > 0 && nc <= 64) g_ncpu = (int)nc; }
    for (int i = 0; i < NMAPS; i++) { g_m[i].orig_fd = -1; g_m[i].mirror_fd = -1; }
    logline("[uidguard] start pid=%d\n", (int)getpid());

    /* maps may not be pinned yet if we run extremely early: retry a bit */
    for (int attempt = 0; attempt < 50; attempt++) {
        int ok = 0;
        for (int i = 0; i < NMAPS; i++) {
            if (g_m[i].orig_fd < 0) {
                if (setup_map(i) == 0) ok++;
            } else ok++;
        }
        if (ok == NMAPS) break;
        usleep(100 * 1000);
    }
    for (int i = 0; i < NMAPS; i++)
        logline("[uidguard] map %d orig_fd=%d mirror_fd=%d key=%u val=%u\n", i,
                g_m[i].orig_fd, g_m[i].mirror_fd, g_m[i].key_size, g_m[i].value_size);

    long tick = 0;
    for (;;) {
        /* fast garbage sweep: map 2 (small HASH, key=uid) catches new bad uids */
        sweep(2, 0);
        if ((tick % 20) == 0) {
            /* full sweep + mirror sync every 20 ticks (500 ms) */
            sweep(0, 1);
            sweep(1, 1);
            sweep(2, 1);
        }
        /* also scan map0/1 for garbage every 5 ticks (125 ms) */
        else if ((tick % 5) == 0) {
            sweep(0, 0);
            sweep(1, 0);
        }
        tick++;
        log_rotate();
        usleep(25 * 1000);
    }
    return 0;
}
