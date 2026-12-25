#!/bin/bash
# run4.sh: after runall.sh, on the volume it wrote: fault injection (a lost completion, failed
# commands, a controller that stops answering), then MSI and simple-transport-only boots.
# Log: /workspace/hpsa-test/run4.log
T=${HPSA_TEST:-/workspace/hpsa-test}; S=$(cd "$(dirname "$0")" && pwd); D=$T/r4
exec > $T/run4.log 2>&1
cd $T
R="bash $S/ros.sh ssh $D"
CTL="python3 $S/ctl.py $D/ctl.sock"
hpsalog() { grep -a "HPSA:" $D/com1.log | sed 's/^.*HPSA:/HPSA:/' | grep -v -E "^HPSA: (Smart Array|transport support|logical volume|1 logical)" | tail -n ${1:-20}; }

bash $S/ros.sh stop $D; rm -rf $D
EMU=$T/cissemu PORT=2343 bash $S/ros.sh start $D live.iso vol0.img
bash $S/ros.sh waitssh $D 900

echo "== fault 1: the completion of one read is lost"
$CTL "drop 1"
STO=600 bash $S/verify.sh $D
hpsalog 8; grep -a "fault\|reset" $D/emu.log | tail -4

echo "== fault 2: three writes fail with a hardware error"
$CTL "error 3"
STO=600 $R 'cd /c && dd if=/dev/urandom of=e2.bin bs=1M count=32 conv=fsync 2>&1 | tail -1 && sha256sum e2.bin | tee e2.sum'
hpsalog 6; grep -a "failed with command status" $D/emu.log | tail -3

echo "== fault 3: the controller stops answering during a write"
( sleep 3; $CTL "hang" ) &
STO=900 $R 'cd /c && time dd if=/dev/urandom of=h3.bin bs=1M count=64 conv=fsync 2>&1 | tail -1 && sha256sum h3.bin | tee h3.sum'
wait
hpsalog 14; grep -a "fault\|reset\|mode" $D/emu.log | tail -6
echo "== after the faults"
STO=600 bash $S/verify.sh $D
STO=120 $R 'cd /c && sha256sum -c e2.sum h3.sum'
STO=60 $R 'cmd /c "shutdown /s /t 0"'
QP=$(cat $D/q.pid); for i in $(seq 60); do kill -0 $QP 2>/dev/null || break; sleep 5; done
bash $S/ros.sh stop $D
tail -n 3 $D/emu.log

for MODE in -M -S; do
    echo "== boot with cissemu $MODE"
    mv $D/com1.log $D/com1-before$MODE.log; mv $D/emu.log $D/emu-before$MODE.log
    EMU=$T/cissemu PORT=2343 bash $S/ros.sh start $D live.iso vol0.img $MODE
    bash $S/ros.sh waitssh $D 900
    STO=600 bash $S/verify.sh $D
    STO=300 $R 'cd /c && dd if=/dev/urandom of=m.bin bs=1M count=64 conv=fsync 2>&1 | tail -1 && sha256sum m.bin > m.sum && sha256sum -c m.sum'
    grep -a "HPSA:" $D/com1.log | sed 's/^.*HPSA:/HPSA:/' | head -12
    bash $S/ros.sh stop $D
    grep -a "mode\|MSI\|final" $D/emu.log | tail -5
done
echo DONE
