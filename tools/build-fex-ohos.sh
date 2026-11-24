#!/usr/bin/env bash
# Cross-build FEX-Emu for HarmonyOS (aarch64, musl, static libc++).
# Run inside the ubuntu-harmony distrobox. Needs FEX checked out with submodules
# at $FEX_SRC (default: ./third_party/FEX). Applies the patches in patches/fex/
# and patches/fex/ohos_compat.h is force-included.
#
# Result: $FEX_SRC/build-ohos/Bin/{FEX,FEXServer} (aarch64 OHOS, dep: libc.so only).
# Self-sign with the SDK binary-sign-tool before running on device; the guest
# x86_64 program needs no signing (FEX reads it as data and JITs it).
set -euo pipefail
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
source_dir=$(cd -- "${FEX_SRC:-$repo/third_party/FEX}" && pwd -P)
build_dir=$source_dir/build-ohos
sdk=${OHOS_NDK:-$HOME/apps/HW/ohos-native-linux}
toolchain=$sdk/build/cmake/ohos.toolchain.cmake

if [[ ! -f "$toolchain" ]]; then
  printf 'OHOS toolchain not found at %s. Set OHOS_NDK to the native SDK directory.\n' "$toolchain" >&2
  exit 1
fi

for patch_file in "$repo/patches/fex/fex-ohos.patch" "$repo/patches/fex/fex-ohos-runtime.patch"; do
  if git -C "$source_dir" apply --check "$patch_file" 2>/dev/null; then
    git -C "$source_dir" apply "$patch_file"
  else
    git -C "$source_dir" apply --reverse --check "$patch_file"
  fi
done

extra_flags="-include \"$repo/patches/fex/ohos_compat.h\" -I \"$source_dir/FEXCore/include\" -D__OHOS__=1"
cmake -S "$source_dir" -B "$build_dir" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$toolchain" -DOHOS_ARCH=arm64-v8a -DOHOS_STL=c++_static \
  -DTUNE_CPU=none \
  -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=OFF -DENABLE_LTO=FALSE -DENABLE_CCACHE=FALSE \
  -DBUILD_FEXCONFIG=FALSE -DCMAKE_CXX_SCAN_FOR_MODULES=OFF \
  -DCMAKE_CXX_FLAGS="$extra_flags" -DCMAKE_C_FLAGS="$extra_flags" \
  -DENABLE_JEMALLOC_GLIBC_ALLOC=FALSE -DENABLE_FEX_ALLOCATOR=FALSE -DENABLE_JEMALLOC=FALSE \
  -DBUILD_FEX_LINUX_TESTS=FALSE -DBUILD_THUNKS=FALSE -DENABLE_OFFLINE_TELEMETRY=FALSE \
  -DENABLE_GDB_SYMBOLS=FALSE
cmake --build "$build_dir" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" --target FEX FEXServer
printf 'Built: %s/Bin/FEX and %s/Bin/FEXServer\n' "$build_dir" "$build_dir"
