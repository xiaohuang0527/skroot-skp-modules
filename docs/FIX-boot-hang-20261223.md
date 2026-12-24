# 2026-12-23 卡二屏定位与修复（LSPosed SKP skp.31 + NyaZygisk SKP conv34）

## 现象
装两个模块后某次 SKRoot 开机卡在开机动画（二屏），boot 一直不完成
（dropbox 无 SYSTEM_BOOT，正常那次是 11s 完成）。

## 日志证据（ac88f584 那次开机，/data/adb/lspd/log.old/ + pstore）
- 20:08:42 SKRoot init 跑两个模块（LSPosed 14ms / NyaZygisk 16ms）。
- 20:08:45.69 NyaZygisk monitor 启动；20:08:45.72 libsys_bridge.so 注入 init(PID 1)。
- 20:08:47.3 lspmon 握手 byte=1；20:08:47.75 zygisk-ptrace64 把 libzygisk.so 注入 zygote(1711)；
  system_server(3466) 起来后 LSPosedBridge 正常（binder received / sent service）。
- 20:08:48.47 起 monitor 每 5s 报一次
  `init bridge reported pre-exec pid N (/system_ext/bin/hyos_spawner), attach=true`
  （monitor 对 init 的 pre-exec 子进程做了 PTRACE_SEIZE）。
- pstore 里 init 一直报：
  `init: cannot execv('/system_ext/bin/hyos_spawner') ... Operation not permitted`
  `init: process with updatable components 'hyos_spawner' exited 4 times before boot completed`
- 同一次开机 hyos_spawner 从未起来，开机动画没停；20:11:13 重启后（KernelSU 环境，SKRoot
  init 没跑）11s 正常开机，hyos_spawner 正常运行（pid 3265，域 u:r:zygote:s0，launcher 的父进程）。

## 根因
1. NyaZygisk v2.7.2 的 init 生命周期桥（libsys_bridge in PID 1）把 init 的 pre-exec 子进程
   （hyos_spawner / zygote / artd / installd）先 PTRACE_SEIZE 再放行 exec。
2. `hyos_spawner` 的 exec 要做 init -> zygote 域跃迁。内核
   `selinux_bprm_creds_for_exec()` 在 `bprm->unsafe & LSM_UNSAFE_PTRACE`（被 ptrace 时）
   会额外检查 `avc_has_perm(tracer_sid, new_sid, process, ptrace)`，不通过直接返回 `-EPERM`。
3. 模块的 sepolicy.rule 只给了 `shell -> artd/installd` 的 ptrace，没有给
   `<tracer 域> -> zygote`。于是 hyos_spawner 的 exec 每次都被 EPERM 拒绝。
4. hyos_spawner 是 HyperOS Rust 运行时 / 应用拉起器；它起不来导致系统启动卡死在开机动画
   （二屏）。zygote 类 exec 被拦截时同样会中招（更早的阶段就直接起不来）。

## 修改
### NyaZygisk SKP（nyaz_skp.cpp + sepolicy.rule）
- sepolicy.rule 追加（ommega-policy 编译通过，44 条 / 动 33 处）：
  allow init zygote process ptrace
  allow shell zygote process ptrace
  allow init system_server process ptrace
  allow shell system_server process ptrace
  allow init artd process ptrace
  allow init installd process ptrace
- 脚本：
  - 把 `ommega-policy --live --apply sepolicy.rule` 提到 `zygiskd64 stage post-fs-data`
    （才开始给 init 注 libsys_bridge）之前，并在 daemon / lspd 就绪后再各 apply 一次。
  - 新增 `/data/local/tmp/nyaz_skp_boot.log`：记录 boot_id、自身 SELinux 上下文、
    stage rc、daemon/handshake/standalone 注入/system_server 结果（此前脚本输出被丢到 /dev/null，
    完全没法看下一步卡在哪）。
  - ommega-policy 没有内部锁，两个模块脚本并发 `--live --apply` 会互相覆盖对方刚加的规则；
    加 `/data/local/tmp/skp_policy_apply.lock`（mkdir 锁）串行化。
### LSPosed SKP（module.cpp）
- lspd_early.sh：同样用 skp_policy_apply.lock 包住它自己的 `--live --apply` 和 boot 后
  polclean 的 `--live --load`；新增 `/data/local/tmp/lspd_early.log` 记 boot_id/上下文/apply rc。

## 本次验证
- 两个内嵌脚本 `sh -n` 通过。
- 新 .so 已重新编译（libNyaZygiskSKP.so 1,199,232 B / libLSPosedSKP.so 2,740,032 B），
  strings 确认新日志串已嵌入。
- 新 sepolicy.rule 用 `ommega-policy --apply FILE --save out.bin`（不 --live，无副作用）
  编译成功：“规则 44 条，动了 33 处”。
- device zip 重新打包（entry 顺序保持，lib*.so 仍为最后一项，unzip -t OK）。
- 已就地替换设备上 SKRoot 模块私有目录里的 .so / sepolicy.rule
  （原文件备份在 /sdcard/Download/skp_device/backup-before-fix/）。
- 未重启、未切换 root；下一次 SKRoot 开机生效。验证点：
  - `/data/local/tmp/nyaz_skp_boot.log` 里 `ctx=`（tracer 域是 init 还是 shell）
  - `dmesg | grep hyos_spawner` 不再出现 cannot execv
  - boot 完成后 dropbox 有新的 SYSTEM_BOOT，且 `/proc/<hyos_spawner>/attr/current` 存在
  - 若仍失败：看 `nyaz_skp_boot.log` 的 apply_rule rc 与 handshake 行
