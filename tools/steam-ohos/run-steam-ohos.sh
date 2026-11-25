#!/usr/bin/env bash
# Launch native ARM64 Steam on Huawei MateBook Pro (HarmonyOS HiShell domain)
# Usage:
#   tools/steam-ohos/run-steam-ohos.sh [--duration 30] [--tcp-sink 127.0.0.1:8345] [--dump-png out.png] [--lang en_US]
set -euo pipefail

REPO_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd -P)
DEVICE="${HD_DEVICE:-ohos@matebook}"
DURATION=30
TCP_SINK=""
DUMP_PNG=""
GEOMETRY="${HD_GEOMETRY:-1920x1080}"
STEAM_LANG="${HD_STEAM_LANG:-en_US.UTF-8}"
TZ_VAL="${HD_TZ:-Asia/Shanghai}"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --device)   DEVICE="$2"; shift 2 ;;
        --duration) DURATION="$2"; shift 2 ;;
        --tcp-sink) TCP_SINK="$2"; shift 2 ;;
        --dump-png) DUMP_PNG="$2"; shift 2 ;;
        --geometry) GEOMETRY="$2"; shift 2 ;;
        --lang)     STEAM_LANG="$2"; shift 2 ;;
        --tz)       TZ_VAL="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ "$DURATION" -gt 0 ]; then
    COMP_TIMEOUT=$((DURATION + 20))
    COMP_MAX_FRAMES=50000
else
    COMP_TIMEOUT=0
    COMP_MAX_FRAMES=0
fi
COMP_TCP_FLAG=""
COMP_INPUT_FLAG="--input-port 8347"
if [ -n "$TCP_SINK" ]; then
    COMP_TCP_FLAG="--tcp-sink $TCP_SINK"
    COMP_INPUT_FLAG="--input-sink 127.0.0.1:8346 --input-port 8347"
fi
COMP_DUMP_FLAG=""
if [ -n "$DUMP_PNG" ]; then
    COMP_DUMP_FLAG="--dump-ppm /data/storage/el2/base/files/steam/steam_frame.ppm"
fi

ssh -p 8022 "$DEVICE" "sh -s -- '$DURATION' '$COMP_TIMEOUT' '$COMP_MAX_FRAMES' '$COMP_TCP_FLAG' '$COMP_INPUT_FLAG' '$COMP_DUMP_FLAG' '$GEOMETRY' '$STEAM_LANG' '$TZ_VAL'" <<'OHOS'
set -u
DURATION="$1"
COMP_TIMEOUT="$2"
COMP_MAX_FRAMES="$3"
COMP_TCP_FLAG="$4"
COMP_INPUT_FLAG="$5"
COMP_DUMP_FLAG="$6"
GEOMETRY="$7"
STEAM_LANG="$8"
TZ_VAL="$9"

BASE=/data/storage/el2/base/files/steam
FEX_BASE=/data/storage/el2/base/files/fex/m2-EQQirf

rm -rf "$BASE/tmp/wnsysv/net" "$BASE/tmp/.X11-unix" "$BASE/tmp/.X0-lock" "$BASE/wayland_run" \
       "$BASE/steam_frame.ppm" "$BASE/steam_frame_live.ppm" "$BASE/tmp/vtest.sock" "$BASE/tmp/ohaudio.sock"
mkdir -p "$BASE/tmp/wnsysv/net" "$BASE/tmp/.X11-unix" "$BASE/wayland_run" "$BASE/home" "$FEX_BASE/rootfs/tmp"

export XDG_RUNTIME_DIR="$BASE/wayland_run"
export WAYLAND_DISPLAY=wayland-0
export HOME="$BASE/home"
export TMPDIR="$BASE/tmp"
export PATH="$BASE/bin:/bin:/usr/bin:/system/bin"
export LANG="$STEAM_LANG"
export LC_ALL="$STEAM_LANG"
export TZ="$TZ_VAL"
export GLIBC_TUNABLES=glibc.pthread.rseq=0
export DD_SYSV_DIR="$BASE/tmp/wnsysv"
export OHOS_STEAM_TMP="$BASE/tmp"
export OHOS_STEAM_SYSROOT="$BASE/sysroot_noble"
export OHOS_GLIBC_LD="$BASE/sysroot/lib/ld-linux-aarch64.so.1"
export OHOS_PRELOAD_SO="$BASE/sysroot/lib/libohos_steam_preload.so"
export OHOS_LIBRARY_PATH="$BASE/sysroot/lib:$BASE/steam_root/steamrtarm64:$BASE/steam_root/steamrtarm64/libs:$BASE/sysroot_noble/usr/lib/aarch64-linux-gnu:$BASE/sysroot_noble/usr/lib/aarch64-linux-gnu/pulseaudio"
export LIBGL_ALWAYS_SOFTWARE=1
export GALLIUM_DRIVER=llvmpipe
export LIBGL_DRIVERS_PATH="$BASE/sysroot_noble/usr/lib/aarch64-linux-gnu/dri"
export XKB_CONFIG_ROOT="$BASE/sysroot_noble/usr/share/X11/xkb"
export FONTCONFIG_PATH="$BASE/sysroot_noble/etc/fonts"
export HD_VTEST_SOCKET="$BASE/tmp/vtest.sock"
export HD_AUDIO_SOCKET="$BASE/tmp/ohaudio.sock"
export STEAM_STEAMRT_RECURSION_GUARD=1

# 1. Start shared Venus (virgl_test_server) for Proton/DXVK games
LD_LIBRARY_PATH="$FEX_BASE/virgl:/system/lib64" \
  "$FEX_BASE/virgl/virgl_test_server" --venus --no-virgl --no-fork --multi-clients \
  --socket-path "$HD_VTEST_SOCKET" > "$BASE/virgl.log" 2>&1 &
VIRGL_PID=$!

# 2. Start shared OHAudio server
"$FEX_BASE/hd_audio_server" --socket "$HD_AUDIO_SOCKET" > "$BASE/audio_server.log" 2>&1 &
AUDIO_PID=$!

# 3. Start Wayland compositor (HAP input sink 8346 + CLI input port 8347 + optional --tcp-sink / atomic --dump-ppm)
# shellcheck disable=SC2086
"$BASE/hd_compositor" --socket "$WAYLAND_DISPLAY" $COMP_INPUT_FLAG $COMP_TCP_FLAG $COMP_DUMP_FLAG \
  --max-frames "$COMP_MAX_FRAMES" --timeout "$COMP_TIMEOUT" > "$BASE/comp.log" 2>&1 &
COMP_PID=$!

i=0
while [ "$i" -lt 30 ]; do
    [ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ] && [ -S "$HD_VTEST_SOCKET" ] && break
    sleep 0.1
    i=$((i + 1))
done
ln -sf "$HD_VTEST_SOCKET" "$FEX_BASE/rootfs/tmp/vtest.sock"

# 4. Start Xwayland for Steam CEF at crisp resolution (default 1920x1080)
"$OHOS_GLIBC_LD" --preload "$OHOS_PRELOAD_SO" --library-path "$OHOS_LIBRARY_PATH" \
  "$BASE/sysroot_noble/usr/bin/Xwayland" :0 -ac -geometry "$GEOMETRY" -noreset -shm > "$BASE/xw.log" 2>&1 &
XW_PID=$!
sleep 2

# 5. Start native ARM64 Steam Big Picture (use Skia 2D software compositor instead of slow llvmpipe 3D GL)
export DISPLAY=:0
export OHOS_MAIN_EXE="$BASE/steam_root/steamrtarm64/steam"
"$OHOS_GLIBC_LD" --preload "$OHOS_PRELOAD_SO" --library-path "$OHOS_LIBRARY_PATH" \
  "$BASE/steam_root/steamrtarm64/steam" \
  -clientbeta steamdeck_publicbeta -noverifyfiles -skipinitialbootstrap \
  -no-cef-sandbox -cef-ozone-platform=x11 -cef-disable-gpu -cef-disable-gpu-compositing \
  -gamepadui -v > "$BASE/steam.log" 2>&1 &
STEAM_PID=$!

cleanup() {
    kill "$STEAM_PID" "$XW_PID" "$COMP_PID" "$AUDIO_PID" "$VIRGL_PID" 2>/dev/null || true
    sleep 1
    kill -9 "$STEAM_PID" "$XW_PID" "$COMP_PID" "$AUDIO_PID" "$VIRGL_PID" 2>/dev/null || true
    wait "$STEAM_PID" "$XW_PID" "$COMP_PID" "$AUDIO_PID" "$VIRGL_PID" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

if [ "$DURATION" -gt 0 ]; then
    sleep "$DURATION"
    cp "$BASE/steam_frame.ppm" "$BASE/steam_frame_live.ppm" 2>/dev/null || true
    echo "=== COMP FRAMES ==="
    grep -E "HD_COMPOSITOR_FRAME|HD_COMPOSITOR_TOPLEVEL" "$BASE/comp.log" | tail -n 5 || true
    echo "=== PPM ==="
    ls -la "$BASE/steam_frame_live.ppm" 2>/dev/null || true
else
    wait "$STEAM_PID"
fi
OHOS

if [ -n "$DUMP_PNG" ]; then
    TMP_PPM="$(mktemp /tmp/hd_steam_XXXXXX.ppm)"
    trap 'rm -f "$TMP_PPM"' EXIT
    scp -P 8022 "$DEVICE:/data/storage/el2/base/files/steam/steam_frame_live.ppm" "$TMP_PPM"
    python3 "$REPO_ROOT/tools/steam-ohos/ppm_to_png.py" "$TMP_PPM" "$DUMP_PNG"
fi
