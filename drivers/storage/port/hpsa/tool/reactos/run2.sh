#!/bin/bash
# run2.sh: unattended first-stage install (bootcdregtest.iso) onto a cissemu logical volume,
# then check the result from the host.  Log: /workspace/hpsa-test/run2.log
# The CISS volume has no BIOS (INT 13h) mapping, as there is no option ROM, and Setup puts
# the system partition (boot loader) only on a BIOS disk: a small IDE disk is that, disk 0,
# and the unattended answers name partition 1 of the CISS volume (disk 1, after the IDE disk)
# as the target.  Unattended Setup only takes a partition that exists, so the host makes it;
# Setup formats it.
T=${HPSA_TEST:-/workspace/hpsa-test}; S=$(cd "$(dirname "$0")" && pwd); D=$T/r2
exec > $T/run2.log 2>&1
cd $T
bash $S/ros.sh stop $D; rm -rf $D
rm -f inst.img sys.img inst.iso; truncate -s 3G inst.img; truncate -s 128M sys.img
echo 'start=2048, type=c' | sfdisk -q inst.img
mkdir -p $D
7z x -so ${ROS_BUILD:-/workspace/hpsa/build}/bootcdregtest.iso amd64/unattend.inf > $D/unattend.inf
sed -i "s/^DestinationDiskNumber *= *.*/DestinationDiskNumber = ${DESTDISK:-1}/" $D/unattend.inf
grep -a "DestinationDiskNumber" $D/unattend.inf
xorriso -indev ${ROS_BUILD:-/workspace/hpsa/build}/bootcdregtest.iso -outdev inst.iso -boot_image any replay \
        -map $D/unattend.inf /amd64/unattend.inf -commit 2>&1 | tail -2
PORT=2342 QEXTRA="-no-reboot -drive file=$T/sys.img,format=raw,if=ide,index=0" EMU=$T/cissemu \
    bash $S/ros.sh start $D inst.iso inst.img
QP=$(cat $D/q.pid)
# setup reboots at the end of the first stage; -no-reboot turns that into an exit
for i in $(seq 1 240); do kill -0 $QP 2>/dev/null || break; sleep 10; done
if kill -0 $QP 2>/dev/null; then echo "setup still running after 30 min"; python3 $S/shot.py $D/mon.sock $D/stuck.ppm; fi
bash $S/ros.sh stop $D
echo "== cissemu"; tail -n 12 $D/emu.log
echo "== IDE system disk"; sfdisk -d sys.img; OFF0=$(( $(sfdisk -J sys.img | python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["start"])') * 512 ))
MTOOLS_SKIP_CHECK=1 mdir -i sys.img@@$OFF0 ::/ | head -12
echo "== partition table"; sfdisk -d inst.img
OFF=$(( $(sfdisk -J inst.img | python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["start"])') * 512 ))
export MTOOLS_SKIP_CHECK=1
echo "== volume"; minfo -i inst.img@@$OFF :: | grep -E "type|label|sector size|big size" ; mdir -i inst.img@@$OFF ::/ | head -20
mdir -i inst.img@@$OFF ::/Windows/system32/drivers/hpsa.sys ::/Windows/system32/drivers/storport.sys
mcopy -o -i inst.img@@$OFF ::/Windows/system32/config/SYSTEM $D/SYSTEM && \
  hivexregedit --export --prefix 'HKEY_LOCAL_MACHINE\SYSTEM' $D/SYSTEM '\' > $D/system.reg 2>/dev/null
echo "== installed SYSTEM hive: hpsa"
grep -n -i -A8 '\\Services\\hpsa\]' $D/system.reg | head -20
grep -n -i -A3 'CriticalDeviceDatabase\\PCI#VEN_103C' $D/system.reg | head -20
grep -n -i -A3 'Enum\\PCI\\VEN_103C' $D/system.reg | head -30
echo "== freeldr.ini (system disk)"; mtype -i sys.img@@$OFF0 ::/freeldr.ini | tr -d '\r' | grep -i -E "SystemPath|Options" | head
rm -f inst.iso
echo DONE
