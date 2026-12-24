# SKRoot Pro (SKP) 模块备份

本仓库备份了本机上 SKRoot Pro（SKP）模块的源码与成品包，共 5 个模块（2026-12-24）。

| 模块 | 版本 | 成品包（dist/） | 说明 |
| --- | --- | --- | --- |
| NyaZygisk SKP | v2.7.2 (508) conv35 / conv34 | `NyaZygiskSKP-v2.7.2-508-conv35-device.zip`（最新）、`...-conv34-device.zip` | Zygisk 基座（LNyaZygisk SKP）：拉起官方 `zygiskd64`/`zygisk-ptrace64`，注入 zygote 与 system_server，附带 `skp_uidguard`（BPF time_in_state 异常 UID 清理）与卡二屏修复（sepolicy + 超时/watchdog） |
| LSPosed SKP | v2.2.3 (7983) skp.31 | `LSPosed-SKP-v2.2.3-7983-skp.31-device.zip` | LSPosed（BSPosed）SKP：向 `@skzygisk.pro.host.v1` 注册 zygisk shim，提前拉起 `lspd`，修复 SELinux policyload `seqno` |
| DeviceFaker SKP | v1.7.0-skp1 | `DeviceFakerSKP-v1.7.0-skp1.zip` | 移植自 Seyud/device_faker 1.7.0；`libDeviceFakerSKP.so` + 未修改的上游 zyzkisk `arm64-v8a.so` + WebUI；依赖 NyaZygisk SKP 暴露 Zygisk 模块 |
| HMA-OSS UID SKP | v1.5-867ba96d-skp1 | `HMA-OSS-UID-SKP-v1.5-867ba96d-skp1.zip` | 移植自 qiulai22/hma-oss-uid（GPL-3.0-or-later）；wrapper `libhma_uid_skp.so` 把 `zygisk/`、`classes.dex`（真实文件）、`packages/` 暴露给 NyaZygisk 并安装 manager.apk |
| CustomMyKeymint SKP（omk_skp） | 1.4.6-299-8154d0f-skp.3 | `omk_skp-1.4.6-299-8154d0f-skp.3.zip` | 移植自 ITxiao6666/CustomMyKeymint（上游 qwq233/OhMyKeymint）v1.4.6，含完整 WebUI 与 payload，另加开机自愈 |

## 目录结构

```
modules/<模块>/
  src/            模块源码（C/C++、脚本、module.prop、sepolicy.rule、webroot 等）
  dist/           可直接刷入 SKRoot 管理器的模块包 ZIP
  tools/          打包/自检工具（每个模块相应）
  README / PORT 说明
  device-faker-skp/device_faker-1.7.0-src.zip   DeviceFaker 上游源码 + 移植层源码包
docs/             2026-12-23 修复过程记录（卡二屏、Invalid userId 崩溃、faker 兼容、设备内构建说明）
SHA256SUMS        成品包 sha256 清单
```

## 安装

1. 先用 SKRoot 管理器刷入 `NyaZygisk SKP`（Zygisk 基座）。
2. 再按需刷入其他模块（LSPosed / DeviceFaker / HMA-OSS UID / CustomMyKeymint）。
3. 刷入后重启生效。NyaZygisk SKP 会把 SKRoot 模块目录里带 `zygisk/arm64-v8a.so` 的模块挂成 `/data/adb/modules/<目录>` 供 zygiskd 加载。

## 备注

- 成品包均为构建时产物，sha256 见 `SHA256SUMS`。
- CustomMyKeymint 目前仅有 skp.3（最新）在仓；skp.1/skp.2 为中间版本，未归档。
- 早期 OhMyKeymint/omk 移植版本（omk_skp-1.3.0/1.3.9 等）为中间产物，未归档。
- 上游项目及许可证见各模块 README / 包内 LICENSE。
