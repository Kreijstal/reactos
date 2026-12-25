#!/usr/bin/env python3
# freeldr.py < freeldr.ini > freeldr.ini: make "live system, KDBG on COM1" the default entry.
# /KDBAUTO=CONTINUE: nobody types at the KDBG prompt in these runs; a break such as the
# UNIMPLEMENTED one in ramdisk.sys (IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, sent by diskpart)
# is logged and the system goes on.
import re, sys
t = sys.stdin.read().replace('\r\n', '\n')
t = re.sub(r'(?m)^DefaultOS=.*$', 'DefaultOS=HPSA_COM1', t)
t = re.sub(r'(?m)^TimeOut=.*$', 'TimeOut=1', t)
t = t.replace('[Operating Systems]\n', '[Operating Systems]\nHPSA_COM1="ReactOS live, KDBG on COM1"\n', 1)
t += ('\n[HPSA_COM1]\nBootType=Windows2003\nSystemPath=\\reactos\n'
      'Options=/KERNEL=ntkrnlk.exe /DEBUG /DEBUGPORT=COM1 /BAUDRATE=115200 /KDBAUTO=CONTINUE /SOS /NOGUIBOOT /FASTDETECT /MININT\n')
sys.stdout.write(t.replace('\n', '\r\n'))
