#!/usr/bin/env python3
"""Build a minimal Android (bionic) runtime tree for Samsung's Broadcom gpsd.

Takes the stock images (system.img, vendor.img and the apex_payload.img of the
runtime and conscrypt APEX; make-gnss-root.sh unpacks them) and copies gpsd
plus the transitive closure of its shared libraries into <root>, laid out like
Android:

  root/apex/com.android.runtime/{bin,lib64,lib64/bionic}
  root/apex/com.android.conscrypt/lib64
  root/system/lib64, root/vendor/{bin/hw,lib64}

Only reads the images (debugfs). Usage:
  collect-runtime.py <system.img> <vendor.img> <runtime payload> <conscrypt payload> <root>
"""
import os
import re
import subprocess
import sys

IMG = {}
ROOT = None

# (image, path in image, path in root) - first hit wins
SEARCH = [
    ('rt', '/lib64/bionic', '/apex/com.android.runtime/lib64/bionic'),
    ('rt', '/lib64', '/apex/com.android.runtime/lib64'),
    ('cc', '/lib64', '/apex/com.android.conscrypt/lib64'),
    ('ven', '/lib64', '/vendor/lib64'),
    ('sys', '/system/lib64', '/system/lib64'),
    ('sys', '/system/system_ext/lib64', '/system_ext/lib64'),
]


def debugfs(img, cmd):
    r = subprocess.run(['debugfs', '-R', cmd, IMG[img]],
                       capture_output=True, text=True)
    return r.stdout


def stat(img, path):
    """None if missing, ('link', target) for a symlink, ('file', None) else."""
    out = debugfs(img, 'stat "%s"' % path)
    if 'Type:' not in out:
        return None
    if 'Type: symlink' in out:
        m = re.search(r'Fast link dest: "([^"]*)"', out)
        if m:
            return ('link', m.group(1))
        return ('link', None)
    return ('file', None)


def dump(img, path, dest):
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    subprocess.run(['debugfs', '-R', 'dump "%s" "%s"' % (path, dest), IMG[img]],
                   capture_output=True, check=True)
    if not os.path.getsize(dest):
        sys.exit('empty dump: %s:%s' % (img, path))


def needed(elf):
    out = subprocess.run(['readelf', '-d', elf], capture_output=True, text=True).stdout
    return re.findall(r'\(NEEDED\)\s+Shared library: \[([^\]]+)\]', out)


def find_lib(name):
    for img, idir, rdir in SEARCH:
        st = stat(img, idir + '/' + name)
        if st is None:
            continue
        if st[0] == 'link':
            # /system/lib64/libc.so etc. point into the runtime APEX, which
            # is searched first anyway; other links: keep looking
            continue
        return img, idir + '/' + name, rdir + '/' + name
    return None


def main():
    global ROOT
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    for k, p in zip(('sys', 'ven', 'rt', 'cc'), sys.argv[1:5]):
        if not os.path.isfile(p):
            sys.exit('no such image: %s' % p)
        IMG[k] = p
    ROOT = sys.argv[5]
    todo = []
    for img, ipath, rpath in [
            ('rt', '/bin/linker64', '/apex/com.android.runtime/bin/linker64'),
            ('ven', '/bin/hw/gpsd', '/vendor/bin/hw/gpsd')]:
        dump(img, ipath, ROOT + rpath)
        todo.append(ROOT + rpath)
    seen = set()
    missing = []
    while todo:
        elf = todo.pop()
        for lib in needed(elf):
            if lib in seen:
                continue
            seen.add(lib)
            hit = find_lib(lib)
            if not hit:
                missing.append((lib, os.path.basename(elf)))
                continue
            img, ipath, rpath = hit
            dump(img, ipath, ROOT + rpath)
            print('%-45s <- %s:%s' % (lib, img, ipath))
            todo.append(ROOT + rpath)
    for lib, by in missing:
        print('MISSING %s (needed by %s)' % (lib, by))
    print('%d libraries, %d missing' % (len(seen) - len(missing), len(missing)))
    if missing:
        sys.exit(1)


if __name__ == '__main__':
    main()
