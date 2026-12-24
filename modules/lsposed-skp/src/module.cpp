// LSPosed SKP (SKRoot Pro) — unified module.
//  * Registers the LSPosed zygisk shim (loader/arm64-v8a.so) with the
//    SKzygisk Pro host SDK (@skzygisk.pro.host.v1) so that system_server
//    and app processes get the LSPosed callbacks via the shim.
//  * Starts lspd early (before zygote/system_server) with the Android
//    runtime environment imported from init/zygote, applies the SELinux
//    rules LSPosed needs, sets dalvik.vm.dex2oat-flags (LSPosed's
//    Dex2Oat wrapper is skipped), and keeps lspd alive.
#include "kernel_module_kit_umbrella.h"
#include "aarch64_kernel_sym_call_helper.h"

#include <cstring>
#include <cstdint>
#include <string>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/types.h>

static const char* kId = "lsposed";

static std::string lsposed_dir(const char* module_private_dir) {
    std::string b = module_private_dir ? module_private_dir : "";
    while (!b.empty() && b.back() == '/') b.pop_back();
    return b + "/lsposed";
}

static int register_host(const char* module_private_dir) {
    if (!module_private_dir) return -1;
    std::string dir = lsposed_dir(module_private_dir);
    std::string zso = dir + "/loader/arm64-v8a.so";

    int sofd = open(zso.c_str(), O_RDONLY | O_CLOEXEC);
    if (sofd < 0) return -1;
    struct stat st;
    if (fstat(sofd, &st) != 0 || st.st_size < 1024) { close(sofd); return -1; }
    int dirfd = open(dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) { close(sofd); return -1; }

    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) { close(sofd); close(dirfd); return -1; }

    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    static const char kName[] = "skzygisk.pro.host.v1";
    memcpy(sa.sun_path + 1, kName, sizeof(kName) - 1);
    socklen_t salen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(kName) - 1);  // +1 for the leading NUL of the abstract name
    if (connect(s, (struct sockaddr*)&sa, salen) != 0) { close(s); close(sofd); close(dirfd); return -1; }

    struct timeval tv; tv.tv_sec = 5; tv.tv_usec = 0;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    struct __attribute__((packed)) Hdr { char magic[4]; uint32_t ver, type, plen; } hdr;
    memcpy(hdr.magic, "SZH1", 4);
    hdr.ver = 1; hdr.type = 2;
    hdr.plen = (uint32_t)(4 + strlen(kId));

    char cbuf[CMSG_SPACE(sizeof(int) * 2)];
    memset(cbuf, 0, sizeof(cbuf));
    struct msghdr msg; memset(&msg, 0, sizeof(msg));
    struct iovec iov = { &hdr, sizeof(hdr) };
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = cbuf; msg.msg_controllen = sizeof(cbuf);
    struct cmsghdr* cm = CMSG_FIRSTHDR(&msg);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int) * 2);
    int fds[2] = { sofd, dirfd };
    memcpy(CMSG_DATA(cm), fds, sizeof(fds));
    if (sendmsg(s, &msg, 0) != (ssize_t)sizeof(hdr)) { close(s); close(sofd); close(dirfd); return -1; }

    unsigned char payload[64];
    uint32_t idl = (uint32_t)strlen(kId);
    memcpy(payload, &idl, 4);
    memcpy(payload + 4, kId, idl);
    if (send(s, payload, 4 + idl, 0) != (ssize_t)(4 + idl)) { close(s); close(sofd); close(dirfd); return -1; }

    unsigned char rb[64];
    ssize_t rn = recv(s, rb, sizeof(rb), 0);
    if (rn >= 8 && memcmp(rb, "SZH1", 4) == 0 && rb[4] == 1 && rb[5] == 0 && rb[6] == 0 && rb[7] == 0) {
        close(sofd); close(dirfd);
        return s;   // hold the registration socket open
    }
    close(s); close(sofd); close(dirfd);
    return -1;
}

static const char kScriptHead[] = R"SH(#!/system/bin/sh
MODDIR=")SH";
static const char kScriptBody[] = R"SH("
[ -d "$MODDIR" ] || exit 0
BID=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)
FLAG=/data/local/tmp/lspd_early.boot
if [ -n "$BID" ] && [ -f "$FLAG" ] && [ "$(cat "$FLAG" 2>/dev/null)" = "$BID" ]; then
  exit 0
fi
echo "$BID" > "$FLAG" 2>/dev/null

mkdir -p /data/adb/modules /data/adb/lspd 2>/dev/null
ln -sfn "$MODDIR" /data/adb/modules/zygisk_lsposed 2>/dev/null
chmod 755 "$MODDIR/lspd" "$MODDIR/lspctl" "$MODDIR/bin/dex2oat64" "$MODDIR/bin/dex2oat32" 2>/dev/null
chown 0:2000 "$MODDIR/bin/dex2oat64" "$MODDIR/bin/dex2oat32" 2>/dev/null
rm -f /data/local/tmp/daemon.apk /data/local/tmp/manager.apk 2>/dev/null
# Publish the real module dir for zygote companion and an app-readable loader hardlink.
echo "$MODDIR" > /data/local/tmp/lsposed_real_dir.txt 2>/dev/null
chmod 644 /data/local/tmp/lsposed_real_dir.txt 2>/dev/null
# Relabel /data/adb/lspd to shell_data_file so zygote can search/connect without an adb_data_file rule.
chcon u:object_r:shell_data_file:s0 /data/adb 2>/dev/null
chcon -R u:object_r:shell_data_file:s0 /data/adb/lspd 2>/dev/null
WL="$(dirname "$(dirname "$MODDIR")")/wloader"
mkdir -p "$WL" 2>/dev/null
ln -f "$MODDIR/loader/arm64-v8a.so" "$WL/w.so" 2>/dev/null
chmod 755 "$WL" "$WL/w.so" 2>/dev/null
chcon u:object_r:system_file:s0 "$WL" "$WL/w.so" 2>/dev/null
echo "$WL/w.so" > /data/local/tmp/lsposed_loader_path.txt 2>/dev/null
chmod 644 /data/local/tmp/lsposed_loader_path.txt 2>/dev/null
RULE=/data/local/tmp/lsp_execmem.rule
cat > "$RULE" <<'RULEEOF'
allow zygote shell_data_file dir { search read open getattr }
allow zygote shell_data_file sock_file { read write open getattr ioctl }
allow zygote shell_data_file file { read open getattr execute map ioctl }
allow zygote shell_data_file lnk_file { read getattr }
allow zygote shell unix_stream_socket { connectto read write getattr ioctl }
allow system_server shell unix_stream_socket { read write getattr ioctl connectto }
allow system_server zygote fd use
allow system_server shell fd use
allow system_server shell_data_file dir { search read open getattr }
allow system_server shell_data_file file { read open getattr execute map ioctl }
allow shell serial_service service_manager { add find list };
allow system_server shell binder { call transfer };
allow servicemanager shell binder { call transfer };
allow shell serial_service binder { call transfer };
allow system_server serial_service binder { call transfer };
allow system_server apk_data_file file execute
allow system_server apk_data_file file map
RULEEOF
# Temporary execmem for early system_server hook; removed after boot by polclean below.
echo "allow system_server system_server process execmem" >> "$RULE"
POL="$MODDIR/bin/ommega-policy"
POLCLEAN="$MODDIR/bin/polclean"
LOG=/data/local/tmp/lspd_early.log
echo "== lspd_early apply start $(date 2>/dev/null) boot=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null) ctx=$(cat /proc/self/attr/current 2>/dev/null)" >> "$LOG" 2>/dev/null
# ommega-policy 没有内部锁：与 NyaZygisk SKP 脚本共用同一把 mkdir 锁，避免两次
# --live --apply 并发读旧策略、互相覆盖对方刚加的规则。
lock_policy() {
  lk=0
  while ! mkdir /data/local/tmp/skp_policy_apply.lock 2>/dev/null; do
    lk=$((lk+1))
    if [ $lk -ge 150 ]; then rm -rf /data/local/tmp/skp_policy_apply.lock 2>/dev/null; lk=0; fi
    sleep 0.1
  done
}
unlock_policy() { rmdir /data/local/tmp/skp_policy_apply.lock 2>/dev/null; }
apply_rule() {
  [ -r "$1" ] && [ -x "$POL" ] || return 1
  lock_policy
  "$POL" --live --apply "$1" >/dev/null 2>&1
  lrc=$?
  unlock_policy
  echo "   lspd_early apply_rule $1 rc=$lrc" >> "$LOG" 2>/dev/null
  return $lrc
}
apply_rule "$RULE"

# After boot completes, remove system_server execmem and apk_data_file execute from the live policy
# (keeps other rules such as Ommega's). No re-apply of those rules.
(
  i=0
  while [ $i -lt 900 ]; do
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] && break
    sleep 1; i=$((i+1))
  done
  sleep 8
  if [ -x "$POL" ] && [ -x "$POLCLEAN" ]; then
    cat /sys/fs/selinux/policy > /data/local/tmp/LSPosedSKP_live_clean_in.bin 2>/dev/null
    if "$POLCLEAN" /data/local/tmp/LSPosedSKP_live_clean_in.bin /data/local/tmp/LSPosedSKP_policy_clean.bin >/dev/null 2>&1; then
      lock_policy
      "$POL" --live --load /data/local/tmp/LSPosedSKP_policy_clean.bin >/dev/null 2>&1
      unlock_policy
    fi
  fi
) &

rm -rf /data/local/tmp/lsposed_new 2>/dev/null
if cp -r "$MODDIR" /data/local/tmp/lsposed_new 2>/dev/null; then
  rm -rf /data/local/tmp/lsposed 2>/dev/null
  mv /data/local/tmp/lsposed_new /data/local/tmp/lsposed 2>/dev/null
  chmod -R a+rX /data/local/tmp/lsposed 2>/dev/null
fi

import_env() {
  f="$1"
  [ -r "$f" ] || return 1
  tmp="/data/local/tmp/lspd_env.$$"
  tr '\0' '\n' < "$f" > "$tmp" 2>/dev/null || { rm -f "$tmp"; return 1; }
  while IFS= read -r kv; do
    case "$kv" in
      BOOTCLASSPATH=*|DEX2OATBOOTCLASSPATH=*|ANDROID_ROOT=*|ANDROID_DATA=*|ANDROID_ART_ROOT=*|ANDROID_I18N_ROOT=*|ANDROID_TZDATA_ROOT=*|ANDROID_ICU_DATA=*|ANDROID_ASSETS=*|ANDROID_STORAGE=*|ASEC_MOUNTPOINT=*|ANDROID_CONSOLE_LOGLEVEL=*|SYSTEMSERVERCLASSPATH=*|STANDALONE_SYSTEMSERVER_JARS=*)
        export "$kv" ;;
    esac
  done < "$tmp"
  rm -f "$tmp"
  return 0
}
import_env /proc/1/environ
if [ -z "$BOOTCLASSPATH" ]; then
  for z in $(pidof zygote64 2>/dev/null) $(pidof zygote 2>/dev/null); do
    import_env "/proc/$z/environ"
    [ -n "$BOOTCLASSPATH" ] && break
  done
fi
if [ -z "$BOOTCLASSPATH" ]; then
  BC=$( { strings -n 5 /apex/com.android.art/etc/classpaths/bootclasspath.pb; strings -n 5 /system/etc/classpaths/bootclasspath.pb; } 2>/dev/null | sed -n 's#^[^/]*\(/.*\.jar\)$#\1#p' | uniq | paste -sd: - )
  [ -n "$BC" ] && export BOOTCLASSPATH="$BC" DEX2OATBOOTCLASSPATH="$BC"
fi
[ -n "$ANDROID_ROOT" ] || export ANDROID_ROOT=/system
[ -n "$ANDROID_DATA" ] || export ANDROID_DATA=/data
[ -n "$ANDROID_ART_ROOT" ] || export ANDROID_ART_ROOT=/apex/com.android.art
[ -n "$ANDROID_I18N_ROOT" ] || export ANDROID_I18N_ROOT=/apex/com.android.i18n
[ -n "$ANDROID_TZDATA_ROOT" ] || export ANDROID_TZDATA_ROOT=/apex/com.android.tzdata
[ -n "$ANDROID_ICU_DATA" ] || export ANDROID_ICU_DATA=/apex/com.android.i18n/etc/icu
export PATH=/system/bin:/system/xbin:/vendor/bin:/apex/com.android.runtime/bin:/apex/com.android.art/bin:/apex/com.android.i18n/bin

cd "$MODDIR" || exit 0

while true; do
  if pidof lspd >/dev/null 2>&1; then
    sleep 2
    continue
  fi
  /system/bin/sh "$MODDIR/lspd" >/dev/null 2>&1
  sleep 2
done
)SH";

static const char* kScript = "/data/local/tmp/lspd_early.sh";

static void write_script(const char* module_private_dir) {
    std::string path = lsposed_dir(module_private_dir);
    std::string script = kScriptHead + path + kScriptBody;
    int fd = open(kScript, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0) return;
    size_t len = script.size();
    const char* p = script.data();
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) break;
        p += n; len -= (size_t)n;
    }
    close(fd);
    chmod(kScript, 0755);
}

// ---- SELinux seqno 修复 -----------------------------------------------------
// ommega-policy --live --apply 重载策略后，内核 selinux_policy_commit 会：
//   * selinux_policy.latest_granting 1 -> 2（/sys/fs/selinux/access 返回的 avd.seqno）
//   * 提交末尾 selinux_notify_policy_change(seqno=2) 里
//       avc_ss_reset(2)                       -> avc_cache.latest_notif = 2
//       selinux_status_update_policyload(2)   -> /sys/fs/selinux/status 页 policyload = 2
// 较新的用户态 libselinux 发现 /access 返回的 avd.seqno < 自己的 latest_notif
// （取自 status 页 policyload）时，记 "seqno 1 < latest_notif 2" 并把访问判为失败，
// 导致 init 设属性、servicemanager addService 被拒、system_server 崩溃。
//
// 复位必须让三处一致：status 页 policyload、latest_granting、avc.latest_notif。
// 注意竞态：内核 commit 先设 latest_granting=2 并换 policy 指针，之后才
// synchronize_rcu() 再 notify(2)。如果在 notify 之前把三处改成 1，notify 会把
// status 页/avc 又写回 2（而 latest_granting 已是 1）。所以循环必须每次都比对三处，
// 只要任一处不是 1（或 >1）就再次复位，直到 notify 结束、三处稳定为 1。
static uint32_t read_status_policyload_file() {
    int fd = open("/sys/fs/selinux/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0xffffffffu;
    unsigned char b[32] = {0};
    ssize_t n = read(fd, b, sizeof b);
    close(fd);
    if (n < 16) return 0xffffffffu;
    uint32_t pl = 0;
    memcpy(&pl, b + 12, 4);
    return pl;
}

struct SeqLoc {
    bool resolved = false, ok = false;
    uint64_t state_addr = 0, avc_addr = 0;
    uint32_t pol_off = 0, lg_off = 0, avc_off = 0, notif_off = 0;
};
static SeqLoc g_seq;

static bool seq_resolve() {
    if (g_seq.resolved) return g_seq.ok;
    g_seq.resolved = true;
    uint64_t a = 0, b = 0;
    if (is_failed(kernel_module::kallsyms_lookup_name("selinux_state", a)) || !a) {
        return false;
    }
    g_seq.state_addr = a;
    if (!is_failed(kernel_module::kallsyms_lookup_name("selinux_avc", b)) && b) g_seq.avc_addr = b;
    if (is_failed(kernel_module::btf_resolve_member_offset("selinux_state", "policy", g_seq.pol_off))) {
        return false;
    }
    if (is_failed(kernel_module::btf_resolve_member_offset("selinux_policy", "latest_granting", g_seq.lg_off))) {
        return false;
    }
    if (g_seq.avc_addr) {
        if (is_failed(kernel_module::btf_resolve_member_offset("selinux_avc", "avc_cache", g_seq.avc_off)) ||
            is_failed(kernel_module::btf_resolve_member_offset("avc_cache", "latest_notif", g_seq.notif_off))) {
            g_seq.avc_addr = 0;
        }
    }
    g_seq.ok = true;
    return true;
}

static bool seq_read(uint32_t &lg, uint32_t &nb) {
    if (!seq_resolve()) return false;
    uint64_t pol = 0;
    if (is_failed(kernel_module::read_kernel_mem(g_seq.state_addr + g_seq.pol_off, &pol, 8)) || !pol) return false;
    if (is_failed(kernel_module::read_kernel_mem(pol + g_seq.lg_off, &lg, 4))) return false;
    nb = 0xffffffffu;
    if (g_seq.avc_addr) {
        if (is_failed(kernel_module::read_kernel_mem(g_seq.avc_addr + g_seq.avc_off + g_seq.notif_off, &nb, 4)))
            nb = 0xffffffffu;
    }
    return true;
}

static bool call_kernel_status_update_policyload(uint32_t seqno) {
    aarch64_asm_ctx ctx = init_aarch64_asm();
    auto a = ctx.assembler();
    kernel_module::arm64_module_asm_func_start(a);
    KModErr err = Aarch64KernelSymCallHelper::callNameAuto(
        a, "selinux_status_update_policyload",
        Aarch64KernelSymCallHelper::NeedReturnX0::Yes,
        Arm64Arg::U32(seqno));
    if (is_failed(err)) return false;
    kernel_module::arm64_module_asm_func_end(a);
    std::vector<uint8_t> code = aarch64_asm_to_bytes(a);
    if (code.empty()) return false;
    uint64_t result = 0;
    KModErr e = kernel_module::execute_kernel_asm_func(code, result);
    return !is_failed(e);
}

// ---- 防止用户态 libselinux 看到 policyload=2（Android 17 的 libselinux 只升不降）----
// 在策略重载的 notify 阶段，内核调用 selinux_status_update_policyload(seqno=2)
// 把 /sys/fs/selinux/status 页的 policyload 设为 2。若任何用户进程（如 servicemanager）
// 在这个瞬间调用了 selinux_status_updated()，其内部 latest_notif 会升到 2 且永不回退；
// 之后我们把 latest_granting 写回 1，内核 /access 返回 seqno=1 < latest_notif=2，
// 用户态 libselinux 会把所有访问判定为失败（"SELinux denied for service."）。
// 因此必须在策略重载之前，把该内核函数入口 hook 住。不仅要把参数固定为 1，
// 还要让状态页保持内核初始值（version=1, sequence=0, policyload=0）：
// Duck Detector 的 DirtySepolicy 对 6.6 内核的初始基线要求 sequence=0/policyload=0，
// 只要该函数运行过一次（即使 seqno=1），状态页会变成 sequence=2/policyload=1，
// 就会被判为 Non-initial status counters → DirtySepolicy WARNING。
// 所以 before-hook 直接跳过原函数（continue_original=false）：状态页永远停留在
// 首次读取时分配出的初始值（sequence=0, policyload=0），用户态 libselinux 的
// latest_notif 也永远保持 0，不会与 latest_granting=1 产生 seqno < latest_notif。
// selinux_notify_policy_change 的其余动作（avc_ss_reset、netlink 通知等）照常执行，
// latest_granting / 内核 avc.latest_notif 仍由 fix_policy_seqno 写回 1。
static kernel_module::HookHandle g_policyload_hook = nullptr;

static bool install_policyload_hook() {
    if (g_policyload_hook) return true;
    uint64_t addr = 0;
    if (is_failed(kernel_module::kallsyms_lookup_name("selinux_status_update_policyload", addr)) || !addr) {
        return false;
    }
    aarch64_asm_ctx ctx = init_aarch64_asm();
    auto a = ctx.assembler();
    kernel_module::arm64_before_hook_start(a);
    a->mov(asmjit::a64::w(0), 0);
    kernel_module::arm64_before_hook_end(a, false);
    std::vector<uint8_t> code = aarch64_asm_to_bytes(a);
    if (code.empty()) { return false; }
    KModErr e = kernel_module::install_kernel_function_before_hook(addr, code, &g_policyload_hook);
    if (is_failed(e) || !g_policyload_hook) {
        g_policyload_hook = nullptr;
        return false;
    }
    return true;
}

static bool fix_policy_seqno() {
    uint32_t lg = 0, nb = 0;
    if (!seq_read(lg, nb)) return false;
    uint32_t pl = read_status_policyload_file();
    (void)pl;
    if (g_policyload_hook) {
        // 状态页更新已被 hook 屏蔽（保持初始 sequence=0 / policyload=0）；
        // 只需把 latest_granting / 内核 avc.latest_notif 写回 1。
        if (lg == 1 && (nb == 0xffffffffu || nb <= 1)) return false;
        uint64_t pol = 0;
        if (is_failed(kernel_module::read_kernel_mem(g_seq.state_addr + g_seq.pol_off, &pol, 8)) || !pol) return false;
        uint32_t one = 1;
        if (lg != 1) kernel_module::write_kernel_mem(pol + g_seq.lg_off, &one, 4);
        if (g_seq.avc_addr && nb != 0xffffffffu && nb > 1)
            kernel_module::write_kernel_mem(g_seq.avc_addr + g_seq.avc_off + g_seq.notif_off, &one, 4);
        return true;
    }
    // 旧逻辑（无 hook 兜底；有竞争风险）：
    bool settled_at_new = (lg > 1) &&
        (nb == 0xffffffffu || nb == lg) &&
        (pl == 0xffffffffu || pl == 0 || pl == lg);
    bool leftover_bad = (lg == 1) && ((pl != 0xffffffffu && pl > 1) || (nb != 0xffffffffu && nb > 1));
    if (!settled_at_new && !leftover_bad) return false;

    uint64_t pol = 0;
    if (is_failed(kernel_module::read_kernel_mem(g_seq.state_addr + g_seq.pol_off, &pol, 8)) || !pol) return false;

    call_kernel_status_update_policyload(1);
    uint32_t one = 1;
    if (lg != 1) kernel_module::write_kernel_mem(pol + g_seq.lg_off, &one, 4);
    if (g_seq.avc_addr && nb != 0xffffffffu && nb > 1)
        kernel_module::write_kernel_mem(g_seq.avc_addr + g_seq.avc_off + g_seq.notif_off, &one, 4);
    return true;
}

int skroot_module_main(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    if (!module_private_dir) return 0;

    // Single background child; inside it fork the script runner and keep the
    // host registration socket open here.
    pid_t pid = fork();
    if (pid != 0) return 0;

    setsid();
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }

    // Install the policyload hook BEFORE the script reloads SELinux policy.
    install_policyload_hook();
    pid_t sc = fork();
    if (sc == 0) {
        setsid();
        int dn1 = open("/dev/null", O_RDWR);
        if (dn1 >= 0) { dup2(dn1, 0); dup2(dn1, 1); dup2(dn1, 2); if (dn1 > 2) close(dn1); }
        write_script(module_private_dir);
        execl("/system/bin/sh", "sh", kScript, (char*)nullptr);
        _exit(0);
    }

    // Reset SELinux policy seqno after the early script applies our rules
    // (ommega-policy reload bumps latest_granting; Duck reports DirtySepolicy).
    pid_t q = fork();
    if (q == 0) {
        setsid();
        int dn2 = open("/dev/null", O_RDWR);
        if (dn2 >= 0) { dup2(dn2, 0); dup2(dn2, 1); dup2(dn2, 2); if (dn2 > 2) close(dn2); }
        // 立刻开始轮询：ommega-policy 重载后尽快复位（前 20 秒 20ms 间隔），之后 2 秒一次常驻。
        for (int i = 0; i < 6000; i++) { fix_policy_seqno(); usleep(20000); }
        for (;;) { fix_policy_seqno(); sleep(2); }
    }

    int s = -1;
    for (int i = 0; i < 60; i++) {
        s = register_host(module_private_dir);
        if (s >= 0) { break; }
        sleep(2);
    }
    if (s < 0) { _exit(0); }
    for (;;) pause();
}

SKROOT_MODULE_NAME("LSPosed SKP")
SKROOT_MODULE_VERSION("2.2.3 (7983) skp.31")
SKROOT_MODULE_DESC("LSPosed SKP：Zygisk v5 适配 + 早期启动 lspd + SELinux 规则")
SKROOT_MODULE_AUTHOR("LSPosed / skp +ㅤ⁧~喵⁧")
SKROOT_MODULE_ID32("LSPosedSKP20261220aZ9xK7mP3vR8tW")
