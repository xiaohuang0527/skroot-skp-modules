# SKdevice_faker Pro v1.1.1 与我们 zygisk 栈的兼容性（2026-12-23）

## faker 是什么（zip 实分析）
- 包：`libskdevice_faker.so`(2.59MB) + `zygisk/arm64-v8a.so`(351KB) + `webroot/index.html`(116KB) + `webroot/builtin_templates.toml`(270KB, 911 个机型模板) + LICENSE/NOTICES
- 主 so：SKRoot 模块（`__skroot_module_main_*` 等符号），内核侧 getprop 隔离 / cpuinfo 同步 / autoScrubOemProps / WebUI(/api/config)；
  注册 `skzygisk.pro.host.v1` 的 host（SKDeviceFakerHost，服务名 skdevice_faker, skdf_dpi）
- zygisk so：**标准 Zygisk 模块**（导出 `zygisk_module_entry`），hook `__system_property_get/find/read_callback/foreach`，
  读 `config/config.toml` 的 `[[apps]]`（package 字段）按 app 改 Build.* / ro.build.*；日志 `data/zygisk_trace.log`，`data/su_auth_pkgs.txt`，`data/inject_hits.bin`（相对路径）
- 配套宿主是 **SKzygisk Pro**（阿伟，v1.1.3 在 /data/data/com.xiaomi.cadlauncher/cache/）：libskzygisk_pro.so + libbridge_runtime.so + skzygisk_companion64；webui 自称"为 skroot(pro) 提供 zygisk 基础功能"，带"已接入模块"列表（skzygisk.pro.host.v1 / skzygisk.pro.bridge.v1 接口）

## 冲突结论
- **SKzygisk Pro 与我们的 NyaZygisk SKP 不能同时装**：两者都是 zygote 注入的 zygisk 基座（NyaZygisk 还有 PID1 monitor / ptrace 注入 / sepolicy 顺序这些我们修过的坑）
- faker 的 zygisk so 是标准 Zygisk 模块 → NyaZygisk 的 zygisk 加载器也能加载（只要挂到 /data/adb/modules/<id>/{module.prop, zygisk/<abi>.so}，和 zygisk_lsposed / aaalspfix 同一机制）
- 不确定点：faker 的 zygisk so 用相对路径读 config/config.toml、data/*，它默认靠 SKzygisk 宿主给上下文；挂到 NyaZygisk 下很可能读不到配置（报 `ERROR: config.toml parse failed`）→ 需实测
- faker 主 so 不碰 battery stats / uid / BPF map，跟 Invalid userId 崩溃无关

## 本次改动（2026-12-23 21:41，NyaZygisk SKP）
- nyaz_skp.cpp 内嵌脚本：新增循环，把 SKRoot 模块目录（$(dirname "$MODDIR")/*/）里带 `zygisk/arm64-v8a.so`
  且未挂过的模块自动挂成 `/data/adb/modules/<目录名>/{module.prop, zygisk→$zd/zygisk}`（无 module.prop 时合成一个），
  日志 `zygisk module exposed: <name>`；没有这类模块时无任何影响
- 重编 libNyaZygiskSKP.so 1,200,848B sha256 6f0c1dbfe87f1aa6a786501865aa350d3fd175d4280091fb08b519199edee791
- 新 zip sha256 917fb81a911fa33476a01c8c743b7ec0baf4d4c349f1c0ef26ba5bf7a09565a0 (1,086,775B)
- 已同步 work/out、根目录、/sdcard/Download、/sdcard/Download/skp_device；设备模块主二进制已替换
  （备份 /sdcard/Download/skp_device/backup-before-faker-hookup/）
- 未重启生效；装 faker 后开机看 /data/local/tmp/nyaz_skp_boot.log 的 `zygisk module exposed:` 和 `/data/zygisk_trace.log`


## 适配完成（2026-12-23 22:45，NyaZygisk SKP 侧）
- 结论：无需改 faker 二进制。faker zygisk so 用 `getModuleDir()` fd 相对路径读 `config/config.toml` 与 `data/*`；NyaZygisk 开机脚本把 SKRoot 模块的 `config/data/cache` 软链进 `/data/adb/modules/<id>/` 并 chcon system_file 后即可工作。
- sepolicy.rule 追加 zygote 读 `build_bootimage_prop`、`vendor_default_prop` 的 file 权限（cow 应用 ro.bootimage.*/ro.vendor.* 时需要）。
- 实测：`com.chunqiunativecheck` 配 xiaomi_10 → 春秋 Native Check 显示设备 “Xiaomi M2001J2E”。
- 仍需 SKZygisk Pro host 的只剩 faker 主 so 的 kernel_getprop_sync/kernel_cpuinfo_sync 与 WebUI 状态（host_sync=false 照旧）。
