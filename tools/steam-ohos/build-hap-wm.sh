#!/usr/bin/env bash
# Build the aarch64 glibc minimal EWMH X11 window manager (hd-wm) for HarmonyDeck HAP.
#
# Run in ubuntu-harmony:
#   tools/steam-ohos/build-hap-wm.sh <out_bin_path> [runtime_dir]
# Example:
#   tools/steam-ohos/build-hap-wm.sh /tmp/hd-wm-out/hd-wm artifacts/steam-ohos
set -euo pipefail

out=${1:?Supply output path for hd-wm}
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=$(cd -- "$here/../.." && pwd -P)
runtime=${2:-$repo/artifacts/steam-ohos}
sysroot=${HD_GLIBC_SYSROOT:-/tmp/arm64_cross_sysroot}
glibc=$sysroot/usr/aarch64-linux-gnu
crt=$sysroot/usr/lib/gcc-cross/aarch64-linux-gnu/13
noble_lib=$runtime/sysroot_noble/usr/lib/aarch64-linux-gnu
sdk=${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}/sdk/default/openharmony/native
work=$(mktemp -d /tmp/hd-ncp-wm-XXXXXX)
trap 'rm -rf -- "$work"' EXIT

mkdir -p -- "$(dirname -- "$out")"

"$sdk/llvm/bin/clang" --target=aarch64-linux-gnu --sysroot="$sysroot" \
    -isystem "$glibc/include" -idirafter /usr/include \
    -Wall -Wextra -O2 -fPIE -pthread \
    -c "$here/hd_wm.c" -o "$work/hd_wm.o"

aarch64-linux-gnu-ld -pie -z separate-code -dynamic-linker /lib/ld-linux-aarch64.so.1 \
    -o "$out" \
    "$glibc/lib/Scrt1.o" "$glibc/lib/crti.o" "$crt/crtbeginS.o" \
    "$work/hd_wm.o" \
    "$noble_lib/libX11.so.6" "$noble_lib/libXrandr.so.2" \
    -rpath-link "$noble_lib" \
    "$glibc/lib/libc.so.6" "$glibc/lib/libc_nonshared.a" \
    --as-needed "$glibc/lib/ld-linux-aarch64.so.1" \
    "$crt/crtendS.o" "$glibc/lib/crtn.o"

chmod 0755 "$out"
echo "Built $out:"
ls -lh "$out"
readelf -dW "$out" | grep NEEDED
