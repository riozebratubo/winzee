"""Pack Winzee's files into winzee_setup.exe, making a one-file installer.

    py -3 package\\pack_setup.py --dir out\\winzee-1.0.0 --out out\\winzee-1.0.0-setup.exe
    py -3 package\\pack_setup.py --dir out\\winzee-1.0.0 --out ... --method xpress   (faster, larger)
    py -3 package\\pack_setup.py --list out\\winzee-1.0.0-setup.exe

Takes <dir>\\winzee_setup.exe and the files it installs from <dir> (the ones
setup\\src\\installer.cpp's kPayload names), and writes <out>: the setup exe
with the files appended after its end. Windows loads an exe by its headers and
ignores what follows the last section, so the exe runs as it did;
installer.cpp reads the pack from its own file (setup\\src\\pack.cpp) and
installs from it, or from the files beside it when it carries none.

Compression is Windows' own (cabinet.dll's Compression API, through ctypes):
LZMS by default, XPRESS_HUFF with --method xpress (debug builds: much faster to
pack), none with --method store. A file that does not get smaller is stored.
Every packed file is decompressed again here and compared before it is written.

The layout, little-endian, after the exe's own bytes (pack_start):
    the files' data, one after the other
    the index, from index_offset: per file
        u16 name length (UTF-16 units), the name (UTF-16LE),
        u32 method (0 stored, 4 XPRESS_HUFF, 5 LZMS -- COMPRESS_ALGORITHM_*),
        u64 data offset (from the file's start), u64 packed size, u64 size,
        u32 CRC-32 of the unpacked bytes (zlib's)
    the trailer, the last 32 bytes:
        8 bytes magic "WZPACK1\\0", u32 format (1), u32 file count,
        u64 pack_start, u64 index_offset

An exe signed with Authenticode is no longer validly signed once data is
appended: sign the packed one, or the pack would have to live in the
certificate table (not done here).
"""

import argparse
import ctypes
import os
import struct
import sys
import zlib
from ctypes import wintypes

MAGIC = b"WZPACK1\0"
FORMAT = 1
TRAILER = struct.Struct("<8sIIQQ")          # 32 bytes
ENTRY_FIXED = struct.Struct("<IQQQI")       # after the name

SETUP_EXE = "winzee_setup.exe"
# (name, required) -- as setup\src\installer.cpp's kPayload.
PAYLOAD = [
    ("winzee_loader.dll", True),
    ("winzee.dll", True),
    ("winzee_xaml.dll", True),
    ("winzee_shell.exe", True),
    ("winzee_install.exe", False),
]

METHOD_STORE = 0
METHOD_XPRESS_HUFF = 4
METHOD_LZMS = 5
METHODS = {"lzms": METHOD_LZMS, "xpress": METHOD_XPRESS_HUFF, "store": METHOD_STORE}
METHOD_NAMES = {METHOD_STORE: "stored", METHOD_XPRESS_HUFF: "xpress", METHOD_LZMS: "lzms"}

ERROR_INSUFFICIENT_BUFFER = 122


# ---- Windows' Compression API

def _cabinet():
    cab = ctypes.WinDLL("cabinet", use_last_error=True)
    handle_p = ctypes.POINTER(ctypes.c_void_p)
    size_p = ctypes.POINTER(ctypes.c_size_t)
    for name in ("CreateCompressor", "CreateDecompressor"):
        f = getattr(cab, name)
        f.argtypes = [wintypes.DWORD, ctypes.c_void_p, handle_p]
        f.restype = wintypes.BOOL
    for name in ("Compress", "Decompress"):
        f = getattr(cab, name)
        f.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t, size_p]
        f.restype = wintypes.BOOL
    for name in ("CloseCompressor", "CloseDecompressor"):
        f = getattr(cab, name)
        f.argtypes = [ctypes.c_void_p]
        f.restype = wintypes.BOOL
    return cab


def compress(cab, method, data):
    h = ctypes.c_void_p()
    if not cab.CreateCompressor(method, None, ctypes.byref(h)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        src = ctypes.create_string_buffer(data, len(data))
        need = ctypes.c_size_t(0)
        if not cab.Compress(h, src, len(data), None, 0, ctypes.byref(need)):
            err = ctypes.get_last_error()
            if err != ERROR_INSUFFICIENT_BUFFER:
                raise ctypes.WinError(err)
        out = ctypes.create_string_buffer(need.value)
        got = ctypes.c_size_t(0)
        if not cab.Compress(h, src, len(data), out, need.value, ctypes.byref(got)):
            raise ctypes.WinError(ctypes.get_last_error())
        return out.raw[: got.value]
    finally:
        cab.CloseCompressor(h)


def decompress(cab, method, data, size):
    h = ctypes.c_void_p()
    if not cab.CreateDecompressor(method, None, ctypes.byref(h)):
        raise ctypes.WinError(ctypes.get_last_error())
    try:
        src = ctypes.create_string_buffer(data, len(data))
        out = ctypes.create_string_buffer(max(size, 1))
        got = ctypes.c_size_t(0)
        if not cab.Decompress(h, src, len(data), out, size, ctypes.byref(got)):
            raise ctypes.WinError(ctypes.get_last_error())
        return out.raw[: got.value]
    finally:
        cab.CloseDecompressor(h)


# ---- the pack

def read_pack(path):
    """(exe bytes without any pack, [entries]) -- entries [] when it has none."""
    with open(path, "rb") as f:
        data = f.read()
    if len(data) < TRAILER.size:
        return data, []
    magic, fmt, count, start, index = TRAILER.unpack_from(data, len(data) - TRAILER.size)
    if magic != MAGIC:
        return data, []
    if fmt != FORMAT or not (start <= index <= len(data) - TRAILER.size):
        raise SystemExit(f"{path}: a Winzee pack of an unknown format ({fmt}) or damaged")
    entries = []
    at = index
    for _ in range(count):
        (chars,) = struct.unpack_from("<H", data, at)
        at += 2
        name = data[at: at + chars * 2].decode("utf-16-le")
        at += chars * 2
        method, offset, packed, size, crc = ENTRY_FIXED.unpack_from(data, at)
        at += ENTRY_FIXED.size
        entries.append({"name": name, "method": method, "offset": offset, "packed": packed, "size": size, "crc": crc})
    return data[:start], entries


def kb(n):
    return f"{(n + 1023) // 1024:,} KB"


def pack(src_dir, out_path, method):
    setup = os.path.join(src_dir, SETUP_EXE)
    if not os.path.isfile(setup):
        raise SystemExit(f"ERROR: no {SETUP_EXE} in {src_dir}")
    exe, old = read_pack(setup)
    if old:
        print(f"  ({SETUP_EXE} already carried {len(old)} packed files: left out)")

    cab = _cabinet() if method != METHOD_STORE else None
    blob = bytearray(exe)
    pack_start = len(exe)
    index = bytearray()
    count = 0
    for name, required in PAYLOAD:
        path = os.path.join(src_dir, name)
        if not os.path.isfile(path):
            if required:
                raise SystemExit(f"ERROR: {name} is not in {src_dir}")
            print(f"  {name}: not there, left out")
            continue
        with open(path, "rb") as f:
            data = f.read()
        crc = zlib.crc32(data) & 0xFFFFFFFF
        used, packed = METHOD_STORE, data
        if cab is not None and data:
            squeezed = compress(cab, method, data)
            if len(squeezed) < len(data):
                if decompress(cab, method, squeezed, len(data)) != data:
                    raise SystemExit(f"ERROR: {name} did not decompress to itself")
                used, packed = method, squeezed
        offset = len(blob)
        blob += packed
        utf16 = name.encode("utf-16-le")
        index += struct.pack("<H", len(utf16) // 2) + utf16
        index += ENTRY_FIXED.pack(used, offset, len(packed), len(data), crc)
        count += 1
        print(f"  {name:<20} {kb(len(data)):>12} -> {kb(len(packed)):>12}  {METHOD_NAMES[used]}")

    index_offset = len(blob)
    blob += index
    blob += TRAILER.pack(MAGIC, FORMAT, count, pack_start, index_offset)

    tmp = out_path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(blob)
    os.replace(tmp, out_path)
    print(f"  {os.path.basename(out_path)}: {kb(len(blob))} ({SETUP_EXE} alone {kb(pack_start)})")


def list_pack(path):
    exe, entries = read_pack(path)
    if not entries:
        print(f"{path}: no packed files")
        return 1
    print(f"{path}: setup {kb(len(exe))}, {len(entries)} packed files")
    with open(path, "rb") as f:
        whole = f.read()
    cab = None
    bad = 0
    for e in entries:
        data = whole[e["offset"]: e["offset"] + e["packed"]]
        if e["method"] != METHOD_STORE:
            cab = cab or _cabinet()
            data = decompress(cab, e["method"], data, e["size"])
        ok = len(data) == e["size"] and (zlib.crc32(data) & 0xFFFFFFFF) == e["crc"]
        bad += not ok
        print(f"  {e['name']:<20} {kb(e['size']):>12}  packed {kb(e['packed']):>12}  "
              f"{METHOD_NAMES.get(e['method'], e['method'])}  {'ok' if ok else 'DAMAGED'}")
    return 1 if bad else 0


def main():
    ap = argparse.ArgumentParser(description="Pack Winzee's files into winzee_setup.exe.")
    ap.add_argument("--dir", help="the folder holding winzee_setup.exe and the files it installs")
    ap.add_argument("--out", help="the one-file installer to write")
    ap.add_argument("--method", choices=sorted(METHODS), default="lzms")
    ap.add_argument("--list", metavar="EXE", help="list (and check) what an installer carries")
    a = ap.parse_args()
    if a.list:
        return list_pack(a.list)
    if not a.dir or not a.out:
        ap.error("--dir and --out are needed (or --list)")
    if sys.platform != "win32" and a.method != "store":
        ap.error("compression uses Windows' cabinet.dll: on another system use --method store")
    pack(a.dir, a.out, METHODS[a.method])
    return 0


if __name__ == "__main__":
    sys.exit(main())
