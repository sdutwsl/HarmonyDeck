#!/usr/bin/env python3
"""Stage an account-free ARM64 Steam startup probe for app.hdeck.launcher.

Use download_arm64_steam.py to populate VALVE. RUNTIME contains the device's
sysroot and sysroot_noble. Build PRELOAD with build-hap-steam-preload.sh.
Run this under ubuntu-harmony with a fresh OUT named hd-steam, then send it under FILES_DIR with
hdc file send -b app.hdeck.launcher. Launch with --pb hdRunSteam true.
"""

import argparse
import re
import shutil
import subprocess
from collections import deque
from pathlib import Path, PurePosixPath
from xml.sax.saxutils import escape

FILES_DIR = "/data/storage/el2/base/haps/entry/files"
NOBLE_LIB = "sysroot_noble/usr/lib/aarch64-linux-gnu"


def write_launch(out, name, loader, libpath, preload, cwd, logs, program, argv, env):
    fields = ["HD_GLIBC_EXEC_V1", loader, libpath, preload, cwd, logs,
              program, len(argv), *argv, *(f"{k}={v}" for k, v in env.items())]
    (out / name).write_bytes(b"".join(str(s).encode() + b"\0" for s in fields))


def write_spec(out, base, display, xwayland=False, big_picture=False, broker_probe=False,
               audio_probe=False, wm=False, software_cef=False):
    client = base / "client"
    noble = base / "sysroot_noble"
    home = base / "home"
    tmp = base / "tmp"
    logs = base / "logs"
    lib = base / "sysroot/lib"
    rt = client / "steamrtarm64"
    program = rt / "steam"
    loader = lib / "ld-linux-aarch64.so.1"
    preload = lib / "libohos_steam_preload.so"
    libpath = ":".join(str(base / path) for path in (
        "sysroot/lib", "client/steamrtarm64", "client/steamrtarm64/libs", NOBLE_LIB,
        NOBLE_LIB + "/pulseaudio",
    ))
    use_gpu = big_picture and not software_cef
    webhelper_flags = "--no-sandbox --no-zygote --in-process-gpu -AudioServiceOutOfProcess"
    if use_gpu:
        cef_flags = ["-cef-force-gpu", "-cef-use-gl=angle", "-cef-use-angle=vulkan"]
    else:
        cef_flags = ["-cef-disable-gpu", "-cef-disable-gpu-compositing"]
    argv = [str(program), "-clientbeta", "steamdeck_publicbeta", "-noverifyfiles",
            "-skipinitialbootstrap", "-no-cef-sandbox", "-cef-ozone-platform=x11",
            *cef_flags, "-gamepadui", "-v"]
    env = {
        "HOME": home,
        "TMPDIR": tmp,
        "PATH": f"{rt}:{base}/bin:{noble}/usr/bin",
        "XDG_RUNTIME_DIR": base.parent if xwayland else base / "wayland_run",
        "WAYLAND_DISPLAY": "wayland-0",
        "DISPLAY": display,
        "LANG": "en_US.UTF-8",
        "LC_ALL": "en_US.UTF-8",
        "LOCPATH": base / "locale",
        "TZ": "CST-8",
        "GLIBC_TUNABLES": "glibc.pthread.rseq=0",
        "DD_SYSV_DIR": tmp / "wnsysv",
        "OHOS_STEAM_TMP": tmp,
        "OHOS_STEAM_SYSROOT": noble,
        "OHOS_GLIBC_LD": loader,
        "OHOS_PRELOAD_SO": preload,
        "OHOS_LIBRARY_PATH": libpath,
        "OHOS_MAIN_EXE": program,
        "OHOS_STEAM_DATA_DIR": client,
        "OHOS_WEBHELPER_FLAGS": webhelper_flags,
        "DD_WEBHELPER_ARGS": webhelper_flags,
        "OHOS_SPAWN_LOG": logs / "spawn.log",
        "OHOS_TRACE": "1",
        "LIBGL_ALWAYS_SOFTWARE": "1",
        "GALLIUM_DRIVER": "llvmpipe",
        "LIBGL_DRIVERS_PATH": base / NOBLE_LIB / "dri",
        "FONTCONFIG_PATH": noble / "etc/fonts",
        "XKB_CONFIG_ROOT": noble / "usr/share/X11/xkb",
        "HD_VTEST_SOCKET": tmp / "vtest.sock",
        "HD_AUDIO_SOCKET": tmp / "ohaudio.sock",
        "OHAUDIO_SOCKET": tmp / "ohaudio.sock",
        "STEAM_STEAMRT_RECURSION_GUARD": "1",
    }
    if xwayland:
        env.update(OHOS_EXEC_BROKER=base.parent / "exec-broker.sock", OHOS_X11_ISOLATE="1")
        env["FONTCONFIG_FILE"] = noble / "etc/fonts/hap-fonts.conf"
        env["XLOCALEDIR"] = noble / "usr/share/X11/locale"
    if use_gpu:
        # composer-mode=1 (System) disables Steam's OpenGL composer which otherwise
        # re-draws every CEF frame on llvmpipe (~400% CPU).
        env["OHOS_WEBHELPER_FLAGS"] += " --use-gl=angle --use-angle=vulkan --ignore-gpu-blocklist --composer-mode=1"
        env["DD_WEBHELPER_ARGS"] = env["OHOS_WEBHELPER_FLAGS"]
        env["VK_DRIVER_FILES"] = noble / "usr/share/vulkan/icd.d/virtio_icd.json"
        env["VK_ICD_FILENAMES"] = env["VK_DRIVER_FILES"]
        env["VK_LOADER_LAYERS_DISABLE"] = "~all~"
        env["VN_DEBUG"] = "vtest,no_abort"
        env["VN_PERF"] = (
            "no_fence_feedback,no_semaphore_feedback,no_query_feedback,"
            "no_event_feedback,no_async_queue_submit,no_cmd_batching,no_tiled_wsi_image"
        )
        env["VTEST_SOCKET_NAME"] = tmp / "vtest.sock"
    elif big_picture:
        env["OHOS_WEBHELPER_FLAGS"] += " --disable-gpu --disable-gpu-compositing"
        env["DD_WEBHELPER_ARGS"] = env["OHOS_WEBHELPER_FLAGS"]
        env["VK_DRIVER_FILES"] = rt / "vk_swiftshader_icd.json"
        env["VK_ICD_FILENAMES"] = env["VK_DRIVER_FILES"]
    write_launch(out, "steam.spec", loader, libpath, preload, client, logs, program, argv, env)
    if xwayland:
        program = noble / "usr/bin/Xwayland"
        # Omit fixed -geometry so Xwayland 23.2 rootful mode follows xdg_toplevel.configure
        # from hd_compositor dynamically (window resize & fullscreen).
        x_argv = [program, display, "-ac", "-noreset", "-shm", "-nolisten", "tcp",
                  "-xkbdir", noble / "usr/share/X11/xkb"]
        write_launch(out, "xwayland.spec", loader, libpath, preload, base, logs, program, x_argv,
                     dict(env, OHOS_MAIN_EXE=program))
    if broker_probe:
        program = base / "hd-ncp-broker-probe"
        p_env = dict(env, OHOS_EXEC_BROKER=base.parent / "exec-broker.sock", OHOS_MAIN_EXE=program)
        write_launch(out, "broker-probe.spec", loader, libpath, preload, client, logs, program, [program], p_env)
    if audio_probe:
        program = base / "hd-ncp-audio-probe"
        p_env = dict(env, OHOS_MAIN_EXE=program, HD_AUDIO_DEBUG="1")
        write_launch(out, "audio-probe.spec", loader, libpath, preload, base, logs, program, [program], p_env)
    if wm:
        program = base / "hd-wm"
        wm_env = dict(env, OHOS_MAIN_EXE=program,
                      HD_WM_LOG=logs / "wm.log",
                      HD_WM_READY_FILE=tmp / "wm.ready")
        write_launch(out, "wm.spec", loader, libpath, preload, base, logs, program, [program], wm_env)


CLIENT_IGNORE_TOP = {
    "package_downloads",
    "steamrtarm32",
    "config",
    "userdata",
    "logs",
    "appcache",
    "depotcache",
    "steamapps",
    "htmlcache",
}


def is_elf_file(path: Path) -> bool:
    if path.is_symlink() or not path.is_file():
        return False
    try:
        with path.open("rb") as handle:
            return handle.read(4) == b"\x7fELF"
    except OSError:
        return False


def copy_tree_deref(src: Path, dst: Path):
    dst.mkdir(parents=True, exist_ok=True)
    for entry in sorted(src.iterdir()):
        target = dst / entry.name
        if entry.is_symlink() and not entry.exists():
            continue
        if entry.is_dir():
            copy_tree_deref(entry, target)
        elif entry.is_file():
            # Dereference valid symlinks (e.g. steamrtarm64/libs/libnghttp2.so.14,
            # steamrtarm64/video/libav*.so*) into real files for HDC transfer.
            shutil.copy2(entry, target)


def copy_full_client(args):
    client = args.out / "client"
    client.mkdir(parents=True, exist_ok=True)
    for entry in sorted(args.valve.iterdir()):
        name = entry.name
        if name in CLIENT_IGNORE_TOP or name.startswith("ssfn"):
            continue
        if entry.is_symlink() and not entry.exists():
            continue
        target = client / name
        if entry.is_dir():
            copy_tree_deref(entry, target)
        elif entry.is_file():
            shutil.copy2(entry, target)


def copy_startup_libraries(args):
    client_rt = args.out / "client/steamrtarm64"
    libdirs = {
        "sysroot/lib": args.runtime / "sysroot/lib",
        "client/steamrtarm64": client_rt,
        "client/steamrtarm64/libs": client_rt / "libs",
        NOBLE_LIB: args.runtime / NOBLE_LIB,
        NOBLE_LIB + "/pulseaudio": args.runtime / NOBLE_LIB / "pulseaudio",
    }
    needed = re.compile(r"\(NEEDED\).*\[([^]]+)\]")
    dest_preload = "sysroot/lib/libohos_steam_preload.so"
    pending = deque([("sysroot/lib/ld-linux-aarch64.so.1", libdirs["sysroot/lib"] / "ld-linux-aarch64.so.1"),
                     (dest_preload, args.preload)])
    client_dir = args.out / "client"
    for path in sorted(client_dir.rglob("*")):
        if is_elf_file(path):
            rel = path.relative_to(args.out).as_posix()
            pending.append((rel, path))
    if args.xwayland:
        for name in ("Xwayland", "xkbcomp"):
            dest = f"sysroot_noble/usr/bin/{name}"
            pending.append((dest, args.runtime / dest))
    if args.big_picture:
        # Xwayland uses swrast for GLX over wl_shm; CEF uses Mesa Venus Vulkan ICD.
        # Mesa and NSS load these modules dynamically, so they are absent from DT_NEEDED.
        noble_lib = args.runtime / NOBLE_LIB
        modules = ["dri/swrast_dri.so", "libGLX_mesa.so.0", "libGLX_indirect.so.0", "libEGL_mesa.so.0",
                   "libEGL.so.1", "libsoftokn3.so", "libfreebl3.so", "libfreeblpriv3.so",
                   "libnssckbi.so", "libnssdbm3.so"]
        if not args.software_cef:
            modules.append("libvulkan_virtio.so")
        modules += [path.name for path in noble_lib.glob("libgallium-*.so")]
        pending.extend((f"{NOBLE_LIB}/{name}", noble_lib / name) for name in modules)
    seen = set()
    missing = set()
    while pending:
        dest, source = pending.popleft()
        if dest in seen:
            continue
        seen.add(dest)
        if not dest.startswith("client/"):
            target = args.out / dest
            target.parent.mkdir(parents=True, exist_ok=True)
            # HDC directory transfer needs a real file under each required SONAME.
            shutil.copy2(source, target)
        dynamic = subprocess.check_output([args.readelf, "-dW", source], text=True)
        for name in needed.findall(dynamic):
            for dir_name, libdir in libdirs.items():
                candidate = libdir / name
                if candidate.is_file():
                    pending.append((f"{dir_name}/{name}", candidate))
                    break
            else:
                missing.add((source.name, name))
    for source, name in sorted(missing):
        print(f"Unresolved DT_NEEDED in {source}: {name}")


def copy_xwayland_data(args, base):
    noble = args.out / "sysroot_noble"
    for name in ("X11/xkb", "X11/locale", "fonts"):
        directory = Path("usr/share") / name
        shutil.copytree(args.runtime / "sysroot_noble" / directory, noble / directory,
                        ignore_dangling_symlinks=True)
    config = noble / "etc/fonts/hap-fonts.conf"
    config.parent.mkdir(parents=True)
    fonts = escape(str(base / "sysroot_noble/usr/share/fonts"))
    cache = escape(str(base / "tmp/fontconfig"))
    fontconfig_xml = (
        '<?xml version="1.0"?>\n'
        '<!DOCTYPE fontconfig SYSTEM "urn:fontconfig:fonts.dtd">\n'
        '<fontconfig>\n'
        f'  <dir>{fonts}</dir>\n'
        '  <!-- Include native OpenHarmony system fonts (HarmonyOS Sans SC/TC, Noto CJK, Emoji) -->\n'
        '  <dir>/system/fonts</dir>\n'
        f'  <cachedir>{cache}</cachedir>\n'
        '  <alias>\n'
        '    <family>sans-serif</family>\n'
        '    <prefer>\n'
        '      <family>HarmonyOS Sans</family>\n'
        '      <family>HarmonyOS Sans SC</family>\n'
        '      <family>Noto Sans CJK SC</family>\n'
        '      <family>DejaVu Sans</family>\n'
        '    </prefer>\n'
        '  </alias>\n'
        '  <alias>\n'
        '    <family>serif</family>\n'
        '    <prefer>\n'
        '      <family>HarmonyOS Sans SC</family>\n'
        '      <family>Noto Serif CJK SC</family>\n'
        '      <family>DejaVu Serif</family>\n'
        '    </prefer>\n'
        '  </alias>\n'
        '  <alias>\n'
        '    <family>monospace</family>\n'
        '    <prefer>\n'
        '      <family>DejaVu Sans Mono</family>\n'
        '      <family>HarmonyOS Sans SC</family>\n'
        '      <family>Noto Sans CJK SC</family>\n'
        '    </prefer>\n'
        '  </alias>\n'
        '  <match target="pattern">\n'
        '    <edit name="family" mode="append" binding="weak">\n'
        '      <string>HarmonyOS Sans SC</string>\n'
        '      <string>Noto Sans CJK SC</string>\n'
        '    </edit>\n'
        '  </match>\n'
        '</fontconfig>\n'
    )
    config.write_text(fontconfig_xml)
    (noble / "etc/fonts/fonts.conf").write_text(fontconfig_xml)
    if args.big_picture and not args.software_cef:
        icd = noble / "usr/share/vulkan/icd.d/virtio_icd.json"
        icd.parent.mkdir(parents=True, exist_ok=True)
        virtio_so = base / NOBLE_LIB / "libvulkan_virtio.so"
        icd.write_text(
            '{\n'
            '    "file_format_version": "1.0.1",\n'
            '    "ICD": {\n'
            f'        "library_path": "{virtio_so}",\n'
            '        "api_version": "1.4.318"\n'
            '    }\n'
            '}\n'
        )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("valve", type=Path, help="fresh Valve download directory")
    parser.add_argument("runtime", type=Path)
    parser.add_argument("preload", type=Path)
    parser.add_argument("out", type=Path)
    parser.add_argument("--files-dir", default=FILES_DIR)
    parser.add_argument("--display", help="X11 display, defaults to :0 with Xwayland or :88 without it")
    parser.add_argument("--xwayland", action="store_true", help="include the software Xwayland runtime")
    parser.add_argument("--big-picture", action="store_true", help="include the Steam CEF runtime and web assets")
    parser.add_argument("--software-cef", action="store_true", help="disable ANGLE Vulkan GPU compositing in CEF")
    parser.add_argument("--asound", type=Path, help="OHAudio ALSA shim libasound.so.2 (overrides sysroot ALSA)")
    parser.add_argument("--wm", type=Path, help="include compiled hd-wm minimal EWMH X11 window manager")
    parser.add_argument("--audio-probe", type=Path, help="include compiled hd-ncp-audio-probe binary")
    parser.add_argument("--broker-probe", type=Path, help="include a compiled hd-ncp-broker-probe")
    parser.add_argument("--readelf", default="readelf")
    args = parser.parse_args()
    if args.out.name != "hd-steam":
        parser.error("the staging directory must be named hd-steam")
    args.xwayland |= args.big_picture
    base = PurePosixPath(args.files_dir) / args.out.name
    args.out.mkdir()
    for name in ("home/.steam", "tmp/.X11-unix", "tmp/dumps", "tmp/wnsysv/net", "wayland_run", "logs"):
        directory = args.out / name
        directory.mkdir(parents=True)
        (directory / ".keep").touch()
    locale = args.out / "locale/en_US.utf8"
    locale.parent.mkdir()
    subprocess.run(["localedef", "--little-endian", "-i", "en_US", "-f", "UTF-8", locale], check=True)
    copy_full_client(args)
    proton_src = Path(__file__).resolve().parent / "harmonydeck-proton"
    if proton_src.is_dir():
        proton_dst = args.out / "client/compatibilitytools.d/harmonydeck_proton"
        proton_dst.mkdir(parents=True, exist_ok=True)
        for name in ("compatibilitytool.vdf", "toolmanifest.vdf", "proton"):
            src_file = proton_src / name
            if src_file.is_file():
                shutil.copy2(src_file, proton_dst / name)
    copy_startup_libraries(args)
    if args.asound:
        for rel in ("sysroot/lib/libasound.so.2", f"{NOBLE_LIB}/libasound.so.2"):
            dst = args.out / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(args.asound, dst)
    if args.xwayland:
        copy_xwayland_data(args, base)
    if args.broker_probe:
        shutil.copy2(args.broker_probe, args.out / "hd-ncp-broker-probe")
    if args.audio_probe:
        shutil.copy2(args.audio_probe, args.out / "hd-ncp-audio-probe")
    if args.wm:
        shutil.copy2(args.wm, args.out / "hd-wm")
    write_spec(args.out, base, args.display or (":0" if args.xwayland else ":88"),
               args.xwayland, args.big_picture, bool(args.broker_probe),
               bool(args.audio_probe), bool(args.wm), args.software_cef)
    files = [p for p in args.out.rglob("*") if p.is_file()]
    size = sum(p.stat().st_size for p in files)
    client_files = [p for p in (args.out / "client").rglob("*") if p.is_file()]
    client_size = sum(p.stat().st_size for p in client_files)
    print(f"Staged {len(files)} files, {size:,} bytes ({size / 1024**2:.1f} MiB) in {args.out}")
    print(f"  client/: {len(client_files)} files, {client_size:,} bytes ({client_size / 1024**2:.1f} MiB)")


if __name__ == "__main__":
    main()
