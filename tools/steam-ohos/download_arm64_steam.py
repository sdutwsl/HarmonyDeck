#!/usr/bin/env python3
"""
Downloads Valve's official ARM64 Linux Steam Client components from Steam CDN,
verifies SHA256 checksums, and unpacks them into the destination directory.
Aligned with DroidDeck's droiddeck-steam-install logic.
"""

import hashlib
import os
import re
import shutil
import stat
import subprocess
import sys
import urllib.request
import zipfile

CDNS = [
    "https://client-update.steamstatic.com",
    "https://client-update.akamai.steamstatic.com",
    "https://client-update.fastly.steamstatic.com",
]

DEFAULT_CHANNEL = "steamdeck_publicbeta"

def fetch_manifest(channel=DEFAULT_CHANNEL):
    manifest_name = f"steam_client_{channel}_linuxarm64"
    for cdn in CDNS:
        url = f"{cdn}/{manifest_name}"
        try:
            print(f"[*] Fetching manifest from {url}...")
            req = urllib.request.Request(url, headers={"User-Agent": "Valve/Steam"})
            with urllib.request.urlopen(req, timeout=15) as resp:
                content = resp.read().decode("utf-8", errors="replace")
                return content, manifest_name
        except Exception as e:
            print(f"[-] CDN {cdn} failed: {e}")
    raise RuntimeError(f"Could not fetch manifest for {channel} from any CDN")

def parse_manifest(content):
    blocks = {}
    current_block = None
    version = None
    for line in content.splitlines():
        line = line.strip()
        m_ver = re.match(r"^\"version\"\s+\"([^\"]+)\"$", line)
        if m_ver:
            version = m_ver.group(1)
            continue
        m_block = re.match(r"^\"([^\"]+)\"$", line)
        if m_block:
            current_block = m_block.group(1)
            blocks[current_block] = {}
        elif current_block:
            m_kv = re.match(r"^\"([^\"]+)\"\s+\"([^\"]+)\"$", line)
            if m_kv:
                blocks[current_block][m_kv.group(1)] = m_kv.group(2)
    return version, blocks

def download_file(filename, expected_sha256, expected_size, download_dir):
    os.makedirs(download_dir, exist_ok=True)
    dest_path = os.path.join(download_dir, filename)

    if os.path.exists(dest_path):
        if check_sha256(dest_path, expected_sha256):
            print(f"    [Cache hit] {filename}")
            return dest_path
        else:
            print(f"    [Corrupt cache, re-downloading] {filename}")
            os.remove(dest_path)

    for cdn in CDNS:
        url = f"{cdn}/{filename}"
        try:
            print(f"    [Downloading] {filename} ({expected_size / 1024 / 1024:.2f} MB)...")
            req = urllib.request.Request(url, headers={"User-Agent": "Valve/Steam"})
            with urllib.request.urlopen(req, timeout=60) as resp, open(dest_path, "wb") as f:
                shutil.copyfileobj(resp, f)
            if check_sha256(dest_path, expected_sha256):
                return dest_path
            else:
                print(f"    [-] Checksum mismatch for {filename} from {cdn}")
                if os.path.exists(dest_path):
                    os.remove(dest_path)
        except Exception as e:
            print(f"    [-] Failed downloading {filename} from {cdn}: {e}")
            if os.path.exists(dest_path):
                os.remove(dest_path)

    raise RuntimeError(f"Failed to download {filename} from all CDNs")

def check_sha256(path, expected):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while chunk := f.read(1024 * 1024):
            h.update(chunk)
    return h.hexdigest().lower() == expected.lower()

def extract_and_fix(zip_path, extract_dir):
    print(f"    [Unpacking] {os.path.basename(zip_path)} -> {extract_dir}...")
    with zipfile.ZipFile(zip_path, "r") as zf:
        for member in zf.infolist():
            # Clean path: replace Windows backslashes with forward slashes
            clean_name = member.filename.replace("\\", "/")
            if not clean_name:
                continue
            target_path = os.path.join(extract_dir, clean_name)
            if member.is_dir() or clean_name.endswith("/"):
                os.makedirs(target_path, exist_ok=True)
            else:
                os.makedirs(os.path.dirname(target_path), exist_ok=True)
                mode = member.external_attr >> 16
                if os.path.lexists(target_path):
                    if os.path.isdir(target_path) and not os.path.islink(target_path):
                        shutil.rmtree(target_path)
                    else:
                        os.unlink(target_path)
                if stat.S_ISLNK(mode):
                    link_target = zf.read(member).decode("utf-8")
                    os.symlink(link_target, target_path)
                else:
                    with zf.open(member) as src, open(target_path, "wb") as dst:
                        shutil.copyfileobj(src, dst)
                    if mode:
                        try:
                            os.chmod(target_path, mode)
                        except OSError:
                            pass

def main():
    dest_dir = sys.argv[1] if len(sys.argv) > 1 else "artifacts/steam-ohos/steam_root"
    pkg_dir = os.path.join(dest_dir, "package_downloads")
    channel = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_CHANNEL

    manifest_content, manifest_name = fetch_manifest(channel)
    version, blocks = parse_manifest(manifest_content)
    print(f"[*] Manifest version: {version}")

    # Keep _all and _linuxarm64_linuxarm64 blocks
    targets = [b for b in blocks if b.endswith("_all") or b.endswith("_linuxarm64_linuxarm64")]
    print(f"[*] Selected {len(targets)} components to install")

    os.makedirs(dest_dir, exist_ok=True)
    with open(os.path.join(dest_dir, f"{manifest_name}.manifest"), "w") as f:
        f.write(manifest_content)

    for i, b in enumerate(sorted(targets), 1):
        info = blocks[b]
        fn = info["file"]
        sha2 = info["sha2"]
        sz = int(info.get("size", 0))
        print(f"[{i}/{len(targets)}] Component: {b} -> {fn}")
        zip_path = download_file(fn, sha2, sz, pkg_dir)
        extract_and_fix(zip_path, dest_dir)

    # Set permissions on binaries
    for subdir in ["steamrtarm64", "linuxarm64"]:
        full_sub = os.path.join(dest_dir, subdir)
        if os.path.isdir(full_sub):
            for r, ds, fs in os.walk(full_sub):
                for f in fs:
                    fp = os.path.join(r, f)
                    if os.path.islink(fp):
                        continue
                    try:
                        os.chmod(fp, os.stat(fp).st_mode | 0o111)
                    except OSError:
                        pass

    # Save installed channel and stamp
    pkg_meta_dir = os.path.join(dest_dir, "package")
    os.makedirs(pkg_meta_dir, exist_ok=True)
    with open(os.path.join(pkg_meta_dir, f"{manifest_name}.manifest"), "w") as f:
        f.write(manifest_content)
    with open(os.path.join(pkg_meta_dir, f"{manifest_name}.installed"), "w") as f:
        f.write(manifest_content)
    with open(os.path.join(pkg_meta_dir, "beta"), "w") as f:
        f.write(f"{channel}\n")
    with open(os.path.join(pkg_meta_dir, "droiddeck-installed"), "w") as f:
        f.write(f"{version}\n")

    arm32_link = os.path.join(dest_dir, "steamrtarm32")
    if os.path.lexists(arm32_link):
        os.unlink(arm32_link)
    os.symlink(os.path.join(dest_dir, "steamrtarm64"), arm32_link)

    print(f"[+] Valve ARM64 Steam Client successfully installed to {dest_dir} (Version: {version})")

if __name__ == "__main__":
    main()
