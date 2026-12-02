#!/usr/bin/env bash
# Cross-build FEX and FEXServer as OHOS musl shared libraries (libhd_fex.so and
# libhd_fex_server.so) for HarmonyDeck HAP NCP packaging.
# Run inside the ubuntu-harmony distrobox with FEX_SRC pointing to a FEX checkout.
set -euo pipefail

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
fex_src=${FEX_SRC:-$repo/third_party/FEX}
if [[ ! -d "$fex_src" ]]; then
  printf 'FEX source directory not found at %s. Set FEX_SRC to a FEX checkout (base commit 727948a).\n' "$fex_src" >&2
  exit 1
fi
source_dir=$(cd -- "$fex_src" && pwd -P)
build_dir=$source_dir/build-ohos
sdk=${OHOS_NDK:-$HOME/apps/HW/ohos-native-linux}
toolchain=$sdk/build/cmake/ohos.toolchain.cmake
strip_tool=$sdk/llvm/bin/llvm-strip

if [[ ! -f "$toolchain" ]]; then
  printf 'OHOS toolchain not found at %s. Set OHOS_NDK to the native SDK directory.\n' "$toolchain" >&2
  exit 1
fi

patch_file="$repo/patches/fex/fex-ohos-hap-ncp.patch"
if [[ -f "$patch_file" ]]; then
  if git -C "$source_dir" apply -R --check "$patch_file" 2>/dev/null; then
    echo "Patch already applied: $(basename -- "$patch_file")"
  elif git -C "$source_dir" apply --check "$patch_file" 2>/dev/null; then
    echo "Applying patch: $(basename -- "$patch_file")"
    git -C "$source_dir" apply "$patch_file"
  elif [[ ! -f "$source_dir/FEXHeaderUtils/FEXHeaderUtils/Memory.h" ]]; then
    echo "ERROR: Failed to apply $patch_file to $source_dir" >&2
    exit 1
  fi
fi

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

cmake --build "$build_dir" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}" --target hd_fex hd_fex_server

out_dir="$repo/app/entry/libs/arm64-v8a"
mkdir -p "$out_dir"
cp "$build_dir/Source/Tools/FEXInterpreter/libhd_fex.so" "$out_dir/libhd_fex.so"
cp "$build_dir/Source/Tools/FEXServer/libhd_fex_server.so" "$out_dir/libhd_fex_server.so"
"$strip_tool" --strip-unneeded "$out_dir/libhd_fex.so" "$out_dir/libhd_fex_server.so"
ls -lh "$out_dir/libhd_fex.so" "$out_dir/libhd_fex_server.so"
