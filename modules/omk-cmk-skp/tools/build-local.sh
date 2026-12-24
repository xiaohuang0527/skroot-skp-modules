#!/bin/bash
# Build libomk_skp.so on this host (proot aarch64 Ubuntu): native clang-18 + NDK r26d sysroot.
# Usage: bash tools/build-local.sh [out.so] [src.cpp]
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/dist/libomk_skp.so}
SRC=${2:-$ROOT/src/module.cpp}
N=/root/projects/android-ndk-r26d/toolchains/llvm/prebuilt/linux-x86_64
export TMPDIR=/root/tmp
mkdir -p "$(dirname "$OUT")"
clang++-18 --target=aarch64-linux-android24 \
  --sysroot=$N/sysroot -resource-dir=$N/lib/clang/17 \
  --rtlib=compiler-rt --unwindlib=libunwind --ld-path=/usr/bin/ld.lld-18 \
  -nostdlib++ -std=c++20 -fPIC -shared -fvisibility=hidden \
  -fno-stack-protector -fno-rtti -fno-exceptions \
  -ffunction-sections -fdata-sections \
  -I "$ROOT/sdk/include" -L$N/lib/clang/17/lib/linux/aarch64 \
  -o "$OUT" "$SRC" \
  "$ROOT/sdk/lib/libkernel_module_kit_static.a" \
  "$N/sysroot/usr/lib/aarch64-linux-android/libc++_static.a" \
  "$N/sysroot/usr/lib/aarch64-linux-android/libc++abi.a" \
  -Wl,-O2 -Wl,--gc-sections -s
echo "built: $OUT"
