# FEX-Emu on HarmonyOS (2026-11-23)

M1 passed on the MateBook HAD-W32 in HiShell. A clean build of `FEX` started
`FEXServer` automatically and translated the static x86-64 guest `fexhello` on
three runs with fresh runtime directories. Each run printed the same line and
returned exit status 42.

```text
FEX-OK: x86_64 translated on HarmonyOS
```

## Build

From the HarmonyDeck root, check out FEX-Emu and build the two targets with the
OHOS native SDK. The verified build used Clang 19.1.7.

```sh
git clone https://github.com/FEX-Emu/FEX.git third_party/FEX
git -C third_party/FEX checkout --detach 727948a503f1d90fcfb08c4194a18fdeb3f6a6d0
git -C third_party/FEX submodule update --init \
  External/Vulkan-Headers External/drm-headers External/fmt External/range-v3 \
  External/rpmalloc External/unordered_dense External/vixl External/xxhash \
  Source/Common/cpp-optparse
distrobox enter ubuntu-harmony -- "$PWD/tools/build-fex-ohos.sh"
```

The executables are in `third_party/FEX/build-ohos/Bin/`. Both link libc++
statically and depend on the device's `libc.so`. Set `FEX_SRC` or `OHOS_NDK`
inside the container when using a different checkout or SDK path.

## Run on the device

Self-sign `FEX` and `FEXServer` with the SDK's `binary-sign-tool sign -selfSign 1`
and place the signed executables and `fexhello` together in a writable HiShell
app-private directory on f2fs. From that directory, run the smoke test.

```sh
run_dir=$(mktemp -d "$PWD/run-XXXXXX")
export XDG_RUNTIME_DIR="$run_dir"
export FEX_APP_DATA_LOCATION="$run_dir/data/"
export FEX_APP_CONFIG_LOCATION="$run_dir/config/"
export FEX_SERVERSOCKETPATH="$(basename "$run_dir").sock"
mkdir -p "${FEX_APP_DATA_LOCATION}Server" "$FEX_APP_CONFIG_LOCATION"
status=0
./FEX ./fexhello || status=$?
printf 'GUEST_EXIT=%s\n' "$status"
test "$status" -eq 42
```

The runtime changes are in `../../patches/fex/fex-ohos.patch` and `../../patches/fex/fex-ohos-runtime.patch`. They cover:
- Virtual address probing and clamp handling on the 39-bit device.
- Exact-address reservations when `MAP_FIXED_NOREPLACE` returns `ENOSYS`.
- Musl write-lock diagnostic handling.
- Mapping guest executable pages as data for translation.
- RootFS path traversal (`openat` component-by-component) for symlinks and dynamic library lookups.

Dynamic x86-64 glibc guests (`elfhello`, returning 42) and Wine 64-bit console execution (`pehello.exe`, returning 42) have been verified on device (see `../wine-ohos/README.md`).
GUI presentation (Wayland compositor) and JIT inside the HarmonyDeck HAP remain to be completed.
