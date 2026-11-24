#!/usr/bin/env bash
# HarmonyDeck M3 Audio verification test script
set -euo pipefail

base=$(cat /tmp/harmonydeck-m2-ygKCja/device-path 2>/dev/null || echo "/data/storage/el2/base/files/fex/m2-EQQirf")
device=${1:-ohos@matebook}
binary="$base/run-GCXaZm/FEX"

ssh -p 8022 -o BatchMode=yes "$device" "sh -s -- '$base' '$binary'" <<'OHOS'
set -u
base=$1
binary=$2
run=$(mktemp -d "$base/m3-audio-XXXXXX")
echo "RUN=$run"
export HOME="$run" XDG_RUNTIME_DIR="$run" TMPDIR="$run" FEX_ROOTFS="$base/rootfs"
export FEX_APP_DATA_LOCATION="$run/data/" FEX_APP_CONFIG_LOCATION="$run/config/"
export FEX_SERVERSOCKETPATH="$(basename "$run").sock"
export FEX_SILENTLOG=0 FEX_OUTPUTLOG=stderr
export FEX_DUMPGPRS=1
export FEX_ENV="LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so"
export WINEPREFIX="$run/prefix" WINEARCH=win64 WINESERVER="$base/layout/usr/lib/wine/wineserver64" WINELOADER="$base/layout/usr/lib/wine/wine64"
export WINEDLLPATH="$base/rootfs/usr/lib/x86_64-linux-gnu/wine" DISPLAY= WAYLAND_DISPLAY=
export WINEDEBUG="+winmm,+mmdevapi,+alsa,warn+all,err+all,fixme+all"
export OHAUDIO_SOCKET="$run/ohaudio.sock"

mkdir -p "${FEX_APP_DATA_LOCATION}Server" "$FEX_APP_CONFIG_LOCATION"
mkdir -p "$WINEPREFIX"
cp -a "$base/prefix-seed/." "$WINEPREFIX/"

# Start hd_audio_server listening on $run/ohaudio.sock
"$base/hd_audio_server" --socket "$run/ohaudio.sock" > "$run/audio_server.log" 2>&1 &
server_pid=$!

for i in $(seq 1 30); do
    if [ -S "$run/ohaudio.sock" ]; then break; fi
    sleep 0.1
done

if [ ! -S "$run/ohaudio.sock" ]; then
    echo "ERROR: hd_audio_server failed to create socket!"
    cat "$run/audio_server.log"
    kill $server_pid 2>/dev/null || true
    exit 1
fi

echo "hd_audio_server is running and listening on $run/ohaudio.sock"

cp -f "$base/pe_wasapi_hello.exe" "$run/pe_wasapi_hello.exe"

cat > "$FEX_APP_CONFIG_LOCATION/Config.json" << JSON
{
  "Env": [
    "LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so",
    "LD_LIBRARY_PATH=/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu",
    "OHAUDIO_SOCKET=$run/ohaudio.sock",
    "WINEDEBUG=+winmm,+mmdevapi,+alsa,warn+all,err+all,fixme+all"
  ]
}
JSON

cd "$run"
"$binary" "$WINELOADER" "$run/pe_wasapi_hello.exe" >"$run/output.log" 2>&1
status=$?

echo "STATUS=$status"
cat "$run/output.log"
echo "=== AUDIO SERVER LOG ==="
cat "$run/audio_server.log"

kill $server_pid 2>/dev/null || true
rm -f "$run/ohaudio.sock"
exit $status
OHOS
