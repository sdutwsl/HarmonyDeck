# HarmonyDeck

Native Steam & Windows (x86-64) game launcher prototype for **HarmonyOS PC** (verified on Huawei MateBook Pro HAD-W32, HarmonyOS API 24, Kirin X90, Maleoon 916).

## Architecture

HarmonyDeck runs completely inside an OpenHarmony HAP (`app.hdeck.launcher`) using `NativeChildProcess` (NCP) instead of `proot`/`ptrace`:

```text
HarmonyDeck HAP (ArkTS + Native C/C++)
├─ Embedded Wayland Compositor (hd_compositor.c)
│   ├─ XComponent OHNativeWindow presentation (NEON vqtbl1q blit + buffer mmap cache)
│   ├─ Dynamic viewport scaling & pointer/keyboard XKB_V1 input routing
│   └─ Background surface throttling (2 Hz) when a game window is focused
├─ In-Process OHAudio Server (hd_audio.c)
│   └─ Unix socket PCM playback -> OH_AudioRenderer
├─ NCP Exec Broker (glibc_broker.cpp)
│   └─ Spawns isolated OH_Ability_StartNativeChildProcess workers
├─ Virgl / Venus Server NCP (virgl_child.c)
│   └─ virglrenderer + Venus vtest -> Maleoon 916 Vulkan ICD (VK_OHOS_external_memory native blob)
├─ Native ARM64 Steam NCPs (glibc_child.c + ohos_preload.c + hd_wm.c)
│   └─ Valve ARM64 Linux Steam Big Picture + Xwayland + CEF (ANGLE/Vulkan via Venus)
└─ FEX / Wine / DXVK NCPs (fex_child.cpp)
    └─ OHOS musl FEX + x86-64 Wine 9.0 + DXVK (D3D11 FL11.1) + Mesa Venus + ALSA->OHAudio shim
```

## Current Status

- **Native ARM64 Steam Big Picture**: Login, library browsing, game downloads, and launching via custom compatibility tool (`harmonydeck_proton`, 1-hop NCP dispatch) run inside the HAP.
- **Windows x86-64 Direct3D 11 Games (Unity 6 verified)**: Full pipeline (`Steam -> harmonydeck_proton -> FEX -> Wine 9.0 -> DXVK -> Venus -> Maleoon 916 -> Wayland -> XComponent`) runs end-to-end with D3D11 Feature Level 11.1, NEON-accelerated compositor presentation (~0.4–1.1 ms blit), and `OH_QoS` thread scheduling.
- **Known Limitations / Active Work**:
  - Heavy GPU scenes can saturate Maleoon 916's hardware command queue and allocate large amounts of `OH_NativeBuffer` DMA-BUF memory because DXVK defaults pure `DEVICE_LOCAL` allocations onto `Memory Type[0]` (`HOST_VISIBLE | HOST_COHERENT`).
  - Game WASAPI/ALSA audio streaming still needs follow-up fixes for continuous playback under Unity/Wine.

## Repository Layout

- `app/` — OpenHarmony ArkTS + NDK HAP (`hd_compositor`, `glibc_broker`, `glibc_child`, `fex_child`, `virgl_child`, `hd_audio`, `napi_init`).
- `patches/fex/` — OpenHarmony musl & HAP NCP patches for FEX (including 39-bit VA handling, `ReadVirtLinkAt` cache, and OHOS musl `mcontext_t::__reserved` `GetArmESR` fix).
- `patches/virglrenderer/` — OpenHarmony Venus vtest handshake, native `OH_NativeBuffer` blob export, `D3D_FEATURE_LEVEL_11_1` feature exposure, `shadow_memory_count` fast path, UMA heap cap, and `OH_QoS` patches.
- `tools/` — Cross-build scripts for FEX (`build-fex-hap-libs.sh`), `virglrenderer`/`libepoxy` (`build-virgl-ohos.sh`), HAP signing/deploy (`sign-hap.sh`, `deploy.sh`), and Steam staging/preload/WM/audio shims (`tools/steam-ohos/`).
- `probes/` — Standalone HarmonyOS capability, JIT, seccomp, audio, and NCP verification probes.
- `artifacts/` — Reference test binaries/sources and milestone verification outputs.
- `PLAN.md` — Detailed engineering notes and milestone log.

## Building

Prebuilt arm64-v8a runtime libraries (`libhd_fex.so`, `libhd_fex_server.so`, `libepoxy.so.0`, `libvirglrenderer.so.1`, `libwinehua_vtest_server.so`) are excluded from Git and built into `app/entry/libs/arm64-v8a/`:

1. **Build FEX libraries** (requires OpenHarmony native NDK and a FEX checkout at base commit `727948a`):
   ```bash
   FEX_SRC=/path/to/FEX OHOS_NDK=/path/to/ohos-native tools/build-fex-hap-libs.sh
   ```
2. **Build `libepoxy` and `virglrenderer` (Venus/vtest)** (requires `libepoxy` and `virglrenderer` sources, `meson`, `ninja`, and PyYAML):
   ```bash
   OHOS_NATIVE_HOME=/path/to/ohos-native tools/build-virgl-ohos.sh \
     --epoxy-src /path/to/libepoxy --virgl-src /path/to/virglrenderer
   ```
3. **Build, sign, and deploy the HAP** (signing requires a HarmonyOS profile with `ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY`):
   ```bash
   export HD_SIGN_CERT=/path/to/cert.cer
   export HD_SIGN_PROFILE=/path/to/profile.p7b
   export HD_SIGN_STORE=/path/to/keystore.p12
   export HD_STORE_PWD=***
   tools/deploy.sh
   ```
4. **Stage the ARM64 Steam & FEX runtime payload** onto the device's app sandbox using `tools/steam-ohos/download_arm64_steam.py`, `tools/steam-ohos/build-hap-*.sh`, and `tools/steam-ohos/stage-hap-steam.py`.
