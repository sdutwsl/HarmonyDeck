#!/usr/bin/env bash
# HarmonyDeck M3 Stage 4: Integrated 3D Interactive Application with Audio & Input Verification
set -euo pipefail

base=$(cat /tmp/harmonydeck-m2-ygKCja/device-path 2>/dev/null || echo "/data/storage/el2/base/files/fex/m2-EQQirf")
device=${1:-ohos@matebook}
binary="$base/run-GCXaZm/FEX"

echo "=== HarmonyDeck M3 Stage 4: Executing Full 3D D3D11 + WASAPI Audio + Input on $device ==="

ssh -p 8022 -o BatchMode=yes "$device" "sh -s -- '$base' '$binary'" <<'OHOS'
set -u
base=$1
binary=$2
run=$(mktemp -d "$base/m3-stage4-XXXXXX")
echo "RUN=$run"
export HOME="$run" XDG_RUNTIME_DIR="$run" TMPDIR="$run" FEX_ROOTFS="$base/rootfs"
export FEX_APP_DATA_LOCATION="$run/data/" FEX_APP_CONFIG_LOCATION="$run/config/"
export FEX_SERVERSOCKETPATH="$(basename "$run").sock"
export FEX_SILENTLOG=0 FEX_OUTPUTLOG=stderr
export FEX_DUMPGPRS=1
export FEX_ENV="LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so"
export WINEPREFIX="$run/prefix" WINEARCH=win64 WINESERVER="$base/layout/usr/lib/wine/wineserver64" WINELOADER="$base/layout/usr/lib/wine/wine64"
export WINEDLLPATH="$base/rootfs/usr/lib/x86_64-linux-gnu/wine" DISPLAY= WAYLAND_DISPLAY=wayland-0
export WINEDLLOVERRIDES="d3d11,dxgi=n,b;d3dcompiler_47=b,n;mmdevapi=b;winealsa=b;mscoree,mshtml="
export WINEDEBUG="+winmm,+mmdevapi,+alsa,warn+all,err+all"
export OHAUDIO_SOCKET="$run/ohaudio.sock"

mkdir -p "${FEX_APP_DATA_LOCATION}Server" "$FEX_APP_CONFIG_LOCATION"
mkdir -p "$WINEPREFIX"
cp -a "$base/prefix-seed/." "$WINEPREFIX/"

# Copy DXVK DLLs and d3dcompiler_47 into Windows system32 and app directory
cp -f "$base/d3d11.dll" "$WINEPREFIX/drive_c/windows/system32/d3d11.dll"
cp -f "$base/dxgi.dll" "$WINEPREFIX/drive_c/windows/system32/dxgi.dll"
cp -f "$base/d3d11.dll" "$run/d3d11.dll"
cp -f "$base/dxgi.dll" "$run/dxgi.dll"
cp -f "$base/rootfs/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/d3dcompiler_47.dll" "$WINEPREFIX/drive_c/windows/system32/d3dcompiler_47.dll"
cp -f "$base/rootfs/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/d3dcompiler_47.dll" "$run/d3dcompiler_47.dll"

# Deploy patched mmdevapi.dll into Windows system32
cp -f "$base/rootfs/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/mmdevapi.dll" "$WINEPREFIX/drive_c/windows/system32/mmdevapi.dll"
cp -f "$base/rootfs/usr/lib/x86_64-linux-gnu/wine/x86_64-windows/mmdevapi.dll" "$run/mmdevapi.dll"

# Deploy test executable
cp -f "$base/pe_d3d11_audio_cube.exe" "$run/pe_d3d11_audio_cube.exe"

# 1. Start virgl_test_server with Venus enabled
export LD_LIBRARY_PATH="$base/virgl:/system/lib64"
export WINEHUA_VIRGL_LOG_PATH="$run/virgl_diag.log"
export WINEHUA_RESOURCE_TRACE=1
export VKR_WINEHUA_SHADOW_TRACE=1

mkdir -p "$base/rootfs/tmp"
rm -f "$run/vtest.sock" "$base/rootfs/tmp/vtest.sock"
"$base/virgl/virgl_test_server" --venus --no-virgl --no-fork --multi-clients --socket-path "$run/vtest.sock" >"$run/virgl.log" 2>&1 &
virgl_pid=$!

for i in $(seq 1 20); do
    if [ -S "$run/vtest.sock" ]; then break; fi
    sleep 0.1
done
ln -sf "$run/vtest.sock" "$base/rootfs/tmp/vtest.sock"

# 2. Start native hd_audio_server
"$base/hd_audio_server" --socket "$run/ohaudio.sock" > "$run/audio_server.log" 2>&1 &
audio_pid=$!

for i in $(seq 1 20); do
    if [ -S "$run/ohaudio.sock" ]; then break; fi
    sleep 0.1
done

# Vulkan loader and Venus env in shell
export VK_LOADER_DEBUG=all
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json
export VK_LOADER_LAYERS_DISABLE="~all~"
export VN_DEBUG=vtest,init,result,no_abort,wsi
export VN_PERF=no_fence_feedback,no_semaphore_feedback,no_async_queue_submit,no_cmd_batching
export VTEST_SOCKET_NAME="$run/vtest.sock"
export MESA_DISK_CACHE_DISABLE=true
export MESA_SHADER_CACHE_DISABLE=true
export WINEHUA_DXVK_RELAXED_FEATURES=1
export DXVK_WINEHUA_RELAXED_FEATURES=1
export WINEHUA_DXVK_TRACE_PRESENT_IMAGE=1
export DXVK_WINEHUA_TRACE_FLOW=1
export DXVK_LOG_LEVEL=info

# 3. Configure FEX app config
cat > "$FEX_APP_CONFIG_LOCATION/Config.json" << JSON
{
  "Env": [
    "LD_PRELOAD=/lib/x86_64-linux-gnu/wine-tmpdir-probe.so",
    "LD_LIBRARY_PATH=/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu",
    "OHAUDIO_SOCKET=$run/ohaudio.sock",
    "VK_LOADER_DEBUG=all",
    "VK_LOADER_LAYERS_DISABLE=~all~",
    "VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json",
    "VN_DEBUG=vtest,init,result,no_abort,wsi",
    "VN_PERF=no_fence_feedback,no_semaphore_feedback,no_async_queue_submit,no_cmd_batching",
    "VTEST_SOCKET_NAME=$run/vtest.sock",
    "MESA_DISK_CACHE_DISABLE=true",
    "MESA_SHADER_CACHE_DISABLE=true",
    "WINEHUA_DXVK_RELAXED_FEATURES=1",
    "DXVK_WINEHUA_RELAXED_FEATURES=1",
    "WINEHUA_DXVK_TRACE_PRESENT_IMAGE=1",
    "DXVK_WINEHUA_TRACE_FLOW=1",
    "DXVK_LOG_LEVEL=info"
  ]
}
JSON

# 4. Set wine registry drivers
cat >> "$WINEPREFIX/user.reg" << 'REG'

[Software\\Wine\\Drivers] 1700000000
#time=1df000000000000
"Audio"="alsa"
"Graphics"="wayland"
REG

# 5. Start hd_compositor
"$base/hd_compositor" --socket wayland-0 --tcp-sink 127.0.0.1:8345 --dump-ppm "$run/frame-cube.ppm" --timeout 60 --max-frames 40 >"$run/comp.log" 2>&1 &
comp_pid=$!

for i in $(seq 1 20); do
    if [ -S "$run/wayland-0" ]; then break; fi
    sleep 0.1
done

# 6. Execute 3D Audio Cube application
echo "Starting pe_d3d11_audio_cube.exe under FEX + Wine..."
cd "$run"
"$binary" "$WINELOADER" "$run/pe_d3d11_audio_cube.exe" --automation --frames 20 >"$run/output.log" 2>&1
status=$?

# Teardown background servers
kill $comp_pid 2>/dev/null || true
kill $audio_pid 2>/dev/null || true
kill $virgl_pid 2>/dev/null || true

echo "STATUS=$status"
cat "$run/output.log"
echo "=== AUDIO SERVER LOG ==="
cat "$run/audio_server.log"
echo "=== COMPOSITOR LOG ==="
cat "$run/comp.log" 2>/dev/null || true

if [ -f "$run/frame-cube.ppm" ]; then
    echo "FRAME_CUBE_PPM_EXISTS=1 size=$(wc -c < "$run/frame-cube.ppm")"
    cp "$run/frame-cube.ppm" "$base/frame-cube.ppm"
fi

rm -f "$run/ohaudio.sock" "$run/vtest.sock"

if [ "$status" -eq 42 ]; then
    echo "=== HARMONYDECK M3 STAGE 4 SUCCESS: STATUS=42 ==="
    exit 0
else
    echo "=== HARMONYDECK M3 STAGE 4 FAILED: STATUS=$status ==="
    exit "$status"
fi
OHOS
