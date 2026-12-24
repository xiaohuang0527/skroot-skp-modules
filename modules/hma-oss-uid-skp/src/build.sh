#!/bin/bash
set -euo pipefail
B=/root/projects/hma_uid_skp
SDK=/root/projects/omk_cmk_skp/sdk
N=/root/projects/android-ndk-r26d/toolchains/llvm/prebuilt/linux-x86_64
export TMPDIR=/root/tmp
clang++-18 --target=aarch64-linux-android24 \
  --sysroot=$N/sysroot -resource-dir=$N/lib/clang/17 \
  --rtlib=compiler-rt --unwindlib=libunwind --ld-path=/usr/bin/ld.lld-18 \
  -nostdlib++ -std=c++20 -fPIC -shared -fvisibility=hidden \
  -fno-stack-protector -fno-rtti -fno-exceptions \
  -ffunction-sections -fdata-sections \
  -I "$SDK/include" -L"$N/lib/clang/17/lib/linux/aarch64" \
  -o "$B/out/libhma_uid_skp.so" "$B/src/hma_uid_skp.cpp" \
  "$SDK/lib/libkernel_module_kit_static.a" \
  "$N/sysroot/usr/lib/aarch64-linux-android/libc++_static.a" \
  "$N/sysroot/usr/lib/aarch64-linux-android/libc++abi.a" \
  -Wl,-O2 -Wl,--gc-sections -Wl,-z,max-page-size=16384 -s
echo built
