#!/usr/bin/env bash
# HarmonyDeck M3 On-Screen GUI Presentation verification test script
set -euo pipefail

base=$(cat /tmp/harmonydeck-m2-ygKCja/device-path 2>/dev/null || echo "/data/storage/el2/base/files/fex/m2-EQQirf")
device=${1:-ohos@matebook}
binary="$base/run-GCXaZm/FEX"

ssh -p 8022 -o BatchMode=yes "$device" "sh -s -- '$base' '$binary'" <<'OHOS'
set -u
base=$1
binary=$2
run=$(mktemp -d "$base/m3-onscreen-XXXXXX")
echo "RUN=$run"
export HOME="$run" XDG_RUNTIME_DIR="$run" TMPDIR="$run" FEX_ROOTFS="$base/rootfs"
export FEX_APP_DATA_LOCATION="$run/data/" FEX_APP_CONFIG_LOCATION="$run/config/"
export FEX_SERVERSOCKETPATH="$(basename "$run").sock"
export FEX_SILENTLOG=0 FEX_OUTPUTLOG=stderr FEX_ENV="LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so"
export WINEPREFIX="$run/prefix" WINEARCH=win64 WINESERVER="$base/layout/usr/lib/wine/wineserver64" WINELOADER="$base/layout/usr/lib/wine/wine64"
export WINEDLLPATH="$base/rootfs/usr/lib/x86_64-linux-gnu/wine" DISPLAY= WAYLAND_DISPLAY=wayland-0 WINEDLLOVERRIDES="mscoree,mshtml="

mkdir -p "${FEX_APP_DATA_LOCATION}Server" "$FEX_APP_CONFIG_LOCATION"
mkdir -p "$WINEPREFIX"
cp -a "$base/prefix-seed/." "$WINEPREFIX/"

# Engage winewayland.drv
cat >> "$WINEPREFIX/user.reg" << 'REG'

[Software\\Wine\\Drivers] 1700000000
#time=1df000000000000
"Graphics"="wayland"
REG

# Start hd_compositor with TCP sink to HAP XComponent (127.0.0.1:8345)
"$base/hd_compositor" --socket wayland-0 --tcp-sink 127.0.0.1:8345 --dump-ppm "$run/frame-1.ppm" --timeout 20 --max-frames 100 >"$run/comp.log" 2>&1 &
comp_pid=$!

for i in $(seq 1 20); do
    if [ -S "$run/wayland-0" ]; then break; fi
    sleep 0.1
done

"$binary" "$WINELOADER" "$base/pe_gui_hello.exe" >"$run/output.log" 2>&1
status=$?

kill $comp_pid 2>/dev/null || true
echo "STATUS=$status"
cat "$run/output.log"
cat "$run/comp.log"
exit $status
OHOS
