#!/usr/bin/env bash
# Rebuild the OpenHarmony arm64-v8a Venus/virglrenderer native libraries for HarmonyDeck:
#   - libepoxy.so.0
#   - libvirglrenderer.so.1 (with patches/virglrenderer/*.patch, incl. HD_VKR_NATIVE_BLOB)
#   - libwinehua_vtest_server.so (in-HAP NCP vtest server entry point)
#
# Dependencies (run inside ubuntu-harmony distrobox or a Linux host with these tools):
#   - OpenHarmony native NDK (clang + lld + aarch64-linux-ohos sysroot with
#     native_window, native_buffer, and vulkan/vulkan_ohos.h):
#       set OHOS_NATIVE_HOME, or install under ~/apps/HW/ohos-native-linux
#       or ~/apps/HW/command-line-tools/sdk/default/openharmony/native
#   - meson (>= 1.0), ninja, pkg-config, patch, git, readelf
#   - Python 3 with PyYAML (`yaml` module, used by virglrenderer venus codegen;
#     auto-detected from $HOME/.local/share/harmony-venv if present)
#   - Sources:
#       third_party/WineHua/thirdparty/libepoxy
#       third_party/WineHua/thirdparty/virglrenderer
#     and patches:
#       patches/virglrenderer/virglrenderer-vtest-venus-handshake.patch
#       patches/virglrenderer/virglrenderer-vkr-duplicate-swapchain.patch
#       patches/virglrenderer/virglrenderer-ohos-native-blob.patch
#       patches/virglrenderer/virglrenderer-ohos-perf-fl111.patch
#
# Usage:
#   tools/build-virgl-ohos.sh [--out <dir>] [--work <dir>] [--keep-work]
#                             [--ndk <dir>] [--epoxy-src <dir>] [--virgl-src <dir>]

set -euo pipefail

REPO_ROOT=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
OUT_DIR="$REPO_ROOT/app/entry/libs/arm64-v8a"
EPOXY_SRC="$REPO_ROOT/third_party/WineHua/thirdparty/libepoxy"
VIRGL_SRC="$REPO_ROOT/third_party/WineHua/thirdparty/virglrenderer"
PATCH_DIR="$REPO_ROOT/patches/virglrenderer"
WORK_DIR=""
KEEP_WORK=0
NDK_DIR="${OHOS_NATIVE_HOME:-}"

while [ "$#" -gt 0 ]; do
    case "$1" in
        --out)       OUT_DIR="$2"; shift 2 ;;
        --work)      WORK_DIR="$2"; KEEP_WORK=1; shift 2 ;;
        --keep-work) KEEP_WORK=1; shift 1 ;;
        --ndk)       NDK_DIR="$2"; shift 2 ;;
        --epoxy-src) EPOXY_SRC="$2"; shift 2 ;;
        --virgl-src) VIRGL_SRC="$2"; shift 2 ;;
        -h|--help)
            sed -n '2,27p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

# Locate OpenHarmony native NDK
if [ -z "$NDK_DIR" ]; then
    for cand in \
        "$HOME/apps/HW/ohos-native-linux" \
        "${OHOS_TOOLS_HOME:-$HOME/apps/HW/command-line-tools}/sdk/default/openharmony/native"; do
        if [ -x "$cand/llvm/bin/clang" ] && [ -d "$cand/sysroot" ]; then
            NDK_DIR="$cand"
            break
        fi
    done
fi
if [ -z "$NDK_DIR" ] || [ ! -x "$NDK_DIR/llvm/bin/clang" ] || [ ! -d "$NDK_DIR/sysroot" ]; then
    echo "ERROR: OpenHarmony native NDK not found. Set OHOS_NATIVE_HOME or pass --ndk." >&2
    exit 1
fi

# Ensure harmony-venv (meson + PyYAML) is on PATH when available
if [ -d "$HOME/.local/share/harmony-venv/bin" ]; then
    export PATH="$HOME/.local/share/harmony-venv/bin:$PATH"
fi

for tool in meson ninja pkg-config patch python3; do
    if ! command -v "$tool" >/dev/null 2>&1; then
        echo "ERROR: Required build tool not found in PATH: $tool" >&2
        exit 1
    fi
done
if ! python3 -c "import yaml" >/dev/null 2>&1; then
    echo "ERROR: Python module 'yaml' (PyYAML) is required for virglrenderer Venus codegen." >&2
    exit 1
fi

for dir in "$EPOXY_SRC" "$VIRGL_SRC" "$PATCH_DIR"; do
    if [ ! -d "$dir" ]; then
        echo "ERROR: Required directory missing: $dir" >&2
        exit 1
    fi
done

PATCHES=(
    "$PATCH_DIR/virglrenderer-vtest-venus-handshake.patch"
    "$PATCH_DIR/virglrenderer-vkr-duplicate-swapchain.patch"
    "$PATCH_DIR/virglrenderer-ohos-native-blob.patch"
    "$PATCH_DIR/virglrenderer-ohos-perf-fl111.patch"
)
for p in "${PATCHES[@]}"; do
    if [ ! -f "$p" ]; then
        echo "ERROR: Missing patch: $p" >&2
        exit 1
    fi
done

if [ -z "$WORK_DIR" ]; then
    WORK_DIR=$(mktemp -d /tmp/hd-build-virgl-XXXXXX)
else
    mkdir -p "$WORK_DIR"
fi
cleanup() {
    if [ "$KEEP_WORK" -eq 0 ] && [ -n "$WORK_DIR" ]; then
        rm -rf -- "$WORK_DIR"
    fi
}
trap cleanup EXIT

echo "==> NDK:      $NDK_DIR"
echo "==> Meson:    $(command -v meson) ($(meson --version))"
echo "==> Work dir: $WORK_DIR"
echo "==> Out dir:  $OUT_DIR"

CROSS_FILE="$WORK_DIR/cross-aarch64-ohos.ini"
INSTALL_DIR="$WORK_DIR/install"
EPOXY_BUILD="$WORK_DIR/epoxy-build"
VIRGL_STAGE="$WORK_DIR/virglrenderer-src"
VIRGL_BUILD="$WORK_DIR/virgl-build"

cat > "$CROSS_FILE" <<EOF
[binaries]
c = '$NDK_DIR/llvm/bin/clang'
cpp = '$NDK_DIR/llvm/bin/clang++'
ar = '$NDK_DIR/llvm/bin/llvm-ar'
strip = '$NDK_DIR/llvm/bin/llvm-strip'
pkg-config = '$(command -v pkg-config)'

[built-in options]
c_args = ['--target=aarch64-linux-ohos', '--sysroot=$NDK_DIR/sysroot', '-D__MUSL__', '-O2', '-fPIC']
c_link_args = ['--target=aarch64-linux-ohos', '--sysroot=$NDK_DIR/sysroot', '-fuse-ld=lld']
cpp_args = ['--target=aarch64-linux-ohos', '--sysroot=$NDK_DIR/sysroot', '-D__MUSL__', '-O2', '-fPIC']
cpp_link_args = ['--target=aarch64-linux-ohos', '--sysroot=$NDK_DIR/sysroot', '-fuse-ld=lld']

[host_machine]
system = 'linux'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

# 1. Stage a clean copy of virglrenderer without mutating the repo checkout.
rm -rf -- "$VIRGL_STAGE"
mkdir -p "$VIRGL_STAGE"
if git -C "$VIRGL_SRC" rev-parse --verify origin/master >/dev/null 2>&1; then
    echo "==> Exporting virglrenderer base tree from origin/master"
    git -C "$VIRGL_SRC" archive origin/master | tar -x -C "$VIRGL_STAGE"
else
    echo "==> Copying virglrenderer source tree"
    cp -a "$VIRGL_SRC/." "$VIRGL_STAGE/"
    rm -rf -- "$VIRGL_STAGE/.git"
fi

# Apply patches in order, skipping any patch already present in the source tree.
for p in "${PATCHES[@]}"; do
    name=$(basename -- "$p")
    if patch -d "$VIRGL_STAGE" -p1 -R --dry-run -s -f < "$p" >/dev/null 2>&1; then
        echo "==> Patch already applied: $name"
    else
        echo "==> Applying patch: $name"
        patch -d "$VIRGL_STAGE" -p1 -N --batch < "$p"
    fi
done

# 2. Cross-compile libepoxy
echo "==> Configuring libepoxy"
rm -rf -- "$EPOXY_BUILD" "$INSTALL_DIR"
PKG_CONFIG_LIBDIR="$NDK_DIR/sysroot/usr/lib/aarch64-linux-ohos/pkgconfig" \
    meson setup "$EPOXY_BUILD" "$EPOXY_SRC" \
        --cross-file "$CROSS_FILE" \
        --prefix "$INSTALL_DIR" \
        --libdir lib \
        -Degl=yes \
        -Dglx=no \
        -Dx11=false \
        -Dtests=false \
        -Ddocs=false

echo "==> Building and installing libepoxy"
ninja -C "$EPOXY_BUILD" install

# 3. Cross-compile virglrenderer (libvirglrenderer.so.1 + libwinehua_vtest_server.so)
echo "==> Configuring virglrenderer (Venus + vtest + OHOS native blob)"
rm -rf -- "$VIRGL_BUILD"
PKG_CONFIG_LIBDIR="$INSTALL_DIR/lib/pkgconfig" \
    meson setup "$VIRGL_BUILD" "$VIRGL_STAGE" \
        --cross-file "$CROSS_FILE" \
        --prefix "$INSTALL_DIR" \
        --libdir lib \
        -Dplatforms=egl \
        -Dexternal-egl-without-gbm=true \
        -Dvenus=true \
        -Dvtest=true \
        -Dvulkan-dload=true \
        -Drender-server-mode=thread \
        -Drender-server-worker=thread \
        -Dvideo=false \
        -Dtests=false \
        -Dfuzzer=false \
        -Dtracing=none

echo "==> Building and installing virglrenderer + libwinehua_vtest_server.so"
ninja -C "$VIRGL_BUILD" install

# 4. Copy real (dereferenced) arm64 .so files into output directory
mkdir -p "$OUT_DIR"
cp -L "$INSTALL_DIR/lib/libepoxy.so.0" "$OUT_DIR/libepoxy.so.0"
cp -L "$INSTALL_DIR/lib/libvirglrenderer.so.1" "$OUT_DIR/libvirglrenderer.so.1"
cp -L "$INSTALL_DIR/lib/libwinehua_vtest_server.so" "$OUT_DIR/libwinehua_vtest_server.so"
chmod 0755 "$OUT_DIR/libepoxy.so.0" "$OUT_DIR/libvirglrenderer.so.1" "$OUT_DIR/libwinehua_vtest_server.so"

echo "==> Built libraries in $OUT_DIR:"
ls -lh "$OUT_DIR/libepoxy.so.0" "$OUT_DIR/libvirglrenderer.so.1" "$OUT_DIR/libwinehua_vtest_server.so"
if command -v readelf >/dev/null 2>&1; then
    for so in libepoxy.so.0 libvirglrenderer.so.1 libwinehua_vtest_server.so; do
        echo "  [$so]"
        readelf -dW "$OUT_DIR/$so" | grep -E "SONAME|NEEDED" | sed 's/^/    /'
    done
fi
