// NyaZygisk SKP — NyaZygisk v2.7.2 (508) ported to SKRoot Pro.
// Route A: wrapper module that launches the official NyaZygisk prebuilt
// binaries (zygiskd / zygisk-ptrace64 / libzygisk.so) as a root background
// service, publishes the LSPosed module dir under /data/adb/modules so that
// NyaZygisk's Zygisk v5 loader picks it up, and applies NyaZygisk's SELinux
// rules before the monitor starts.
#include "kernel_module_kit_umbrella.h"
#include <cstdio>
#include <cstring>
#include <unistd.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdlib.h>
#include <sys/types.h>

static const char* kScriptPath = "/data/local/tmp/nyaz_skp_boot.sh";

static const char kScript[] = R"NYAZ(#!/system/bin/sh
MODDIR="$1"
WORK=/data/system_de/0/.nz
LOG=/data/local/tmp/nyaz_skp_boot.log
rm -f "$LOG" 2>/dev/null
exec >>"$LOG" 2>&1
echo "== nyaz_skp_boot start $(date 2>/dev/null) boot=$(cat /proc/sys/kernel/random/boot_id 2>/dev/null)"
echo "   moddir=$MODDIR ctx=$(cat /proc/self/attr/current 2>/dev/null)"
# 兜底 watchdog：无论脚本卡在哪一步，45s 后若 zygote 仍处于 SIGSTOP 就强制拉起来，
# 保证最坏情况只是“本次开机 zygisk 没注入”，而不是卡二屏。
(
  sleep 45
  WZ=$(cat /data/local/tmp/nyaz_zygote_stop.pid 2>/dev/null)
  if [ -n "$WZ" ] && [ -d "/proc/$WZ" ] && grep -aq '^State:[[:space:]]*T' "/proc/$WZ/status" 2>/dev/null; then
    echo "   watchdog: zygote $WZ still stopped after 45s, resuming"
    kill -CONT "$WZ" 2>/dev/null
  fi
) &
POL="$MODDIR/bin/ommega-policy"
# ommega-policy 没有内部锁：两个模块脚本并发 --live --apply 时，后完成的那次会基于旧策略
# 重建并覆盖对方刚加进去的规则。用 mkdir 锁串行化（lspd_early.sh 用同一把锁）。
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
  rc=$?
  unlock_policy
  echo "   apply_rule $1 rc=$rc"
  return $rc
}
find_zygote() {
  ZPF=$(cat /data/local/tmp/nyaz_zygote_stop.pid 2>/dev/null)
  if [ -n "$ZPF" ] && [ -d "/proc/$ZPF" ]; then echo "$ZPF"; return; fi
  pidof zygote64 2>/dev/null | awk '{print $1}'
}
# 带硬超时的 zygisk-ptrace64 调用：任何 ptrace 卡死都不能把 zygote 永久留在 SIGSTOP（卡二屏）。
# 用法: trace_limited <0.1s tick 上限> <命令...>；结果写入 $OUT / $TRC。
trace_limited() {
  _lim=$1; shift
  _outf=/data/local/tmp/nyaz_trace.out
  rm -f "$_outf"
  "$@" >"$_outf" 2>&1 &
  _tp=$!
  _tw=0
  while [ $_tw -lt $_lim ]; do
    kill -0 "$_tp" 2>/dev/null || break
    sleep 0.1; _tw=$((_tw+1))
  done
  _tk=0
  if kill -0 "$_tp" 2>/dev/null; then
    echo "   trace pid $_tp exceeded ${_lim}00ms, killing"
    kill -KILL "$_tp" 2>/dev/null
    _tk=1
  fi
  wait "$_tp" 2>/dev/null; TRC=$?
  [ $_tk = 1 ] && TRC=124
  OUT=$(cat "$_outf" 2>/dev/null)
  rm -f "$_outf"
}
rm -f /data/local/tmp/nyaz_release 2>/dev/null
[ -d "$MODDIR" ] || exit 1
PATH="$MODDIR/bin:/system/bin:/system/xbin:/vendor/bin:$PATH"
export PATH
chmod 755 "$MODDIR/bin/zygiskd64" "$MODDIR/bin/zygisk-ptrace64" "$MODDIR/bin/magisk" "$MODDIR/bin/ommega-policy" 2>/dev/null
chmod 755 "$MODDIR/bin/skp_uidguard" 2>/dev/null
chmod 644 "$MODDIR/lib64/"*.so 2>/dev/null

# uidguard: SKRoot 的 su 在切 cred 的瞬间，某些任务的 cred->uid 会短暂读到随机数，
# sched_switch 上的 BPF time_in_state 程序把它当 uid 写进 uid_time_in_state_map 等表；
# BatteryStats 读到后建出假 uid 条目，AppBatteryTracker.checkBatteryUsageStats() 调
# getPackagesForUid(uid) 时抛 IllegalArgumentException: Invalid userId N → system_server 崩、
# 软重启。uidguard 持续把这些非法 uid 的 key 删掉（每 100ms 扫一遍）。
if [ -x "$MODDIR/bin/skp_uidguard" ] && ! pidof skp_uidguard >/dev/null 2>&1; then
  nohup "$MODDIR/bin/skp_uidguard" >/dev/null 2>&1 &
  echo "   uidguard started pid=$(pidof skp_uidguard 2>/dev/null)"
fi

# aaalspfix helper module (loaded before zygisk_lsposed)
FIXSRC="$MODDIR/aaalspfix"
FIXDST=/data/adb/modules/aaalspfix
if [ -f "$FIXSRC/zygisk/arm64-v8a.so" ]; then
  mkdir -p /data/adb/modules "$FIXDST/zygisk" 2>/dev/null
  cp -f "$FIXSRC/zygisk/arm64-v8a.so" "$FIXDST/zygisk/arm64-v8a.so" 2>/dev/null
  cp -f "$FIXSRC/module.prop" "$FIXDST/module.prop" 2>/dev/null
  chmod 755 "$FIXDST" "$FIXDST/zygisk" 2>/dev/null
  chmod 644 "$FIXDST/module.prop" 2>/dev/null
  chmod 755 "$FIXDST/zygisk/arm64-v8a.so" 2>/dev/null
  chcon -R u:object_r:adb_data_file:s0 "$FIXDST" 2>/dev/null
fi

mkdir -p /data/adb/modules 2>/dev/null
LP="$(dirname "$MODDIR")/LSPosedSKP20261220aZ9xK7mP3vR8tW/lsposed"
if [ -f "$LP/zygisk/arm64-v8a.so" ]; then ln -sfn "$LP" /data/adb/modules/zygisk_lsposed 2>/dev/null; fi

# 其它带 zygisk/arm64-v8a.so 的 SKRoot 模块（如 SKdevice_faker Pro：标准 zygisk_module_entry）
# 也挂到 /data/adb/modules 下，让 NyaZygisk 的 zygisk 加载器能加载它（和 zygisk_lsposed 同一机制）。
# 标准 Zygisk 模块用 api->getModuleDir() 拿到 /data/adb/modules/<id> 的 fd，再以
# openat(fd, "config/config.toml")、openat(fd, "data/...") 读自己的配置与数据；SKRoot 模块的
# 真实文件在 $(dirname "$MODDIR")/<id>/ 下，所以这里把 config/data/cache 软链进挂载目录，
# 并把标签改成 zygote 可读的 system_file（SKdevice_faker Pro 适配我们的 zygisk 模块靠这个）。
# 找不到就不做；模块目录名即 id。
for zd in "$(dirname "$MODDIR")"/*/; do
  [ -f "$zd/zygisk/arm64-v8a.so" ] || continue
  zn=$(basename "$zd")
  zt=/data/adb/modules/$zn
  mkdir -p "$zt" 2>/dev/null
  if [ ! -f "$zt/module.prop" ]; then
    if [ -f "$zd/module.prop" ]; then
      cp -f "$zd/module.prop" "$zt/module.prop" 2>/dev/null
    else
      printf 'id=%s\nname=%s\nversion=v1\nversionCode=1\nauthor=SKRoot\n' "$zn" "$zn" > "$zt/module.prop" 2>/dev/null
    fi
  fi
  ln -sfn "$zd/zygisk" "$zt/zygisk" 2>/dev/null
  for sub in config data cache; do
    ln -sfn "$zd/$sub" "$zt/$sub" 2>/dev/null
  done
  chmod 755 "$zt" 2>/dev/null
  chmod 644 "$zt/module.prop" 2>/dev/null
  # zygote 读真实目录需要 system_file 标签（/data/adb 挂载目录同步改，防 SELinux 拒绝）
  sroot=$(dirname "$(dirname "$zd")")
  chcon u:object_r:system_file:s0 "$sroot" "$(dirname "$zd")" 2>/dev/null
  chcon -R u:object_r:system_file:s0 "$zd" "$zt" 2>/dev/null
  echo "   zygisk module exposed: $zn"
done

# ===== FAST PATH: hook zygote64 BEFORE system_server forks =====
# 规则要在 zygiskd 启动 monitor（给 PID 1 注入 libsys_bridge）之前生效：
# monitor 拦住 init 的子进程 exec 时，域跃迁会走内核 selinux_bprm_creds_for_exec()
# 的 LSM_UNSAFE_PTRACE 检查（需要 <tracer 域> -> <跃迁后域> 的 process:ptrace）。
cp -f "$MODDIR/sepolicy.rule" /data/local/tmp/nyaz_skp_sepolicy.rule 2>/dev/null
chmod 644 /data/local/tmp/nyaz_skp_sepolicy.rule 2>/dev/null
apply_rule /data/local/tmp/nyaz_skp_sepolicy.rule

"$MODDIR/bin/zygiskd64" --workdir "$WORK" stage post-fs-data >/dev/null 2>&1
echo "   stage post-fs-data rc=$?"

chmod 711 "$WORK" "$WORK/lib64" 2>/dev/null
chmod 644 "$WORK/lib64/"*.so 2>/dev/null
chcon -R u:object_r:shell_data_file:s0 "$WORK" 2>/dev/null

cp -f "$MODDIR/sepolicy.rule" /data/local/tmp/nyaz_skp_sepolicy.rule 2>/dev/null
apply_rule /data/local/tmp/nyaz_skp_sepolicy.rule

DR=0
ra=0
while [ $ra -lt 4 ] && [ $DR = 0 ]; do
  "$MODDIR/bin/zygiskd64" --workdir "$WORK" ctl rearm >/dev/null 2>&1
  di=0
  while [ $di -lt 60 ]; do
    if "$MODDIR/bin/zygiskd64" --workdir "$WORK" status 2>/dev/null | grep -aq "daemon_64_status=running"; then DR=1; break; fi
    sleep 0.05; di=$((di+1))
  done
  ra=$((ra+1))
done
echo "   daemon ready DR=$DR ra=$ra"
if [ "$DR" = "1" ]; then sleep 1; fi
ZP=$(find_zygote)
if [ -z "$ZP" ]; then
  wz=0
  while [ $wz -lt 200 ]; do
    ZP=$(find_zygote)
    [ -n "$ZP" ] && break
    sleep 0.05; wz=$((wz+1))
  done
fi

# wait for the LSPosed module's lspd to be up (its SELinux rules are applied before lspd starts)
i=0
while [ $i -lt 150 ]; do
  pidof lspd >/dev/null 2>&1 && break
  sleep 0.1; i=$((i+1))
done
echo "   lspd ready i=$i pid=$(pidof lspd 2>/dev/null)"

apply_rule /data/local/tmp/nyaz_skp_sepolicy.rule

# --- Start LSPosed's system-server bridge ("serial" proxy) ---
apply_lsp_rule() {
  LR=/data/local/tmp/lsp_execmem.rule
  [ -r "$LR" ] && apply_rule "$LR"
}
cp -f "$MODDIR/bin/lspmon" /data/local/tmp/lspmon 2>/dev/null
chmod 755 /data/local/tmp/lspmon 2>/dev/null
att=0; hs=0
while [ $att -lt 3 ]; do
  if [ $att -gt 0 ]; then
    OD=$(pidof lspd 2>/dev/null | awk '{print $1}')
    [ -n "$OD" ] && kill "$OD" 2>/dev/null
    ri=0
    while [ $ri -lt 200 ]; do
      ND=$(pidof lspd 2>/dev/null | awk '{print $1}')
      [ -n "$ND" ] && [ "$ND" != "$OD" ] && break
      sleep 0.1; ri=$((ri+1))
    done
    sleep 0.3
  fi
  apply_lsp_rule
  tj=0
  while [ $tj -lt 300 ]; do
    /data/local/tmp/lspmon >/dev/null 2>&1
    [ $? = 0 ] && break
    sleep 0.2; tj=$((tj+1))
  done
  hs=0; hj=0
  # Check lspd's own verbose log file on disk for the bridge handshake.
  while [ $hj -lt 300 ]; do
    VB=$(ls -t /data/adb/lspd/log/verbose_* 2>/dev/null | head -1)
    if [ -n "$VB" ]; then
      if grep -aq "handshake byte=1" "$VB" 2>/dev/null; then hs=1; break; fi
      if grep -aq "handshake byte=-1" "$VB" 2>/dev/null; then hs=2; break; fi
    fi
    sleep 0.1; hj=$((hj+1))
  done
  echo "   handshake att=$att hs=$hs tj=$tj"
  [ $hs = 1 ] && break
  att=$((att+1))
done

# --- Resume the frozen zygote so system_server is forked from a hooked zygote ---
if [ -n "$ZP" ] && [ -d "/proc/$ZP" ]; then
  SSB=$(pidof system_server 2>/dev/null | awk '{print $1}')
  if [ -z "$SSB" ]; then
    adv=0.25
    attempt=0; ZOK=0
    while [ $attempt -lt 3 ]; do
      if [ $attempt -eq 0 ]; then echo 1 > /data/local/tmp/nyaz_release 2>/dev/null; else kill -CONT "$ZP" 2>/dev/null; fi
      sleep $adv
      zi=0; ST=""
      while [ $zi -lt 200 ]; do
        kill -STOP "$ZP" 2>/dev/null
        ST=$(grep -a '^State' /proc/$ZP/status 2>/dev/null | tr -d '\t')
        case "$ST" in *T*) break;; esac
        sleep 0.01; zi=$((zi+1))
      done
      trace_limited 100 "$MODDIR/bin/zygisk-ptrace64" trace "$ZP" --standalone; zrc=$TRC
      ZOK=0
      if printf '%s' "$OUT" | grep -aq "successfully attached and injected"; then ZOK=1; fi
      echo "   standalone try=$attempt ZP=$ZP zrc=$zrc ZOK=$ZOK"
      echo "   trace out[$attempt]: $(printf '%s' "$OUT" | tr '\n' ' ' | cut -c1-200)"
      [ $ZOK = 1 ] && break
      attempt=$((attempt+1)); adv=0.10
      kill -STOP "$ZP" 2>/dev/null
      sleep 0.02
    done
    [ $ZOK = 1 ] || echo "   WARN: standalone inject failed after retries, resuming zygote WITHOUT zygisk"
    kill -CONT "$ZP" 2>/dev/null
    echo "   zygote resumed, wait system_server"
    si=0
    while [ $si -lt 300 ]; do
      SSB=$(pidof system_server 2>/dev/null | awk '{print $1}')
      [ -n "$SSB" ] && break
      sleep 0.1; si=$((si+1))
    done
    hk=0; hi=0
    while [ $hi -lt 300 ]; do
      SSB=$(pidof system_server 2>/dev/null | awk '{print $1}')
      if [ -n "$SSB" ] && grep -aq "runtime-ext" /proc/$SSB/maps 2>/dev/null; then hk=1; break; fi
      sleep 0.1; hi=$((hi+1))
    done
  else
    kill -CONT "$ZP" 2>/dev/null
  fi
fi

# --- Inject system_server immediately after the bridge handshake (fallback) ---
SS=$(pidof system_server 2>/dev/null | awk '{print $1}')
if [ -n "$SS" ] && ! grep -aq "runtime-ext" /proc/$SS/maps 2>/dev/null; then
  st=0; SOK=0
  while [ $st -lt 40 ]; do
    trace_limited 60 "$MODDIR/bin/zygisk-ptrace64" trace "$SS" --system_server; src=$TRC
    if printf '%s' "$OUT" | grep -aq "successfully attached and injected"; then SOK=1; fi
    if grep -aq "libzygisk.so" /proc/$SS/maps 2>/dev/null; then SOK=1; fi
    [ $SOK = 1 ] && break
    sleep 0.3; st=$((st+1))
  done
fi
echo "   system_server SS=$SS hk=$hk hi=$hi"
ZP=$(find_zygote)
if [ -n "$ZP" ] && ! grep -aq "libzygisk.so" /proc/$ZP/maps 2>/dev/null; then
  echo "   zygote not injected yet, final standalone ZP=$ZP"
  trace_limited 100 "$MODDIR/bin/zygisk-ptrace64" trace "$ZP" --standalone
fi
echo "== nyaz_skp_boot done"
)NYAZ";

static void write_script_file(void) {
    int fd = open(kScriptPath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
    if (fd < 0) return;
    size_t len = sizeof(kScript) - 1;
    const char* p = kScript;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n <= 0) break;
        p += n; len -= (size_t)n;
    }
    fchmod(fd, 0755);
    close(fd);
}

static void write_text_file(const char* path, const char* text) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return;
    ssize_t n = write(fd, text, strlen(text));
    (void)n;
    close(fd);
}

static long long read_uptime_ms_c(void) {
    int fd = open("/proc/uptime", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char b[64];
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return 0;
    b[n] = 0;
    return (long long)(atof(b) * 1000.0);
}

static int read_proc_cmdline(pid_t pid, char* buf, size_t sz) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/cmdline", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    return (int)n;
}

static int proc_ppid(pid_t pid) {
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    char* rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return -1;
    return atoi(rp + 4);
}

static char proc_state(pid_t pid) {
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return '?';
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return '?';
    buf[n] = 0;
    char* rp = strrchr(buf, ')');
    if (!rp || rp[1] != ' ') return '?';
    return rp[2];
}

static int maps_has(pid_t pid, const char* needle) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/maps", (int)pid);
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, needle)) { found = 1; break; }
    }
    fclose(f);
    return found;
}

// Returns pid if the process looks like the main zygote64 (argv[0] "zygote64" or
// app_process64 invoked with --zygote --start-system-server). Stage 1: early.
static pid_t find_zygote_candidate(int require_named) {
    DIR* d = opendir("/proc");
    if (!d) return 0;
    struct dirent* e;
    pid_t found = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        pid_t pid = (pid_t)atoi(e->d_name);
        char buf[512];
        int n = read_proc_cmdline(pid, buf, sizeof buf);
        if (n <= 0) continue;
        bool named = false, dash_z = false, start_ss = false;
        int i = 0;
        int first = 1;
        while (i < n) {
            const char* tok = buf + i;
            size_t len = strlen(tok);
            if (len == 0) { i++; continue; }
            if (first && strcmp(tok, "zygote64") == 0) named = true;
            first = 0;
            if (strcmp(tok, "--zygote") == 0) dash_z = true;
            if (strcmp(tok, "--start-system-server") == 0) start_ss = true;
            i += (int)len + 1;
        }
        if (require_named) {
            if (!named) continue;
        } else {
            if (!(named || (dash_z && start_ss))) continue;
        }
        if (proc_ppid(pid) != 1) continue;
        found = pid;
        break;
    }
    closedir(d);
    return found;
}

static pid_t find_token0(const char* want) {
    DIR* d = opendir("/proc");
    if (!d) return 0;
    struct dirent* e;
    pid_t found = 0;
    char buf[256];
    while ((e = readdir(d))) {
        if (e->d_name[0] < '1' || e->d_name[0] > '9') continue;
        pid_t pid = (pid_t)atoi(e->d_name);
        if (read_proc_cmdline(pid, buf, sizeof buf) <= 0) continue;
        if (strcmp(buf, want) == 0) { found = pid; break; }
    }
    closedir(d);
    return found;
}

static int proc_tracer_pid(pid_t pid) {
    char path[64], buf[256];
    snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = 0;
    char* p = strstr(buf, "TracerPid:");
    if (!p) return 0;
    return atoi(p + 10);
}

static const char* const kReleaseFlag = "/data/local/tmp/nyaz_release";

static void zygote_watcher(void) {
    static const char* kZpid = "/data/local/tmp/nyaz_zygote_stop.pid";
    long long t0 = read_uptime_ms_c();
    pid_t zpid = 0;
    int iter = 0;
    for (;;) {
        long long now = read_uptime_ms_c();
        if (now - t0 > 25000) _exit(0);
        if ((iter++ % 20) == 0 && find_token0("system_server") > 0) {
            _exit(0);
        }
        zpid = find_zygote_candidate(0);
        if (zpid > 0) break;
        usleep(25000);
    }
    int mw = 0;
    while (!maps_has(zpid, "libandroid_runtime.so")) {
        if (++mw > 3000) _exit(0);
        usleep(2000);
    }
    int rc = kill((pid_t)zpid, SIGSTOP);
    char st = proc_state(zpid);
    for (int i = 0; i < 200 && st != 'T'; i++) { usleep(500); st = proc_state(zpid); }
    if (rc == 0 && st == 'T') {
        char b[32];
        int n = snprintf(b, sizeof b, "%d", (int)zpid);
        if (n > 0) write_text_file(kZpid, b);
        long long stop_at = read_uptime_ms_c();
        int ss_checks = 0;
        while (read_uptime_ms_c() - stop_at < 45000) {
            if (access(kReleaseFlag, F_OK) == 0) {
                kill((pid_t)zpid, SIGCONT);
                _exit(0);
            }
            char s2 = proc_state(zpid);
            if (s2 == '?') _exit(0);
            if ((++ss_checks % 20) == 0 && find_token0("system_server") > 0) {
                _exit(0);
            }
            if (s2 == 'S' || s2 == 'R' || s2 == 'D') {
                int tr = proc_tracer_pid(zpid);
                if (tr == 0) {
                    kill((pid_t)zpid, SIGSTOP);
                }
            }
            usleep(10000);
        }
        kill((pid_t)zpid, SIGCONT);
    }
    _exit(0);
}


// ---------------------------------------------------------------------------
// WebUI (official NyaZygisk v2.7.2 webroot) for SKRoot Pro.
// SKRoot's WebUI host has no KernelSU/APatch `window.ksu` bridge, so we
// inject a small shim into index.html that maps ksu.exec / getPackagesInfo
// to local HTTP endpoints handled here (/__exec, /__packages), guarded by a
// per-process random token. Static files are served from <module_dir>/webroot.
// ---------------------------------------------------------------------------
#include <poll.h>
#include <limits.h>
#include <sys/wait.h>
#include <cerrno>
#include <string>
#include <vector>
#include <ctime>

namespace {

std::string g_wui_dir;
std::string g_wui_webroot;
std::string g_wui_token;

std::string wui_json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); out += b; }
                else out += (char)c;
        }
    }
    return out;
}

struct WuiCmdResult { int code; std::string out; std::string err; };

WuiCmdResult wui_run_shell(const std::string& cmd, int timeout_ms) {
    WuiCmdResult r{-1, "", ""};
    int op[2] = {-1, -1}, ep[2] = {-1, -1};
    if (pipe(op) != 0) return r;
    if (pipe(ep) != 0) { close(op[0]); close(op[1]); return r; }
    pid_t pid = fork();
    if (pid < 0) { close(op[0]); close(op[1]); close(ep[0]); close(ep[1]); return r; }
    if (pid == 0) {
        setsid();
        dup2(op[1], 1);
        dup2(ep[1], 2);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, 0);
        close(op[0]); close(op[1]); close(ep[0]); close(ep[1]);
        setenv("PATH", "/system/bin:/system/xbin:/vendor/bin:/product/bin:/apex/com.android.runtime/bin", 1);
        execl("/system/bin/sh", "sh", "-c", cmd.c_str(), (char*)nullptr);
        _exit(127);
    }
    close(op[1]);
    close(ep[1]);

    const size_t kMaxOut = 512 * 1024;
    struct pollfd fds[2] = {{op[0], POLLIN, 0}, {ep[0], POLLIN, 0}};
    std::string* sinks[2] = {&r.out, &r.err};
    int open_fds = 2;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    long long deadline = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 + timeout_ms;
    bool timed_out = false;
    while (open_fds > 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        long long now = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        int remain = (int)(deadline - now);
        if (remain <= 0) { timed_out = true; break; }
        int pr = poll(fds, 2, remain > 100 ? 100 : remain);
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) continue;
        for (int i = 0; i < 2; ++i) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[8192];
            ssize_t n = read(fds[i].fd, buf, sizeof(buf));
            if (n > 0) {
                if (sinks[i]->size() < kMaxOut) {
                    size_t want = (size_t)n;
                    if (sinks[i]->size() + want > kMaxOut) want = kMaxOut - sinks[i]->size();
                    sinks[i]->append(buf, want);
                }
            } else if (n == 0) {
                close(fds[i].fd); fds[i].fd = -1; --open_fds;
            } else if (errno != EINTR && errno != EAGAIN) {
                close(fds[i].fd); fds[i].fd = -1; --open_fds;
            }
        }
    }
    if (fds[0].fd >= 0) close(fds[0].fd);
    if (fds[1].fd >= 0) close(fds[1].fd);
    if (timed_out) { kill(-pid, SIGKILL); kill(pid, SIGKILL); }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (timed_out) { r.code = 124; return r; }
    if (WIFEXITED(st)) r.code = WEXITSTATUS(st);
    else if (WIFSIGNALED(st)) r.code = 128 + WTERMSIG(st);
    return r;
}

bool wui_ends_with(const std::string& s, const char* suf) {
    size_t n = strlen(suf);
    return s.size() >= n && s.compare(s.size() - n, n, suf) == 0;
}

const char* wui_mime_for(const std::string& path) {
    if (wui_ends_with(path, ".html") || wui_ends_with(path, ".htm")) return "text/html; charset=utf-8";
    if (wui_ends_with(path, ".js") || wui_ends_with(path, ".mjs")) return "application/javascript; charset=utf-8";
    if (wui_ends_with(path, ".css")) return "text/css; charset=utf-8";
    if (wui_ends_with(path, ".json")) return "application/json; charset=utf-8";
    if (wui_ends_with(path, ".svg")) return "image/svg+xml";
    if (wui_ends_with(path, ".png")) return "image/png";
    if (wui_ends_with(path, ".jpg") || wui_ends_with(path, ".jpeg")) return "image/jpeg";
    if (wui_ends_with(path, ".ico")) return "image/x-icon";
    if (wui_ends_with(path, ".woff2")) return "font/woff2";
    return "application/octet-stream";
}

std::string wui_resolve_under(const std::string& root, const std::string& rel) {
    if (root.empty()) return "";
    std::string safe;
    size_t i = 0;
    while (i <= rel.size()) {
        size_t j = rel.find('/', i);
        if (j == std::string::npos) j = rel.size();
        std::string seg = rel.substr(i, j - i);
        i = j + 1;
        if (seg.empty() || seg == ".") continue;
        if (seg == "..") return "";
        safe += "/";
        safe += seg;
        if (j == rel.size()) break;
    }
    if (safe.empty()) return "";
    return root + safe;
}

bool wui_read_all(const std::string& path, std::string& out) {
    out.clear();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    return true;
}

std::string wui_make_token() {
    unsigned char buf[24];
    FILE* f = fopen("/dev/urandom", "rb");
    if (f && fread(buf, 1, sizeof(buf), f) == sizeof(buf)) fclose(f);
    else { if (f) fclose(f); uint64_t v = (uint64_t)time(nullptr) ^ ((uint64_t)getpid() << 32);
           for (size_t i = 0; i < sizeof(buf); ++i) buf[i] = (unsigned char)(v >> ((i % 8) * 8)); }
    static const char* hex = "0123456789abcdef";
    std::string out; out.reserve(sizeof(buf) * 2);
    for (unsigned char c : buf) { out += hex[c >> 4]; out += hex[c & 15]; }
    return out;
}

std::string wui_inject_bridge(const std::string& html) {
    std::string shim =
        "<script>(function(){try{"
        "var TK=\"" + g_wui_token + "\";"
        "var call=function(cb,errno,out,err){var f=null;try{"
        "if(typeof cb==='function')f=cb;else if(typeof cb==='string')f=window[cb];}catch(e){}"
        "if(f){try{f(errno,out,err);}catch(e){}}};"
        "var post=function(cmd,cb){"
        "fetch('/__exec',{method:'POST',cache:'no-store',"
        "headers:{'Content-Type':'text/plain; charset=utf-8','X-Nyaz-Token':TK},"
        "body:String(cmd==null?'':cmd)})"
        ".then(function(r){return r.json();})"
        ".then(function(j){call(cb,(j.errno|0),j.stdout||'',j.stderr||'');})"
        ".catch(function(e){call(cb,-1,'',String(e));});};"
        "window.ksu=window.ksu||{};"
        "window.ksu.exec=function(cmd,opts,cb){post(cmd,cb);};"
        "window.ksu.getPackagesInfo=function(names){try{"
        "var x=new XMLHttpRequest();x.open('GET','/__packages',false);"
        "x.setRequestHeader('X-Nyaz-Token',TK);x.send();"
        "var all=JSON.parse(x.responseText||'[]');"
        "var want=[];try{want=JSON.parse(names||'[]');}catch(e){}"
        "if(!want.length)return '[]';"
        "var m={};all.forEach(function(p){m[p.packageName]=p;});"
        "return JSON.stringify(want.map(function(n){return m[n]||{packageName:n,appLabel:n};}));"
        "}catch(e){return '[]';}};"
        "if(typeof window.ksu.toast!=='function')window.ksu.toast=function(){};"
        "if(typeof window.ksu.enableEdgeToEdge!=='function')window.ksu.enableEdgeToEdge=function(){};"
        "if(typeof window.ksu.enableInsets!=='function')window.ksu.enableInsets=function(){};"
        "if(typeof window.ksu.fullScreen!=='function')window.ksu.fullScreen=function(){};"
        "}catch(e){}})();</script>";
    size_t pos = html.find("<!DOCTYPE");
    if (pos == std::string::npos) pos = html.find("<!doctype");
    if (pos != std::string::npos) {
        size_t gt = html.find('>', pos);
        pos = (gt != std::string::npos) ? gt + 1 : 0;
    } else pos = 0;
    std::string out = html;
    out.insert(pos, shim);
    return out;
}

std::string wui_packages_json() {
    WuiCmdResult r = wui_run_shell("pm list packages -3 -U 2>/dev/null", 15000);
    std::string out = "[";
    bool first = true;
    size_t pos = 0;
    while (pos < r.out.size()) {
        size_t e = r.out.find('\n', pos);
        if (e == std::string::npos) e = r.out.size();
        std::string line = r.out.substr(pos, e - pos);
        pos = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("package:", 0) != 0) continue;
        std::string name = line.substr(8);
        std::string uid = "0";
        auto sp = name.find(" uid:");
        if (sp != std::string::npos) { uid = name.substr(sp + 5); name = name.substr(0, sp); }
        if (!first) out += ",";
        first = false;
        out += "{\"packageName\":\"" + wui_json_escape(name) + "\",\"appLabel\":\"" + wui_json_escape(name) +
               "\",\"uid\":" + (uid.empty() ? std::string("0") : uid) + "}";
    }
    out += "]";
    return out;
}

bool wui_token_ok(mg_connection* conn) {
    const char* h = mg_get_header(conn, "X-Nyaz-Token");
    return h && !g_wui_token.empty() && g_wui_token == h;
}

bool wui_is_loopback(mg_connection* conn) {
    const struct mg_request_info* ri = mg_get_request_info(conn);
    if (!ri || !ri->remote_addr) return false;
    const char* a = ri->remote_addr;
    return strncmp(a, "127.", 4) == 0 || strcmp(a, "::1") == 0 || strcmp(a, "::ffff:127.0.0.1") == 0;
}

class NyazWebUI : public kernel_module::WebUIHttpHandler {
public:
    void onPrepareCreate(const char* root_key, const char* module_private_dir, uint32_t port) override {
        (void)root_key;
        g_wui_dir = module_private_dir ? module_private_dir : "";
        if (g_wui_token.empty()) g_wui_token = wui_make_token();
        g_wui_webroot.clear();
        const char* candidates[] = {"/webroot"};
        for (const char* c : candidates) {
            std::string p = g_wui_dir + c;
            std::string idx = p + "/index.html";
            if (access(idx.c_str(), R_OK) == 0) { g_wui_webroot = p; break; }
        }
    }

    bool handleGet(CivetServer*, mg_connection* conn, const std::string& path,
                   const std::string& query) override {
        (void)query;
        if (path == "/__bridge") {
            return kernel_module::webui::send_json(conn, 200, "{\"ok\":true}");
        }
        if (path == "/internal/insets.css") {
            static const char kInsets[] = ":root{--top-inset: env(safe-area-inset-top, 0px);--bottom-inset: env(safe-area-inset-bottom, 0px);--left-inset: env(safe-area-inset-left, 0px);--right-inset: env(safe-area-inset-right, 0px);}";
            return kernel_module::webui::send_bytes(conn, 200, "text/css; charset=utf-8", kInsets, strlen(kInsets));
        }
        if (path == "/__packages") {
            if (!wui_is_loopback(conn) || !wui_token_ok(conn))
                return kernel_module::webui::send_text(conn, 403, "forbidden");
            std::string j = wui_packages_json();
            return kernel_module::webui::send_bytes(conn, 200, "application/json; charset=utf-8", j.data(), j.size());
        }
        std::string rel = (path == "/") ? "index.html" : path.substr(1);
        std::string file = wui_resolve_under(g_wui_webroot, rel);
        if (file.empty()) return false;
        std::string body;
        if (!wui_read_all(file, body)) return false;
        if (wui_ends_with(file, ".html") || wui_ends_with(file, ".htm")) body = wui_inject_bridge(body);
        return kernel_module::webui::send_bytes(conn, 200, wui_mime_for(file), body.data(), body.size());
    }

    bool handlePost(CivetServer*, mg_connection* conn, const std::string& path,
                    const std::string& body) override {
        if (path != "/__exec") return false;
        if (!wui_is_loopback(conn) || !wui_token_ok(conn)) {
            return kernel_module::webui::send_json(conn, 403, "{\"errno\":403,\"stdout\":\"\",\"stderr\":\"forbidden\"}");
        }
        if (body.empty() || body.size() > 65536) {
            return kernel_module::webui::send_json(conn, 400, "{\"errno\":400,\"stdout\":\"\",\"stderr\":\"bad command\"}");
        }
        WuiCmdResult r = wui_run_shell(body, 28000);
        std::string json = "{\"errno\":" + std::to_string(r.code) + ",\"stdout\":\"" +
                           wui_json_escape(r.out) + "\",\"stderr\":\"" + wui_json_escape(r.err) + "\"}";
        return kernel_module::webui::send_bytes(conn, 200, "application/json; charset=utf-8", json.data(), json.size());
    }
};

} // namespace

int skroot_module_main(const char* root_key, const char* module_private_dir) {
    (void)root_key;
    if (!module_private_dir) return 0;
    // SKRoot runs this entry BEFORE zygote64 exists (init's execve passthrough).
    // Fork a watcher that waits for the main zygote64 to appear and SIGSTOPs it
    // before it can fork system_server, so our script can inject NyaZygisk
    // first. The watcher also resumes it after 45s if the script never does.
    static const char* kZpid = "/data/local/tmp/nyaz_zygote_stop.pid";
    unlink(kZpid);
    unlink("/data/local/tmp/nyaz_release");
    pid_t w = fork();
    if (w == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); if (dn > 2) close(dn); }
        zygote_watcher();
        _exit(0);
    }
    pid_t pid = fork();
    if (pid != 0) return 0;
    setsid();
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
    write_script_file();
    execl("/system/bin/sh", "sh", kScriptPath, module_private_dir, (char*)nullptr);
    _exit(127);
}

SKROOT_MODULE_NAME("NyaZygisk SKP")
SKROOT_MODULE_VERSION("v2.7.2-508-conv35")
SKROOT_MODULE_DESC("NyaZygisk v2.7.2 (508) for SKRoot Pro: zygiskd + ptrace injector + LSPosed ZN")
SKROOT_MODULE_AUTHOR("HSSkyBoy /skp+ㅤ⁧~喵⁧")
SKROOT_MODULE_ID32("NyaZygiskSKP20261222aZ9xK7mP3vR8")
SKROOT_MODULE_WEB_UI(NyazWebUI)
