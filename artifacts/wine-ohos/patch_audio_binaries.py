#!/usr/bin/env python3
"""
patch_audio_binaries.py - Reproducible binary patches for Wine audio components
under FEX on ARM64 OpenHarmony.

Patches:
1. mmdevapi.dll:
   - 0x3920: timer_loop_func -> return 0 (31 c0 c3)
   - 0x449b: client_Start -> skip timer thread creation (90 90)
   - 0x5c40: main_loop_start -> return 0 immediately without spawning thread (31 c0 c3)
2. winealsa.so:
   - PLT entries for pthread_mutex_{init,lock,destroy,unlock} -> return 0 (31 c0 c3 90...)
     to avoid glibc pthread TLS (%fs dereference) crashes under FEX PE thread context.
"""

import sys
import os

def patch_mmdevapi(src_path, dst_path):
    with open(src_path, "rb") as f:
        data = bytearray(f.read())
    # 0x3920: timer_loop_func
    data[0x3920:0x3923] = b"\x31\xc0\xc3"
    # 0x449b: client_Start thread spawn jump
    data[0x449b:0x449d] = b"\x90\x90"
    # 0x5c40: main_loop_start
    data[0x5c40:0x5c43] = b"\x31\xc0\xc3"
    with open(dst_path, "wb") as f:
        f.write(data)
    print(f"Patched {src_path} -> {dst_path}")

def patch_winealsa(src_path, dst_path):
    with open(src_path, "rb") as f:
        data = bytearray(f.read())
    ret0_16 = b"\x31\xc0\xc3" + b"\x90" * 13
    # 0x4ad0: pthread_mutex_init PLT
    data[0x4ad0:0x4ae0] = ret0_16
    # 0x4f30: pthread_mutex_lock PLT
    data[0x4f30:0x4f40] = ret0_16
    # 0x4fa0: pthread_mutex_destroy PLT
    data[0x4fa0:0x4fb0] = ret0_16
    # 0x4fe0: pthread_mutex_unlock PLT
    data[0x4fe0:0x4ff0] = ret0_16
    with open(dst_path, "wb") as f:
        f.write(data)
    print(f"Patched {src_path} -> {dst_path}")

if __name__ == "__main__":
    base = os.path.dirname(os.path.abspath(__file__))
    mm_src = os.path.join(base, "mmdevapi.dll")
    mm_dst = os.path.join(base, "mmdevapi.dll.patched")
    if os.path.exists(mm_src):
        patch_mmdevapi(mm_src, mm_dst)
    
    alsa_src = os.path.join(base, "winealsa.so")
    alsa_dst = os.path.join(base, "winealsa.so.patched")
    if os.path.exists(alsa_src):
        patch_winealsa(alsa_src, alsa_dst)
