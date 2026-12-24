# HMA-OSS UID SKP — v1.5-867ba96d-skp1

移植自 qiulai22/hma-oss-uid（上游 HMA-OSS by frknkrc44 / UID 分支 Moderate-Qi、qiulai22；GPL-3.0-or-later）。

- `src/hma_uid_skp.cpp`：SKRoot 入口 `skroot_module_main`，fork 子进程暴露模块目录（`module.prop`、`zygisk/`、`classes.dex` 真实文件、`packages/`）并安装 manager.apk
- `src/pack.py`、`src/build.sh`：打包与编译脚本
- `module.prop`、`README-SKP.md`：包内元数据与说明（原件）
- `dist/HMA-OSS-UID-SKP-v1.5-867ba96d-skp1.zip`：成品

依赖 NyaZygisk SKP 作为 Zygisk 基座。
