# CustomMyKeymint SKP (omk_skp) — 1.4.6-299-8154d0f-skp.3

移植自 ITxiao6666/CustomMyKeymint（上游 qwq233/OhMyKeymint）v1.4.6-299-8154d0f。

- `src/module.cpp` + `src/webui_section.inc`：SKRoot 入口、payload 释放、WebUI 后端
- `tools/build-local.sh`、`tools/check_module.py`、`tools/pack.py`：编译/自检/打包
- `README-port.md`：移植说明（包结构、工作方式、修复内容）
- `dist/omk_skp-1.4.6-299-8154d0f-skp.3.zip`：成品（8,714,577 B）

skp.3 相对 skp.2：`skroot_module_main` 增加开机自愈（安装树缺失时重新释放 payload 并补齐 `/data/adb/omk`）。
ID32 不变：`7Kq2mW9tYbX4cR8nZaP3sVd6hLf1jUgE`。
