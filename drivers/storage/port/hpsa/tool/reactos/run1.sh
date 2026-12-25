#!/bin/bash
# run1.sh: live ISO with ssh, boot with cissemu, partition/format/write.  Log: /workspace/hpsa-test/run1.log
T=${HPSA_TEST:-/workspace/hpsa-test}; S=$(cd "$(dirname "$0")" && pwd)
exec > $T/run1.log 2>&1
set -x
cd $T
if [ ! -f live.iso ] || [ ${ROS_BUILD:-/workspace/hpsa/build}/bootcd.iso -nt live.iso ]; then
  cp key.pub ak.pub
  # Default boot entry: live system, KDBG with debug output on COM1
  rm -rf ov; mkdir ov
  7z x -so ${ROS_BUILD:-/workspace/hpsa/build}/bootcd.iso freeldr.ini | python3 $S/freeldr.py > ov/freeldr.ini
  bash ${MKLIVEISO:-/workspace/livessh/mkliveiso.sh} -b ${ROS_BUILD:-/workspace/hpsa/build}/bootcd.iso -o $T/live.iso -n HPSATEST -k $T/ak.pub -H $T/hostkeys -a $T/ov > mklive.log 2>&1 || { tail mklive.log; echo DONE; exit 1; }
fi
7z x -so live.iso freeldr.ini | tr -d '\r' | grep -A3 '^\[HPSA_COM1\]'
rm -f vol0.img; truncate -s 2G vol0.img
bash $S/ros.sh stop $T/r1; rm -rf r1; EMU=$T/cissemu bash $S/ros.sh start $T/r1 live.iso vol0.img
bash $S/ros.sh waitssh $T/r1 600
bash $S/fmtwrite.sh $T/r1
echo DONE
