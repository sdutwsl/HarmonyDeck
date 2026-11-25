#!/usr/bin/env python3
"""Strictly validated P6 PPM -> PNG converter and PNG integrity verifier."""

import os
import struct
import sys
import zlib


def verify_png(path: str) -> tuple[int, int, int]:
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < 33 or data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError(f"{path}: invalid PNG signature or file too small ({len(data)} bytes)")

    pos = 8
    width = height = bit_depth = color_type = None
    idat = bytearray()
    saw_iend = False

    while pos < len(data):
        if pos + 12 > len(data):
            raise ValueError(f"{path}: truncated PNG chunk header at offset {pos}")
        length, ctype = struct.unpack(">I4s", data[pos : pos + 8])
        end = pos + 12 + length
        if end > len(data):
            raise ValueError(f"{path}: truncated chunk {ctype!r} (need {end}, have {len(data)})")
        cdata = data[pos + 8 : pos + 8 + length]
        (crc_read,) = struct.unpack(">I", data[pos + 8 + length : end])
        crc_calc = zlib.crc32(ctype + cdata) & 0xFFFFFFFF
        if crc_read != crc_calc:
            raise ValueError(f"{path}: CRC mismatch in {ctype!r} ({crc_read:#x} != {crc_calc:#x})")

        if ctype == b"IHDR":
            if length != 13:
                raise ValueError(f"{path}: invalid IHDR length {length}")
            width, height, bit_depth, color_type, comp, filt, interlace = struct.unpack(">IIBBBBB", cdata)
            if width == 0 or height == 0 or bit_depth != 8 or comp != 0 or filt != 0 or interlace != 0:
                raise ValueError(
                    f"{path}: unsupported IHDR ({width}x{height} bd={bit_depth} ct={color_type} interlace={interlace})"
                )
        elif ctype == b"IDAT":
            idat.extend(cdata)
        elif ctype == b"IEND":
            saw_iend = True
            pos = end
            break
        pos = end

    if width is None or height is None or not saw_iend:
        raise ValueError(f"{path}: missing IHDR or IEND")

    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color_type)
    if channels is None:
        raise ValueError(f"{path}: unsupported color_type={color_type}")

    raw = zlib.decompress(bytes(idat))
    expected = height * (1 + width * channels)
    if len(raw) != expected:
        raise ValueError(
            f"{path}: IDAT raw payload length mismatch: got {len(raw)}, expected {expected} "
            f"for {width}x{height}x{channels}"
        )
    return width, height, len(data)


def _chunk(tag: bytes, data: bytes) -> bytes:
    return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)


def _read_ppm_tokens(f) -> tuple[bytes, int, int, int]:
    tokens = []
    while len(tokens) < 4:
        b = f.read(1)
        if not b:
            raise ValueError("unexpected EOF in PPM header")
        if b in b" \t\r\n":
            continue
        if b == b"#":
            f.readline()
            continue
        buf = bytearray(b)
        while True:
            c = f.read(1)
            if not c or c in b" \t\r\n":
                break
            buf.extend(c)
        tokens.append(bytes(buf))
    magic, w_s, h_s, maxval_s = tokens
    return magic, int(w_s), int(h_s), int(maxval_s)


def ppm_to_png(ppm_path: str, png_path: str) -> tuple[int, int, int]:
    with open(ppm_path, "rb") as f:
        magic, w, h, maxval = _read_ppm_tokens(f)
        if magic != b"P6" or maxval != 255 or w <= 0 or h <= 0:
            raise ValueError(f"{ppm_path}: unsupported PPM header magic={magic!r} {w}x{h} maxval={maxval}")
        expected_rgb = w * h * 3
        rgb = f.read()
        if len(rgb) != expected_rgb:
            raise ValueError(
                f"{ppm_path}: truncated or oversized PPM pixel data: got {len(rgb)} bytes, expected {expected_rgb}"
            )

    row_stride = w * 3
    raw = b"".join(b"\x00" + rgb[y * row_stride : (y + 1) * row_stride] for y in range(h))
    png = (
        b"\x89PNG\r\n\x1a\n"
        + _chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
        + _chunk(b"IDAT", zlib.compress(raw, 6))
        + _chunk(b"IEND", b"")
    )

    tmp_path = f"{png_path}.tmp.{os.getpid()}"
    try:
        with open(tmp_path, "wb") as out:
            out.write(png)
            out.flush()
            os.fsync(out.fileno())
        verify_png(tmp_path)
        os.replace(tmp_path, png_path)
    except Exception:
        if os.path.exists(tmp_path):
            os.unlink(tmp_path)
        raise

    return verify_png(png_path)


def main() -> int:
    if len(sys.argv) == 3 and sys.argv[1] == "--verify":
        w, h, n = verify_png(sys.argv[2])
        print(f"PNG_OK: {sys.argv[2]} {w}x{h} {n} bytes")
        return 0
    if len(sys.argv) == 3:
        w, h, n = ppm_to_png(sys.argv[1], sys.argv[2])
        print(f"PNG_OK: {sys.argv[2]} {w}x{h} {n} bytes")
        return 0
    print(f"Usage:\n  {sys.argv[0]} <in.ppm> <out.png>\n  {sys.argv[0]} --verify <file.png>", file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main())
