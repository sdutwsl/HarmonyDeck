#!/usr/bin/env bash
# HarmonyDeck Linux native Vulkan verification test under FEX
set -euo pipefail

base="/data/storage/el2/base/files/fex/m2-EQQirf"
device=${1:-ohos@matebook}
binary="$base/run-GCXaZm/FEX"

ssh -p 8022 -o BatchMode=yes "$device" "sh -s -- '$base' '$binary'" <<'OHOS'
set -u
base=$1
binary=$2
run=$(mktemp -d "$base/m3-linvk-XXXXXX")
echo "RUN=$run"
export HOME="$run" XDG_RUNTIME_DIR="$run" TMPDIR="$run" FEX_ROOTFS="$base/rootfs"
export FEX_APP_DATA_LOCATION="$run/data/" FEX_APP_CONFIG_LOCATION="$run/config/"
export FEX_SERVERSOCKETPATH="$(basename "$run").sock"
export FEX_SILENTLOG=0 FEX_OUTPUTLOG=stderr
export FEX_DUMPGPRS=1

mkdir -p "${FEX_APP_DATA_LOCATION}Server" "$FEX_APP_CONFIG_LOCATION"

# Start virgl_test_server with Venus enabled on host with --no-fork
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

# Export directly to environment for FEX to inherit into guest
export VK_LOADER_DEBUG=all
export VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json
export VK_LOADER_LAYERS_DISABLE="~all~"
export VN_DEBUG=vtest,init,result,no_abort
export VTEST_SOCKET_NAME="$run/vtest.sock"
export MESA_DISK_CACHE_DISABLE=true
export MESA_GLSL_CACHE_DISABLE=true

# Write FEX Config.json
cat > "$FEX_APP_CONFIG_LOCATION/Config.json" << JSON
{
  "Env": [
    "LD_LIBRARY_PATH=/lib/x86_64-linux-gnu:/usr/lib/x86_64-linux-gnu",
    "VK_LOADER_DEBUG=all",
    "VK_LOADER_LAYERS_DISABLE=~all~",
    "VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/virtio_icd.json",
    "VN_DEBUG=vtest,init,result,no_abort",
    "VTEST_SOCKET_NAME=$run/vtest.sock",
    "MESA_DISK_CACHE_DISABLE=true",
    "MESA_GLSL_CACHE_DISABLE=true"
  ]
}
JSON

chmod +x "$base/linux_vk_test"
"$binary" "$base/linux_vk_test" >"$run/output.log" 2>&1
status=$?

kill $virgl_pid 2>/dev/null || true
echo "STATUS=$status"
cat "$run/output.log"
echo "=== VIRGL LOG ==="
cat "$run/virgl.log" 2>/dev/null || true
echo "=== VIRGL DIAG ==="
cat "$run/virgl_diag.log" 2>/dev/null || true
exit $status
OHOS
