#!/usr/bin/env python3
# Carry a binary patch (orig_a -> patched_a) over to a sibling build of the
# same file (orig_b): every byte that differs between orig_a and patched_a is
# written into orig_b. Refuses if orig_b differs in length or holds another
# original byte at a patched offset, i.e. if the builds are not the same code.
#
#   transfer-patch.py <orig_a> <patched_a> <orig_b> <patched_b out>
#
# Used for the Mu-Silicium UEFI drivers: the S20 FE (r8q) and the Tab S7+
# (gts7xl) run the same Qualcomm build BOOT.XF.3.2-00278-SM8250-2.
import sys

if len(sys.argv) != 5:
    sys.exit("usage: transfer-patch.py <orig_a> <patched_a> <orig_b> <patched_b out>")
oa, pa, ob = (open(p, "rb").read() for p in sys.argv[1:4])
out = sys.argv[4]
if len(oa) != len(ob):
    sys.exit(f"{sys.argv[3]}: {len(ob)} bytes, the original has {len(oa)}: not the same build")
res = bytearray(ob)
n = 0
for i in range(min(len(oa), len(pa))):
    if oa[i] != pa[i]:
        if ob[i] != oa[i]:
            sys.exit(f"{sys.argv[3]}: offset {i:#x} holds {ob[i]:#04x}, the original {oa[i]:#04x}")
        res[i] = pa[i]
        n += 1
tail = pa[len(oa):]
if len(pa) < len(oa):
    del res[len(pa):]
res += tail
open(out, "wb").write(res)
print(f"{out}: {n} bytes patched, {len(tail)} bytes appended")
