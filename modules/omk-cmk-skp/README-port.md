# CustomMyKeymint 1.4.6 → SKRoot Pro (SKP) 模块

把社区最新的 OhMyKeymint 分支 `ITxiao6666/CustomMyKeymint`（上游 `qwq233/OhMyKeymint`）
v1.4.6-299-8154d0f 整个 payload + 完整 WebUI 移植成 SKP 模块。

- 产物：`omk_skp-1.4.6-299-8154d0f-skp.2.zip`（70 条目，8.5MB）
- 模块名：`CustomMyKeymint (SKP)`，ID32：`7Kq2mW9tYbX4cR8nZaP3sVd6hLf1jUgE`（与之前的 omk_skp 同 ID32，可直接升级替换）
- 包结构：`libomk_skp.so` + `webroot/`（上游前端）+ `payload/`（上游 Magisk 模块资源树）

## 包内结构

```
libomk_skp.so                     加载器 + WebUI 后端（OmkWebUI）
webroot/index.html                模板（__OMK_TOKEN__ / __OMK_SETTINGS__ 由服务端注入）
webroot/assets/…  webroot/locales/…  上游前端（未改）
payload/module.prop  post-fs-data.sh  service.sh  uninstall.sh  sepolicy.rule
payload/daemon  daemon-injector  injector.toml  keybox.xml
payload/libs/arm64-v8a/{keymint,inject,libomk_engineer.so}   上游二进制
payload/bin/resetprop             取自 SKRoot 示例模块（属性伪装用）
```

## 工作方式

1. **安装**：`module_on_install` 校验 payload → 杀掉旧进程 → 清空并重建
   `/data/adb/modules/oh_my_keymint` → 拷入 payload（0755/0644 + 尽力打 `system_file` 标签）
   → 清理 `/data/adb/omk` 里的 restart.* / 旧 hot-update 二进制 → 建 `omkdata` 软链。
2. **早期入口**：`skroot_module_main` fork 子进程；装 `avc_denied` 放行 Hook
   （comm 前缀 `keym`/`inje`/`sh`/`keys`/`rpc-`）与 `filldir64`/`filldir` 进程隐藏 Hook；
   然后用绝对路径依次执行 `post-fs-data.sh` → sleep 6 → `service.sh`。
   `service.sh` 里两个 daemon 用 `sh -c 'echo -n u:r:keystore:s0 > /proc/self/attr/current; exec sh "$1"' sh $script &` 拉起
   （该设备上 toybox `runcon` 静默无效，改为写 attr/current 切域；Hook 对 comm=sh 放行 dyntransition）；
   `resetprop` 通过 PATH 里的 `payload/bin/resetprop` 找到。
3. **WebUI**（SDK civetweb，静态文件取 `webroot/`）：
   - `GET /`、`/index.html`：读 `<priv>/webroot/index.html` 模板并注入 `__OMK_TOKEN__`、`__OMK_SETTINGS__`（不缓存）
   - `GET /omk-ksu-shim.js`：实现 `window.ksu`（`exec` / `spawn` / `getPackagesInfo` / `enableEdgeToEdge`）
     → `POST /api/exec`、同步 XHR `GET /api/packages`
   - `POST /api/exec`：`{cmd, args[]}` → 用 `/system/bin/sh -c` 执行（超时 120s，长命令 300s）
     → `{errno, stdout, stderr}`；前端所有 `--webui-*` 命令直接落到 payload 的 keymint / inject 上；
     `--webui-get-diagnostics` 会在命令前先切到 `u:r:keystore:s0`（shell 域查不到系统 KeyMint HAL）
   - `GET /api/packages`：`pm list packages -U --show-versioncode`（旧机型回退 `-U`）解析成 JSON
   - `GET/POST /api/settings`：把语言/外观（`omk-language` / `omk-appearance`）存到
     `/data/adb/omk/webui-settings.json`，下次打开页面自动注入（另有 cookie `omk_ls` 兵备）
   - `GET /module_dir.txt`、`GET /internal/{insets,colors}.css`
   - 所有接口：仅回环地址 + 必须带 `X-OMK-Token`（页面里注入的随机 token）+ 校验 Origin/Referer
4. **卸载**：按 cmdline 精准杀本模块进程 → 卸载内核 Hook → 删安装树（带标记或确认是 OMK）
   → `rm -rf /data/adb/omk /data/misc/keystore/omk`。

## 与 5.0.2-r4 版的功能对照

- UI：用的是上游最新前端（v1.4.6 的 `index-B5UOklRg.js`，比 5.0.2-r4 的 v379 新），
  布局/页面（主页状态、Keybox 检查器/活动记录、应用目标、更换 Keybox、
  安全补丁同步/恢复、PIF 指纹、RKP、ADB/诊断、设置里的语言/外观/缩放等）一致且更新。
- 后端命令：前端用到的 36 个 `--webui-*` 命令里，keymint/inject 实现了 28 个；
  未实现的 8 个（与 5.0.2-r4 版一样）：`--webui-repair-rkp`、`--webui-rkp-{issue,list,import,remove}`、
  `--webui-purge-app-keys`、`--webui-get-soter-local`、`--webui-set-soter-local-base64`
  （上游二进制本身就没编译这些分支，点了会返回 `unsupported WebUI command` 错误提示）。
- 依赖 Zygisk Next 的应用侧功能（PIF 指纹开关、StrongBox 功能掩码等）：SKP 没有 Zygisk，不可用
  （与 v12 版结论一致）；PIF 配置读写/列表命令本身在 keymint 里，能读到状态但开关不生效。
- 5.0.2-r4 另外用 `omk-extra.js` 隐藏了 SOTER 弹窗、把 RKP 按钮置灰、加了缺 Keybox 横幅；
  本版未搬这些补丁（保持上游原样 UI），也不再需要它们。
- 5.0.2-r4 把二进制改名成了 `kwrkmint/kwrkinj` 并自写 supervisor；本版直接用上游的
  `keymint/inject + daemon + daemon-injector + service.sh`，只把 daemon 启动方式改成写 attr/current 切到 keystore 域。

## 安装与验证

1. 先卸载旧的 `OMK修复版 5.0.2-r4`（不同 ID32，否则两套模块会同时改同一个
   `/data/adb/modules/oh_my_keymint` 和 `/data/adb/omk`）；同 ID32 的旧 omk_skp 直接覆盖安装即可。
2. 管理器 → 模块 → 选 `omk_skp-1.4.6-299-8154d0f-skp.2.zip` 安装 → 重启。
3. 检查：`ls /data/adb/modules/oh_my_keymint`、`/data/adb/omk/*.pid`、
   `/data/misc/keystore/omk/logs/keymint.log`；管理器里打开模块 WebUI 应直接是完整页面。

## 已做的检查

- `tools/build-local.sh`：clang-18 + NDK r26d sysroot 编出 aarch64 `libomk_skp.so`（无警告）
- `tools/check_module.py --id32 …`：包结构符合 SKRoot 规范
- 主机端单测（`/root/tmp/webui_host_test.cpp`，直接 include `src/webui_section.inc`）：
  JSON 请求解析/转义、shell 引号、`run_capture`（退出码 / stdout / stderr 分离 / 超时 / 二进制安全）、
  index 模板注入、token/Origin/回环校验、`/api/exec` 应答、`/api/settings` 读写，均通过
- 真机（skp.2 修复后实测）：keymint 守护/主进程均在 `u:r:keystore:s0`；`inject --webui-get-tee-status` 返回 `normal`；
  `keymint --webui-get-diagnostics` 返回 `tee.available`（Keymint HAL: 3）；injector 不再反复注入；
  从 keystore 域执行 `inject` 注入 keystore2 成功（rc=0）。

## skp.2 修复内容

1. `service.sh` 的 daemon 启动从 `runcon u:r:keystore:s0` 改为写 `/proc/self/attr/current` 后 exec
   （该设备 toybox runcon 不生效，导致 keymint 实际跑在 shell 域：system KeyMint HAL 查询被拒、
   RPC worker 线程取不到 peer uid 被 authorizer 拒绝 → 首页「TEE 状态：需要注意」）。
2. avc 放行白名单新增 `rpc-`（rsbinder RPC 工作线程 comm 为 `rpc-conn`，不在原白名单内，
   shell 域下 `setsockopt/getsockopt(SO_PEERCRED)` 被 SELinux 拒）。
3. `module.cpp` 改用绝对路径执行 `post-fs-data.sh`/`service.sh`，避免 `MODDIR=.` 让
   `daemon-injector` 的注入器路径对不上 `/proc/<pid>/maps` 而每 ~18s 反复注入 keystore2。
4. WebUI `/api/exec` 对 `--webui-get-diagnostics` 先切 keystore 域再执行，
   诊断面板 TEE 字段恢复 `available / Keymint HAL: 3`。

## 重建

```bash
bash tools/build-local.sh
python3 tools/pack.py --module omk_skp --version 1.4.6-299-8154d0f-skp.2 \
  --so dist/libomk_skp.so --webroot resources/webroot \
  --payload resources/payload -o dist
python3 ../OMK-SKP_v12/tools/check_module.py dist/omk_skp-1.4.6-299-8154d0f-skp.2.zip \
  --id32 7Kq2mW9tYbX4cR8nZaP3sVd6hLf1jUgE
```
