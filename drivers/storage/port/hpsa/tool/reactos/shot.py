#!/usr/bin/env python3
# shot.py MONSOCK OUT.ppm: QEMU monitor screendump
import socket, sys, time
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); time.sleep(0.3); s.recv(65536)
s.send(('screendump %s\n' % sys.argv[2]).encode()); time.sleep(1.5); s.close()
