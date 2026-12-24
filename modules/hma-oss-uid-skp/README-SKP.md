# HMA-OSS UID SKP — SKRoot Pro port of [qiulai22/hma-oss-uid](https://github.com/qiulai22/hma-oss-uid)

This module packages **HMA-OSS UID v1.5-867ba96d** (GPL-3.0-or-later; upstream
HMA-OSS by frknkrc44, UID branch by Moderate-Qi / qiulai22) as an **SKRoot Pro
(SKP) module** and runs it through **NyaZygisk SKP** (Zygisk base for SKRoot).

## What is inside

| File | Purpose |
| --- | --- |
| `libhma_uid_skp.so` | SKRoot module main (`skroot_module_main`): exposes the module dir to NyaZygisk SKP and installs `manager.apk` after boot. |
| `zygisk/arm64-v8a.so` | Upstream HMA-OSS UID Zygisk module (ZygoteLoader; unmodified). |
| `classes.dex` | Upstream Java payload loaded into `system_server` (ZygoteLoader EntryPoint `org.frknkrc44.hma_oss.zygote.ZygoteEntry`). |
| `packages/android` | Upstream scope marker: Java hooks only load into `system_server`. |
| `manager.apk` | Upstream HMA-OSS UID manager app (`org.frknkrc44.hma_oss`), installed for user 0 after first boot if missing. |
| `module.prop` | Zygisk module metadata (copied to `/data/adb/modules/<ID32>/module.prop`). |
| `LICENSE.md` | Upstream GPL-3.0 license (verbatim). |

## How it runs on this device

1. SKRoot starts `libhma_uid_skp.so`'s `skroot_module_main` early in boot (before zygote64).
   It forks a detached child that creates `/data/adb/modules/HMAOSSUIDSKP20261224aZ9xK7mP3vR8/`
   with `module.prop`, `zygisk -> <module_dir>/zygisk`, `classes.dex -> <module_dir>/classes.dex`,
   `packages -> <module_dir>/packages`, and labels the module dir `system_file` with chcon.
2. NyaZygisk SKP's boot script sees the module's `zygisk/arm64-v8a.so` as well and refreshes
   its usual exposure links (`module.prop`, `zygisk`, `config/data/cache`) + SELinux labels.
3. NyaZygisk's zygiskd loads `zygisk/arm64-v8a.so` into `zygote64`; the upstream module calls
   `api->getModuleDir()` and reads `classes.dex` + `packages/android` from the exposed dir,
   then hooks `system_server` (Java side) and prepares the UID filter in child zygotes
   (native seccomp-notify side, via the registered Zygisk companion).
4. After `sys.boot_completed`, the SKRoot module child checks `pm path org.frknkrc44.hma_oss`
   and runs `pm install -r --user 0 <module_dir>/manager.apk` when the manager is not installed.

## SKRoot port changes

- Upstream is a Magisk/KernelSU Zygisk module powered by ZygoteLoader (Gradle plugin).
  The upstream `zygisk/arm64-v8a.so`, `classes.dex`, `packages/android` and `module.prop`
  are shipped unmodified.
- Upstream Magisk install scripts (`customize.sh`, `action.sh`, `hmaoss.sh`,
  `update_desc.sh`, `migration/*`) are Magisk-specific and are not shipped.
  A single SKRoot wrapper replaces them: expose dir + manager APK install + cleanup.
- Widget/status text (`module.prop` description updates) is not implemented; check
  the HMA-OSS UID manager app for the service/UID filter state.
- Requires **NyaZygisk SKP** (zygisk base) — SKRoot Pro alone has no Zygisk.

## Notes / limits

- ARM64 only, Android 10 (API 29) and up, as upstream.
- The manager APK is installed automatically for user 0 after first boot; you can
  also install `manager.apk` manually from this zip.
- Upstream's SELinux/filesystem layout (`/data/misc/hide_my_applist_*`) is written by
  the `system_server` Java service; no extra SKRoot config needed.

## GPL-3.0-or-later notice

This package contains a derivative of HMA-OSS UID
(https://github.com/qiulai22/hma-oss-uid), licensed under GPL-3.0-or-later.
The upstream source is available at the repository above; build with the upstream
Gradle project (AGP 9.5 / ZygoteLoader 31873078e5).
This SKRoot wrapper source is `hma_uid_skp.cpp` (same author as the port).
