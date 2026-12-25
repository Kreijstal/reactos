#!/bin/bash
# runall.sh: run1.sh (boot, partition, format, write) then run3.sh (reboot, power cycle, checks)
S=$(cd "$(dirname "$0")" && pwd)
bash $S/run1.sh; bash $S/run3.sh
