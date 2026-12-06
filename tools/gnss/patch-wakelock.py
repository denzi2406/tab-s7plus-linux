#!/usr/bin/env python3
"""Make Android 13's libhardware_legacy.so wakelocks no-ops for gpsd on Linux.

acquire_wake_lock() and android::wakelock::WakeLock ask the SystemSuspend
service over /dev/binder; without Android's servicemanager libbinder aborts
("Binder driver could not be opened"). The library stays in place (gpsd and
libwrappergps import more of it); only these entry points get
"mov w0, #0; ret". Linux wakelocks are not needed: gpsd only runs while the
tablet is awake.

Usage: patch-wakelock.py <in libhardware_legacy.so> <out>
"""
import struct
import sys

STUBS = [
    'acquire_wake_lock',
    'release_wake_lock',
    # WakeLock::WakeLockImpl::WakeLockImpl(const std::string&) / ~WakeLockImpl()
    '_ZN7android8wakelock8WakeLock12WakeLockImplC1ERKNSt3__112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEE',
    '_ZN7android8wakelock8WakeLock12WakeLockImplC2ERKNSt3__112basic_stringIcNS3_11char_traitsIcEENS3_9allocatorIcEEEE',
    '_ZN7android8wakelock8WakeLock12WakeLockImplD1Ev',
    '_ZN7android8wakelock8WakeLock12WakeLockImplD2Ev',
]
RET0 = struct.pack('<II', 0x52800000, 0xd65f03c0)	# mov w0, #0; ret


def main(src, dst):
    data = bytearray(open(src, 'rb').read())
    assert data[:4] == b'\x7fELF' and data[4] == 2, 'not ELF64'
    e_phoff, e_shoff = struct.unpack_from('<QQ', data, 0x20)
    e_phentsize, e_phnum, e_shentsize, e_shnum = struct.unpack_from('<HHHH', data, 0x36)
    loads = []
    for i in range(e_phnum):
        p_type, _, p_offset, p_vaddr, _, p_filesz = struct.unpack_from(
            '<IIQQQQ', data, e_phoff + i * e_phentsize)
        if p_type == 1:
            loads.append((p_vaddr, p_offset, p_filesz))
    secs = [struct.unpack_from('<IIQQQQIIQQ', data, e_shoff + i * e_shentsize)
            for i in range(e_shnum)]
    dynsym = next(s for s in secs if s[1] == 11)	# SHT_DYNSYM
    strtab = secs[dynsym[6]]
    syms = {}
    for off in range(dynsym[4], dynsym[4] + dynsym[5], 24):
        st_name, st_info, _, st_shndx, st_value, st_size = struct.unpack_from('<IBBHQQ', data, off)
        if st_shndx == 0 or st_info & 0xf != 2:	# defined FUNC only
            continue
        n = data[strtab[4] + st_name:data.index(b'\0', strtab[4] + st_name)].decode()
        syms[n] = st_value
    patched = 0
    for name in STUBS:
        if name not in syms:
            print('not defined here: %s' % name)
            continue
        va = syms[name]
        fo = next(o + va - v for v, o, sz in loads if v <= va < v + sz)
        data[fo:fo + 8] = RET0
        patched += 1
        print('patched %-24s va 0x%x file 0x%x' % (name[:24], va, fo))
    if not any(n in syms for n in STUBS[:2]):
        sys.exit('acquire/release_wake_lock not found')
    open(dst, 'wb').write(data)
    print('%d functions patched -> %s' % (patched, dst))


if __name__ == '__main__':
    main(*sys.argv[1:3])
