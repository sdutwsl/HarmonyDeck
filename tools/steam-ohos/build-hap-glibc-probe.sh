#!/usr/bin/env bash
# Run in ubuntu-harmony: build-hap-glibc-probe.sh /tmp/hd-ncp-XXX/hd-ncp
# Put the patched ld-linux-aarch64.so.1 and libc.so.6 beside the output.
# Send that directory to /data/storage/el2/base/haps/entry/files/ with
# hdc file send -b app.hdeck.launcher, then launch EntryAbility with
# --pb hdRunGlibcProbe true. HD_NAPI logs the NCP PID and exit status.
# The guest stdout/stderr is saved to hd-ncp/ncp-<pid>.log.
set -euo pipefail

out=${1:?Supply the staging directory named hd-ncp}
probe=${2:-hd_ncp_glibc_probe}
case "$probe" in
    hd_ncp_glibc_probe|hd_ncp_broker_probe) ;;
    *) echo "Unknown probe: $probe" >&2; exit 2 ;;
esac
repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
sysroot=${HD_GLIBC_SYSROOT:-/tmp/arm64_cross_sysroot}
glibc=$sysroot/usr/aarch64-linux-gnu
crt=$sysroot/usr/lib/gcc-cross/aarch64-linux-gnu/13
sdk=${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}/sdk/default/openharmony/native
work=$(mktemp -d /tmp/hd-ncp-build-XXXXXX)
trap 'rm -rf -- "$work"' EXIT

mkdir -p -- "$out"
"$sdk/llvm/bin/clang" --target=aarch64-linux-gnu --sysroot="$sysroot" \
    -isystem "$glibc/include" -Wall -Wextra -Werror -O2 -fPIE -pthread \
    -c "$repo/probes/$probe.c" -o "$work/probe.o"
aarch64-linux-gnu-ld -pie -z separate-code -dynamic-linker /lib/ld-linux-aarch64.so.1 \
    -o "$out/${probe//_/-}" "$glibc/lib/Scrt1.o" "$glibc/lib/crti.o" "$crt/crtbeginS.o" \
    "$work/probe.o" "$glibc/lib/libc.so.6" "$glibc/lib/libc_nonshared.a" \
    --as-needed "$glibc/lib/ld-linux-aarch64.so.1" "$crt/crtendS.o" "$glibc/lib/crtn.o"
