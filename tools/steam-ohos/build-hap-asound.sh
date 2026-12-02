#!/usr/bin/env bash
# Build the aarch64 glibc ALSA->OHAudio shim (libasound.so.2) and the standalone
# glibc audio test binary (hd-ncp-audio-probe) for HarmonyDeck HAP.
#
# Run in ubuntu-harmony:
#   tools/steam-ohos/build-hap-asound.sh <out_dir>
# Outputs:
#   <out_dir>/libasound.so.2
#   <out_dir>/hd-ncp-audio-probe
set -euo pipefail

out=${1:?Supply output directory}
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
repo=$(cd -- "$here/../.." && pwd -P)
sysroot=${HD_GLIBC_SYSROOT:-/tmp/arm64_cross_sysroot}
glibc=$sysroot/usr/aarch64-linux-gnu
crt=$sysroot/usr/lib/gcc-cross/aarch64-linux-gnu/13
sdk=${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}/sdk/default/openharmony/native
work=$(mktemp -d /tmp/hd-ncp-asound-XXXXXX)
trap 'rm -rf -- "$work"' EXIT

mkdir -p -- "$out"

# 1. Build versioned libasound.so.2 (aarch64 glibc)
"$sdk/llvm/bin/clang" --target=aarch64-linux-gnu --sysroot="$sysroot" \
    -isystem "$glibc/include" -idirafter /usr/include \
    -Wall -Wextra -Wno-unused-parameter -O2 -fPIC -pthread \
    -c "$here/libasound_ohos.c" -o "$work/libasound_ohos.o"

aarch64-linux-gnu-ld -shared -z defs -z separate-code --hash-style=gnu \
    -soname libasound.so.2 \
    --version-script="$here/libasound.ver" \
    -o "$out/libasound.so.2" \
    "$glibc/lib/crti.o" "$crt/crtbeginS.o" \
    "$work/libasound_ohos.o" \
    "$glibc/lib/libc.so.6" "$glibc/lib/libc_nonshared.a" \
    "$glibc/lib/ld-linux-aarch64.so.1" "$crt/libgcc.a" \
    "$crt/crtendS.o" "$glibc/lib/crtn.o"

# 2. Build standalone glibc audio probe linked against our libasound.so.2
"$sdk/llvm/bin/clang" --target=aarch64-linux-gnu --sysroot="$sysroot" \
    -isystem "$glibc/include" -idirafter /usr/include \
    -Wall -Wextra -O2 -fPIE -pthread \
    -c "$repo/probes/hd_ncp_audio_probe.c" -o "$work/audio_probe.o"

aarch64-linux-gnu-ld -pie -z separate-code -dynamic-linker /lib/ld-linux-aarch64.so.1 \
    -o "$out/hd-ncp-audio-probe" \
    "$glibc/lib/Scrt1.o" "$glibc/lib/crti.o" "$crt/crtbeginS.o" \
    "$work/audio_probe.o" \
    "$out/libasound.so.2" "$glibc/lib/libm.so.6" \
    "$glibc/lib/libc.so.6" "$glibc/lib/libc_nonshared.a" \
    --as-needed "$glibc/lib/ld-linux-aarch64.so.1" \
    "$crt/crtendS.o" "$glibc/lib/crtn.o"

echo "Built:"
ls -lh "$out/libasound.so.2" "$out/hd-ncp-audio-probe"
