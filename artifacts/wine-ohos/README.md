# Wine 9.0 on HarmonyOS via FEX-Emu (2026-11-23)

M2 Milestone (Stage 1: Windows Console & Stage 2: Windows GUI via Wayland) passed on Huawei MateBook Pro HAD-W32 (Kirin X90, HarmonyOS API 24, HongMeng Kernel 1.12.0, aarch64) in the HiShell environment.

Under FEX-Emu translation, Wine 64-bit successfully bootstrapped its prefix configuration, loaded `winewayland.drv`, connected to an in-process native Wayland compositor (`hd_compositor`), rendered Win32 GUI frames, and exited cleanly with return code 42.

```text
STATUS=42
PE_GUI: Starting
PE_GUI: Creating Window
PE_GUI: UpdateWindow
PE_GUI: WM_PAINT
PE_GUI: Calling DestroyWindow
PE_GUI: WM_DESTROY
PE_GUI: Exiting with 42
HD_COMPOSITOR_READY: listening on wayland-0 (timeout=20s, max_frames=100)
HD_COMPOSITOR_FRAME: #1 400x300 stride=1600 fmt=0x00000001 non_zero_pixels=115682/120000
HD_COMPOSITOR: Dumped 400x300 PPM to frame-1.ppm
HD_COMPOSITOR_FRAME: #2 400x300 stride=1600 fmt=0x00000001 non_zero_pixels=120000/120000
HD_COMPOSITOR: Dumped 400x300 PPM to frame-1.ppm
```

Rendered Windows GUI output captured via Wayland SHM:
![Windows GUI Frame](frame-1.png)

---

## Key Fixes & Mechanisms

### 1. RootFS Dynamic Linking & glibc Loader
FEX was patched to support component-by-component path traversal (`OpenInRootFS`) to safely navigate symlinks inside the guest RootFS on HarmonyOS. Dynamic ELF (`elfhello`) verified the glibc dynamic linker (`ld-linux-x86-64.so.2`) and `libc.so.6`.

### 2. Ubuntu Wine `TMPDIR` free Bug (`wine-tmpdir-probe.so`)
Ubuntu Wine's `temporary-directory.patch` passes the return value of `secure_getenv("TMPDIR")` directly to `free()`. In glibc, `secure_getenv` returns a pointer into `environ`, causing `free(): invalid pointer` aborts during wineserver startup.
`wine-tmpdir-probe.so` preloads and intercepts `secure_getenv("TMPDIR")` to return a heap-allocated `strdup()` copy for `ntdll.so` and `wineserver`.

### 3. 39-bit Virtual Address Space Limit
The Kirin X90 kernel uses a 39-bit virtual address space (`0x0000000000` to `0x7fffffffff`, 512GB). On Linux x86-64, Wine probes user space limits starting near 47-bit / 48-bit address boundaries. FEX's `SyscallHandler::GuestMmap` was patched to return `-ENOMEM` when requested addresses exceed the host VA limit (`1ULL << GetHostVABits()`), allowing Wine's `get_host_addr_space_limit()` to automatically clamp its address space to 39 bits without crash or infinite loops.

### 4. Wine Wayland Driver Selection (`Graphics=wayland`)
Upstream Wine 9.0 does not auto-select `winewayland.drv` by default (it defaults to `mac,x11`). To engage the Wayland graphics driver, the registry setting `[Software\\Wine\\Drivers]` with `"Graphics"="wayland"` must be configured in `user.reg`.

### 5. Wayland Protocols Required by `winewayland.drv`
Wine's `wayland_process_init()` strictly asserts the presence of several Wayland protocols:
- `wl_compositor`
- `wl_subcompositor`
- `wl_shm`
- `wl_output`
- `wl_seat`
- `xdg_wm_base`
- `wp_viewporter`
- `zwp_pointer_constraints_v1`
- `zwp_relative_pointer_manager_v1`
If `pointer_constraints` or `relative_pointer_manager` are missing, `wayland_process_init()` returns `FALSE` and explorer fails to start. `hd_compositor.c` implements all of these protocols.

### 6. Wine PE `USER32.dll` Dependencies
Debian/Ubuntu x86-64 Wine builds `USER32.dll` with an import dependency on `zlib1.dll`. Both `user32.dll` and `zlib1.dll` must be available in the Windows DLL search path (`C:\windows\system32\` or the executable directory).

---

## Reproduction

1. **Build Native Test Compositor (`hd_compositor`)**:
   ```sh
   clang --target=aarch64-linux-ohos --sysroot=$OHOS_NDK/sysroot -D__MUSL__ -O2 \
       hd_compositor.c \
       xdg-shell-protocol.c viewporter-protocol.c \
       pointer-constraints-unstable-v1-protocol.c relative-pointer-unstable-v1-protocol.c \
       libwayland-server.a libffi.a -fuse-ld=lld -o hd_compositor
   binary-sign-tool sign -inFile hd_compositor -outFile hd_compositor.signed -selfSign 1
   ```

2. **Build Win32 Test GUI Executable (`pe_gui_hello.exe`)**:
   ```sh
   clang --target=x86_64-pc-windows-msvc -O2 -ffreestanding -c pe_gui_hello.c -o pe_gui_hello.obj
   lld-link /machine:x64 /entry:start /subsystem:windows /nodefaultlib /out:pe_gui_hello.exe \
       pe_gui_hello.obj kernel32.lib user32.lib gdi32.lib
   ```

3. **Run Test on MateBook**:
   ```sh
   ./test-m2-gui.sh
   ```
