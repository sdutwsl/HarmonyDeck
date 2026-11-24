#!/usr/bin/env bash
# Build + self-sign a probe for HarmonyOS. Run inside distrobox ubuntu-harmony.
set -euo pipefail
SDK=${OHOS_NDK:-$HOME/apps/HW/ohos-native-linux}
SIGN=$HOME/apps/HW/command-line-tools/sdk/default/openharmony/toolchains/lib/binary-sign-tool
src=$1; out=${2:-${1%.c}}; shift 2 || true
$SDK/llvm/bin/aarch64-unknown-linux-ohos-clang --sysroot=$SDK/sysroot -O2 -o "$out.unsigned" "$src" "$@"
$SIGN sign -inFile "$out.unsigned" -outFile "$out" -selfSign 1 | grep -q success
chmod +x "$out"; rm -f "$out.unsigned"
echo built "$out"
