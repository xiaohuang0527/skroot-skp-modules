# DeviceFaker SKP — v1.7.0-skp1

移植自 Seyud/device_faker 1.7.0（未修改上游 zygisk 逻辑）。

- `device_faker-1.7.0-src.zip`：上游源码 + 移植层（`port/device_faker_skp.cpp`、`port/module.prop`、`port/pack.py`、`PORT-NOTES.md`）
- `dist/DeviceFakerSKP-v1.7.0-skp1.zip`：成品（`libDeviceFakerSKP.so` + `zygisk/arm64-v8a.so` + `webroot/`）

依赖 NyaZygisk SKP 的暴露机制（带 `zygisk/arm64-v8a.so` 的 SKRoot 模块会被挂成 `/data/adb/modules/<目录>`）。配置路径 `/data/adb/device_faker/config/config.toml`。
