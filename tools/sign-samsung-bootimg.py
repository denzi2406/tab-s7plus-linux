#!/usr/bin/env python3
# Make any Android boot image (header v0-v2) acceptable to the Tab S7+ ABL
# (bootloader unlocked) without touching the cmdline: ramdisk/tags addresses,
# os_version, board name SRPTC16A002, AVB hash footer signed with AOSP's
# public test key (external/avb/test/data/testkey_rsa4096.pem). Needs avbtool.
# Usage: sign-samsung-bootimg.py <in.img> <out.img> {boot|recovery} --key testkey_rsa4096.pem
import argparse, struct, subprocess, sys
SIZES = {"boot": 71303168, "recovery": 86888448}
ap = argparse.ArgumentParser()
ap.add_argument("src"); ap.add_argument("out"); ap.add_argument("partition", choices=SIZES)
ap.add_argument("--key", required=True, help="AVB key, e.g. AOSP's testkey_rsa4096.pem")
a = ap.parse_args()
d = bytearray(open(a.src, "rb").read())
if d[:8] != b"ANDROID!":
    sys.exit(f"{a.src}: not an Android boot image")
hv = struct.unpack_from("<I", d, 40)[0]
if hv > 2:  # v3/v4 have another layout: these offsets would hit header_size/cmdline
    sys.exit(f"{a.src}: boot image header v{hv}, only v0-v2 are supported")
struct.pack_into("<I", d, 20, 0x02000000)   # ramdisk_addr
struct.pack_into("<I", d, 32, 0x01e00000)   # tags_addr
struct.pack_into("<I", d, 44, 0x1e000198)   # os_version (as in a working image)
d[48:64] = b"SRPTC16A002".ljust(16, b"\0")  # board name
open(a.out, "wb").write(bytes(d))
subprocess.run(["avbtool", "erase_footer", "--image", a.out], stderr=subprocess.DEVNULL)
subprocess.run(["avbtool", "add_hash_footer", "--image", a.out, "--partition_size", str(SIZES[a.partition]),
                "--partition_name", a.partition, "--algorithm", "SHA256_RSA4096", "--key", a.key,
                "--rollback_index", "1900000000"], check=True)
print("OK", a.out, a.partition)
