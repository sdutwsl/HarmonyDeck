#!/usr/bin/env python3
"""
Patches glibc dynamic linker (ld-linux-aarch64.so.1) to add anonymous pread+mprotect
fallback when mmap fails with EACCES (-13) on OpenHarmony's kernel due to XPM
code integrity checks on non-conforming executable mappings.
"""

import os
import struct
import subprocess
import sys

def patch_ld_so(in_path, out_path):
    with open(in_path, "rb") as f:
        data = bytearray(f.read())

    # We place the hook at offset 0x22d00 (inside .eh_frame, which is in Segment 00 R E)
    # This avoids altering Segment 00 boundaries so binary-sign-tool keeps it intact!
    hook_offset = 0x22d00

    # Load the assembled hook binary (180 bytes)
    hook_bin_path = "/tmp/ld_hook.bin"
    with open(hook_bin_path, "rb") as f:
        hook_code = bytearray(f.read())

    # Patch branch to error handler at offset 0xb0:
    # Target is 0x1b55c
    # From address is 0x22d00 + 0xb0 = 0x22db0
    # Delta = 0x1b55c - 0x22db0 = -0x7854 (-7701 words)
    b_error_insn = 0x14000000 | ((-7701) & 0x03ffffff)
    struct.pack_into("<I", hook_code, 0xb0, b_error_insn)
    print(f"[+] Patched error branch at hook offset 0xb0 -> 0x{b_error_insn:08x}")

    # Inject hook code at offset 0x22d00
    data[hook_offset : hook_offset + len(hook_code)] = hook_code
    print(f"[+] Injected {len(hook_code)} bytes of hook at 0x{hook_offset:x}")

    # Patch __mmap entrypoint at 0x1b520 to branch to 0x22d00
    # Delta = 0x22d00 - 0x1b520 = 0x77e0 (+7672 words)
    b_hook_insn = 0x14000000 | (7672 & 0x03ffffff)
    struct.pack_into("<I", data, 0x1b520, b_hook_insn)
    print(f"[+] Patched __mmap entrypoint at 0x1b520 -> 0x{b_hook_insn:08x} (b 0x{hook_offset:x})")

    with open(out_path, "wb") as f:
        f.write(data)
    os.chmod(out_path, 0o755)
    print(f"[+] Saved patched ld.so to {out_path}")

def sign_binary(in_path, out_path):
    sign_tool = os.path.expanduser("~/apps/HW/command-line-tools/sdk/default/openharmony/toolchains/lib/binary-sign-tool")
    cmd = [sign_tool, "sign", "-inFile", in_path, "-outFile", out_path, "-selfSign", "1"]
    print(f"[*] Signing with: {' '.join(cmd)}")
    subprocess.check_call(cmd)
    os.chmod(out_path, 0o755)
    print(f"[+] Signed successfully -> {out_path}")

if __name__ == "__main__":
    src = "artifacts/steam-ohos/sysroot/usr/lib/aarch64-linux-gnu/ld-linux-aarch64.so.1"
    patched = "/tmp/ld-linux-aarch64.patched.so.1"
    signed = "/tmp/ld-linux-aarch64.patched.signed.so.1"
    patch_ld_so(src, patched)
    sign_binary(patched, signed)
