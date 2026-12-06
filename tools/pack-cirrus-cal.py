#!/usr/bin/env python3
"""Pack the Galaxy Tab S7+ factory speaker calibration (sec_efs /cirrus)
into the four 24-byte R8QC records read by the patched cs35l41 driver.

Usage: pack-cirrus-cal.py <dir with rdc_cal*, vsc_cal*, isc_cal*, temp_cal>
                          <output dir>

Mapping (stock DT: cirrus,mfd-suffix and the cs35l41_xx symbols):
  ""    -> 0x41 RL      "_r"  -> 0x40 RR
  "_b"  -> 0x43 FL      "_br" -> 0x42 FR
Writes <output>/gts7xl/cs35l41-{fl,fr,rl,rr}.cal (mode 0600).
"""
import os
import struct
import sys

AMPS = {'': 'rl', '_r': 'rr', '_b': 'fl', '_br': 'fr'}


def read_value(path):
    # Samsung reads 12 bytes, NUL padded, and parses them with kstrtoint(.., 0)
    data = open(path, 'rb').read()
    if len(data) != 12:
        sys.exit(f'{path}: expected 12 bytes, got {len(data)}')
    text = data.rstrip(b'\0').strip()
    if not text.isdigit() or (len(text) > 1 and text.startswith(b'0')):
        sys.exit(f'{path}: not a plain decimal value')
    return int(text)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, out = sys.argv[1], os.path.join(sys.argv[2], 'gts7xl')
    os.makedirs(out, mode=0o700, exist_ok=True)
    ambient = read_value(os.path.join(src, 'temp_cal'))
    if not 0 <= ambient <= 200:
        sys.exit(f'ambient {ambient} out of range')
    for suffix, name in AMPS.items():
        rdc = read_value(os.path.join(src, 'rdc_cal' + suffix))
        vsc = read_value(os.path.join(src, 'vsc_cal' + suffix))
        isc = read_value(os.path.join(src, 'isc_cal' + suffix))
        # Same bounds as Samsung's cirrus-cal.c and the driver
        if not 1 <= rdc <= 0xffffff:
            sys.exit(f'{name}: RDC {rdc} out of range')
        if not (vsc <= 0x10624 or 0xfef9dc <= vsc <= 0xffffff):
            sys.exit(f'{name}: VSC {vsc:#x} out of range')
        if not (isc <= 0x4189 or 0xffbe77 <= isc <= 0xffffff):
            sys.exit(f'{name}: ISC {isc:#x} out of range')
        path = os.path.join(out, f'cs35l41-{name}.cal')
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
        with os.fdopen(fd, 'wb') as f:
            f.write(struct.pack('<4s5I', b'R8QC', 1, rdc, ambient, vsc, isc))
        # RDC is Q13 in units of the amp constant (cirrus-cal.c)
        ohms = rdc * 292857 / 50000 / (1 << 13)
        print(f'{name}: RDC {rdc} (~{ohms:.2f} Ohm) VSC {vsc:#08x} '
              f'ISC {isc:#08x} -> {path}')


if __name__ == '__main__':
    main()
