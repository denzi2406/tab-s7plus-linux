#!/usr/bin/env python3
"""Minimal stand-in for Android's logd write socket (/dev/socket/logdw).

liblog sends one datagram per message: header {u8 log id, u16 tid,
u32 sec, u32 nsec}, then u8 priority, tag\\0, message\\0. Prints them as
"time P/tag(tid): message". Usage: fake-logd.py <socket path>
"""
import os
import socket
import struct
import sys
import time

PRIO = 'xxVDIWEFS'
path = sys.argv[1]
try:
    os.unlink(path)
except FileNotFoundError:
    pass
s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM)
s.bind(path)
os.chmod(path, 0o666)
while True:
    d = s.recv(65536)
    if len(d) < 12:
        continue
    lid, tid, sec, nsec = struct.unpack_from('<BHII', d, 0)
    body = d[11:]
    if lid == 2 or lid == 5:	# events/security: binary
        continue
    prio = body[0]
    parts = body[1:].split(b'\0')
    tag = parts[0].decode(errors='replace')
    msg = parts[1].decode(errors='replace') if len(parts) > 1 else ''
    print('%s %s/%s(%d): %s' % (time.strftime('%T', time.localtime(sec)),
          PRIO[prio] if prio < len(PRIO) else '?', tag, tid, msg.rstrip()), flush=True)
