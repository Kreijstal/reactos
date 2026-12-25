#!/usr/bin/env python3
# ctl.py CTLSOCK 'command': send one command to cissemu's control socket, print the answer
import socket, sys
s = socket.socket(socket.AF_UNIX); s.connect(sys.argv[1]); s.send((sys.argv[2] + '\n').encode())
s.settimeout(2)
try:
    print(s.recv(4096).decode().strip())
except socket.timeout:
    pass
