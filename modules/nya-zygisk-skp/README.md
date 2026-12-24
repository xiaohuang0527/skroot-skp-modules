# NyaZygisk SKP — v2.7.2 (508) conv35 / conv34

Zygisk 基座（LNyaZygisk SKP）：wrapper 拉起官方 `zygiskd64` / `zygisk-ptrace64` / `libzygisk.so`，注入 zygote 与 system_server。

- `src/nyaz_skp.cpp`：主模块源码（含内嵌开机脚本）
- `src/mon.c`、`src/skp_uidguard.c`：监控器与 BPF time_in_state 异常 UID 清理守护进程
- `src/sepolicy.rule`、`src/module.prop`、`src/webroot/`、`src/aaalspfix/`：配置、WebUI 与 Android 17 `ServiceManager.getService("serial")` 修复
- `src/README.md`：构建与内容说明

成品：`dist/NyaZygiskSKP-v2.7.2-508-conv35-device.zip`（最新）与 `dist/NyaZygiskSKP-v2.7.2-508-conv34-device.zip`。

conv35：为 zygisk/zygote 注入加超时、失败后强制 `kill -CONT zygote` 与 45s watchdog（卡二屏修复）。
