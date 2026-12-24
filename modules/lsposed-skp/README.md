# LSPosed SKP (BSPosed SKP) — v2.2.3 (7983) skp.31

源码：`src/module.cpp`（全部逻辑在一个文件中）。

- 向 SKzygisk 宿主 `@skzygisk.pro.host.v1` 注册 zygisk shim
- 提前启动 `lspd`（`lspd_early.sh`）
- 修复 SELinux `policyload` 的 `seqno`（hook `selinux_status_update_policyload`，回写 `latest_granting` 与 `avc_cache.latest_notif`）

成品：`dist/LSPosed-SKP-v2.2.3-7983-skp.31-device.zip`（8,139,357 B）。
