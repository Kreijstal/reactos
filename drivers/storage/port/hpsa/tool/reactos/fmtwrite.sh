#!/bin/bash
# fmtwrite.sh DIR: in the guest, partition and format the CISS volume (diskpart + format),
# write test data and record its checksum.  Prints what the guest says.
HERE=$(cd "$(dirname "$0")" && pwd); R="$HERE/ros.sh ssh $1"
STO=300 $R 'printf "list disk\r\n" > /tmp/l.txt; diskpart /s "$(cygpath -w /tmp/l.txt)"'
STO=300 $R 'printf "select disk 0\r\ndetail disk\r\nclean\r\ncreate partition primary id=0C\r\n" > /tmp/p.txt; diskpart /s "$(cygpath -w /tmp/p.txt)"'
sleep 5
# The new partition is the third volume (after the CD and the RAM drive R:)
STO=300 $R 'printf "list volume\r\nselect volume 2\r\nassign letter=H\r\nlist volume\r\n" > /tmp/a.txt; diskpart /s "$(cygpath -w /tmp/a.txt)"'
STO=300 $R 'cmd /c "echo Y| format H: /FS:FAT32 /Q /V:HPSAVOL"; cmd /c "dir H:\\"'
STO=300 $R 'cd /h && dd if=/dev/urandom of=big.bin bs=1M count=200 2>&1 | tail -1 && mkdir -p tree && for i in $(seq 1 50); do head -c $((i*1000+17)) /dev/urandom > tree/f$i.dat; done && echo "written by ReactOS over hpsa.sys" > hello.txt && sha256sum big.bin hello.txt tree/* > sums.txt && sync && wc -l sums.txt && head -2 sums.txt'
