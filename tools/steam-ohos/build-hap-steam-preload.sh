#!/usr/bin/env bash
# Run in ubuntu-harmony. Pass the DroidDeck tools/linuxfs/preload directory
# from revision eabcfc7b74e34b364050c6449a3e233d9eb1b774 and the output .so path.
set -euo pipefail

upstream=${1:?Supply the DroidDeck preload source directory}
out=${2:?Supply the output libohos_steam_preload.so path}
here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
sysroot=${HD_GLIBC_SYSROOT:-/tmp/arm64_cross_sysroot}
glibc=$sysroot/usr/aarch64-linux-gnu
crt=$sysroot/usr/lib/gcc-cross/aarch64-linux-gnu/13
sdk=${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}/sdk/default/openharmony/native
work=$(mktemp -d /tmp/hd-ncp-preload-XXXXXX)
trap 'rm -rf -- "$work"' EXIT

for source in "$here/ohos_preload.c" "$here/hd_broker_client.c" "$upstream/sysv.c" "$upstream/webhelper.c"; do
    name=$(basename -- "$source" .c)
    "$sdk/llvm/bin/clang" --target=aarch64-linux-gnu --sysroot="$sysroot" \
        -isystem "$glibc/include" -I "$here/../../app/entry/src/main/cpp/include" \
        -DHD_HAP_BROKER -O2 -fPIC -pthread -c "$source" -o "$work/$name.o"
done
aarch64-linux-gnu-ld -shared -z defs -z separate-code --hash-style=gnu \
    -soname libohos_steam_preload.so -o "$out" "$glibc/lib/crti.o" "$crt/crtbeginS.o" \
    "$work/ohos_preload.o" "$work/hd_broker_client.o" "$work/sysv.o" "$work/webhelper.o" "$glibc/lib/libc.so.6" \
    "$glibc/lib/libc_nonshared.a" "$glibc/lib/ld-linux-aarch64.so.1" "$crt/libgcc.a" \
    "$crt/crtendS.o" "$glibc/lib/crtn.o"
