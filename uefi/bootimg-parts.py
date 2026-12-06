#!/usr/bin/env python3
# Galaxy Tab S7+: take parts out of Android boot images (header v0-v2).
#
#   bootimg-parts.py dtb <boot.img> <out.dtb>    the DTB section (header v2)
#   bootimg-parts.py uefi <Mu-*.img> <out.bin>   Mu-Silicium's kernel, unpacked:
#                                                gzip(shim + FD) + appended DTBs
#                                                -> shim + FD
import struct
import sys
import zlib


def header(path):
    d = open(path, "rb").read()
    if d[:8] != b"ANDROID!":
        sys.exit(f"{path}: not an Android boot image")
    ks, _, rs, _, ss, _, _, ps, hv = struct.unpack_from("<9I", d, 8)
    if hv > 2:
        sys.exit(f"{path}: header v{hv}, only v0-v2 are supported")
    return d, ks, rs, ss, ps, hv


def dtb(src, out):
    d, ks, rs, ss, ps, hv = header(src)
    if hv != 2:
        sys.exit(f"{src}: header v{hv} has no DTB section (the stock boot.img is v2)")
    rds = struct.unpack_from("<I", d, 1632)[0]  # recovery_dtbo_size (v1)
    ds = struct.unpack_from("<I", d, 1648)[0]   # dtb_size (v2)
    pages = lambda n: (n + ps - 1) // ps
    off = ps * (1 + pages(ks) + pages(rs) + pages(ss) + pages(rds))
    b = d[off:off + ds]
    if not ds or len(b) != ds or b[:4] != b"\xd0\x0d\xfe\xed":
        sys.exit(f"{src}: no DTB section")
    open(out, "wb").write(b)
    print(f"{out}: DTB section, {ds} bytes")


def uefi(src, out):
    d, ks, _, _, ps, _ = header(src)
    z = zlib.decompressobj(16 + zlib.MAX_WBITS)
    fd = z.decompress(d[ps:ps + ks]) + z.flush()
    if not z.eof:
        sys.exit(f"{src}: kernel is not a complete gzip stream")
    open(out, "wb").write(fd)  # z.unused_data: the appended DTBs, dropped
    print(f"{out}: UEFI (shim + FD), {len(fd)} bytes")


if len(sys.argv) != 4 or sys.argv[1] not in ("dtb", "uefi"):
    sys.exit("usage: bootimg-parts.py {dtb|uefi} <in.img> <out>")
{"dtb": dtb, "uefi": uefi}[sys.argv[1]](sys.argv[2], sys.argv[3])
