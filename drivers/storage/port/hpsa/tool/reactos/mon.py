#!/usr/bin/env python3
# mon.py MONSOCK 'cmd' ['cmd'...]: run QEMU monitor commands, print their output
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); time.sleep(0.3); s.recv(65536)
for c in sys.argv[2:]:
    s.send((c + '\n').encode()); time.sleep(1.0)
    out = b''
    s.settimeout(1.0)
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except socket.timeout:
        pass
    sys.stdout.write(out.decode(errors='replace').replace('\r', ''))
