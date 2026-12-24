# 2026-12-23 system_server 反复崩溃 (IllegalArgumentException: Invalid userId N) 定位与修复

## 现象
SKRoot 环境开机后 system_server 反复崩溃（约 84s / 71s 后），dropbox:
`java.lang.IllegalArgumentException: Invalid userId -20069`（历史还有 -16669 / -21236）

栈（自下而上）：
```
AppBatteryTracker.checkBatteryUsageStats (AppBatteryTracker.java:467)
  -> AppBatteryTracker$AppBatteryPolicy.handleUidBatteryUsage (1883)
    -> BaseAppStatePolicy.shouldExemptUid (122)
      -> AppRestrictionController.getBackgroundRestrictionExemptionReason (2875)
        -> ApplicationPackageManager.getPackagesForUid
          -> IPackageManagerBase.getPackagesForUid (656)
            -> ComputerEngine.enforceCrossUserOrProfilePermission (2970)  // uid/100000 = -20069
```
线程 bgres-controller；LSPosed 记录同一异常后进入 SafeMode。

## 根因（有实测证据）
1. `dumpsys batterystats` 的 "Estimated power use" 中出现假 uid 行：
   `UID u6331s8361` / `UID -1197955673` / `UID -20069 对应 2287997630(=‑2006969666)` ...
   → 在 `dumpsys` 里 61 条 → 132 条递增；**batterystats.bin 磁盘文件里没有**（4 字节模式搜索 0 命中），纯内存物。
2. 假 uid 来自内核 eBPF time_in_state 表：`/sys/fs/bpf/cputimeinstate/`
   - `map_timeInState_uid_time_in_state_map`、`uid_last_update_map`、`uid_concurrent_times_map` 的 key（uid 字段）出现随机 32 位值
   - 例：`633108361`、`543768600`、`3097011623(=-1197955673)`、`2287997630(=-2006969666 → userId -20069)`；和 dumpsys / 崩溃里的 userId 完全对得上
   - `uid_last_update_map` 的 value 是 bpf_ktime_get_ns：42 个假 key 的时间戳从开机 18s 一直持续到 660s，约每 15s 冒几个
3. 假 uid 的产生者：在 tracefs 挂 kretprobe 到 `bpf_get_current_uid_gid`（filter ret>200000||ret<0，取 `$retval:s32`）抓到的任务都是 **`su` / 它的 `sh` 子进程**（SKRoot 的 /system/bin/su），时间点紧跟 `commit_creds(uid=0)` 之后几十毫秒：
   - 例：sh-29213  commit_creds(uid=0) @1199.312 → 大量 execve(221) 与 prctl(PR_SET_VMA) → 1199.754 bpf_get_current_uid_gid ret=1648646274 → 1199.799 又 commit_creds(uid=0)
   - 每次 su 不必然产生（6 次 su → 2 个假 uid），像 SKRoot su 切 cred 时的一瞬间 cred->uid 读到垃圾（内核 patch / su 的 cred 处理），偶发。
   - 内核 android15-6.6 `bpf_get_current_uid_gid`: `current_uid_gid(&uid,&gid)` 直接读 `current->cred->uid`，然后 `from_kuid(&init_user_ns, uid)`。
4. BatteryStats 的 `KernelCpuUidFreqTimeReader` 读该 BPF 表 → 给假 uid 建 Uid 条目 → `AppBatteryTracker` 的 uid 列表 → 下次 `checkBatteryUsageStats()` → `getPackagesForUid(假uid)` → `UserId=uid/100000` 越界 → 抛异常 → system_server 死 → 软重启
5. 为什么 LSPosed 安全模式里（20:42–20:46 安全模式 / 20:48 后 23min 没崩）暂时不崩：garbage uid 仍在积累（20→61→132 条）、
   但 `AppBatteryTracker` 的 check 由 polling（AOSP `BATTERY_USAGE_STATS_POLLING_INTERVAL_MS_LONG = 30min`）或
   `getUidBatteryUsage()` 数据更新触发，安全模式期间没再跑到那条路径（具体触发时机未完全确认）。
   已确认的因果是：内核 BPF 假 uid → BatteryStats → AppBatteryTracker → getPackagesForUid 抛 Invalid userId。

## 修复：NyaZygisk SKP 模块内置 `skp_uidguard` 守护进程
- 源码 `work/uidguard/skp_uidguard.c`（NDK clang aarch64-linux-android24, PIE，9KB）
  - `BPF_OBJ_GET` 打开 3 张 pinned map（key_size 8/8/4）
  - 每 100ms 用 `BPF_MAP_GET_NEXT_KEY` 遍历，uid=`key[0..3]`；uid >= 1000000 视为非法，收集后用 `BPF_MAP_DELETE_ELEM` 删掉
  - 日志 `/data/local/tmp/skp_uidguard.log`（>256KB 轮转）；map 不存在（开机早）会每轮重试
  - 环境变量 `UIDGUARD_ONCE=1` → 只扫一轮退出（测试用）
- `nyaz_skp.cpp` 内嵌启动脚本：chmod + `nohup "$MODDIR/bin/skp_uidguard" &`（若未运行）；日志 `uidguard started pid=`
- 模块 zip：新增 `bin/skp_uidguard`，`libNyaZygiskSKP.so` 重编（1,199,968B，sha 22769f7a…）
  - 新 sha256：`e5420c4e877e187801a48cdf4725c67b00fafa024037ea4b4a376681a7686bcb`（1,086,578B）
  - LSPosed zip 未动：`dbe4330259d9148ef8a3e39bb5a14c657b3a40cfc5cdcec8f5db77653d96f2ee`
- 已同步：work/out/、根目录、/sdcard/Download/、/sdcard/Download/skp_device/
- 已就地更新设备模块目录 `/data/JPk4HheOcNLqgz5TJ/modules/NyaZygiskSKP20261222aZ9xK7mP3vR8/`：
  主二进制替换 + 新 `bin/skp_uidguard`（旧文件备份 `/sdcard/Download/skp_device/backup-before-uidguard/`）→ 下次 SKRoot 开机生效

## 现场已做的临时处置（未重启）
- 手动起 `/data/local/tmp/skp_uidguard`（后台 pid 30205），实测：
  - 删掉 243 个假 key（tis/ct/lu 三张表共 175+175+81 → 逐轮清空）
  - 之后每次 su 新产生的假 uid 会在 ≤100ms 内被删（日志可见 map=0/1/2 各删一条）
- `dumpsys batterystats --reset`（清掉 system_server 内存里已吸收的 132 条假 uid：清后 20 条合法 uid、0 条垃圾）
- 关掉所有临时 tracefs kprobe：ugr/cct/ext 已从 kprobe_events 删除（只剩原来的 miuibpf 项）；tracing_on 恢复 0；buffer_size_kb 恢复 1024

## 待验证
- 下次重启（需用户同意）：`/data/local/tmp/nyaz_skp_boot.log` 应出现 `uidguard started pid=N`；
  `/data/local/tmp/skp_uidguard.log` 有 start；`dumpsys batterystats` 无 `UID -xxxx` 行；不再出现 system_server_crash。
