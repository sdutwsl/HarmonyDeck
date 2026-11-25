#!/usr/bin/env python3
"""
Patches ARM64 glibc libc.so.6 so __clone3 (syscall 435 / 0x1b3) returns -ENOSYS
instead of issuing svc #0, which OpenHarmony's seccomp traps with SIGSYS while
glibc pthread_create holds all signals masked. Returning -ENOSYS lets glibc
transparently fall back to legacy clone (syscall 220).
"""

import os
import sys

ORIG_INSNS = bytes.fromhex("683680d2010000d4")  # mov x8, #0x1b3; svc #0
PATCH_INSNS = bytes.fromhex("a00480921f2003d5") # mov x0, #-38;   nop


def patch_libc_so(in_path: str, out_path: str) -> None:
    with open(in_path, "rb") as f:
        data = bytearray(f.read())

    matches = []
    start = 0
    while True:
        idx = data.find(ORIG_INSNS, start)
        if idx < 0:
            break
        matches.append(idx)
        start = idx + 4

    if not matches:
        raise RuntimeError(f"Could not find clone3 syscall sequence in {in_path}")
    if len(matches) != 1:
        raise RuntimeError(f"Expected 1 clone3 site in {in_path}, found {len(matches)}: {matches}")

    off = matches[0]
    data[off : off + len(PATCH_INSNS)] = PATCH_INSNS
    with open(out_path, "wb") as f:
        f.write(data)
    os.chmod(out_path, 0o755)
    print(f"[+] Patched clone3 at offset 0x{off:x} in {out_path}")


if __name__ == "__main__":
    src = sys.argv[1] if len(sys.argv) > 1 else "artifacts/steam-ohos/sysroot/usr/lib/aarch64-linux-gnu/libc.so.6"
    dst = sys.argv[2] if len(sys.argv) > 2 else "/tmp/libc.so.6.patched"
    patch_libc_so(src, dst)
