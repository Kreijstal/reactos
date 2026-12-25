#!/bin/bash
# run3.sh: after run1.sh: reboot the guest and check the data, then power it off, start a
# new QEMU and a new cissemu on the same volume file, check again, and check from the host.
# Log: /workspace/hpsa-test/run3.log
T=${HPSA_TEST:-/workspace/hpsa-test}; S=$(cd "$(dirname "$0")" && pwd); D=$T/r1
exec > $T/run3.log 2>&1
cd $T
R="bash $S/ros.sh ssh $D"
waitdown() {   # until sshd stops answering (max 5 min)
    for i in $(seq 30); do STO=15 $R true 2>/dev/null || return 0; sleep 10; done; return 1; }

echo "== reboot from the guest"
STO=60 $R 'cmd /c "shutdown /r /t 0"'
waitdown && echo "guest went down"
bash $S/ros.sh waitssh $D 900
echo "== after the reboot"
STO=300 bash $S/verify.sh $D
echo "== cissemu after the reboot"; grep -E "reset|flush|mode" $D/emu.log | tail -8

echo "== power off from the guest"
QP=$(cat $D/q.pid)
STO=60 $R 'cmd /c "shutdown /s /t 0"'
for i in $(seq 60); do kill -0 $QP 2>/dev/null || break; sleep 5; done
kill -0 $QP 2>/dev/null && echo "QEMU still running 5 min after the shutdown" || echo "QEMU exited: guest powered off"
bash $S/ros.sh stop $D
echo "== cissemu at exit"; tail -n 6 $D/emu.log

echo "== host-side check of the volume file"
export MTOOLS_SKIP_CHECK=1
sfdisk -d vol0.img
OFF=$(( $(sfdisk -J vol0.img | python3 -c 'import json,sys; print(json.load(sys.stdin)["partitiontable"]["partitions"][0]["start"])') * 512 ))
rm -rf hostchk; mkdir hostchk
minfo -i vol0.img@@$OFF :: | grep -E "disk type|label"
mcopy -s -i vol0.img@@$OFF ::/ hostchk/ && (cd hostchk && sha256sum -c --quiet sums.txt && echo "HOST VERIFY: all $(wc -l < sums.txt) files intact" && cat hello.txt)
rm -rf hostchk

echo "== cold start: new cissemu and QEMU on the same volume file"
mv $D/emu.log $D/emu-1.log; mv $D/com1.log $D/com1-1.log
EMU=$T/cissemu bash $S/ros.sh start $D live.iso vol0.img
bash $S/ros.sh waitssh $D 900
STO=300 bash $S/verify.sh $D
bash $S/ros.sh stop $D
echo DONE
