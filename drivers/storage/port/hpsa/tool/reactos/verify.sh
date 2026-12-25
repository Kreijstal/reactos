#!/bin/bash
# verify.sh DIR: in the guest, find the volume fmtwrite.sh wrote (whatever letter it has now)
# and check its files against the checksums recorded then.
HERE=$(cd "$(dirname "$0")" && pwd); R="$HERE/ros.sh ssh $1"
$R 'printf "list volume\r\n" > /tmp/v.txt; diskpart /s "$(cygpath -w /tmp/v.txt)" | grep -E "Volume [0-9]"
for d in c d e f g h i j k l; do [ -f /$d/sums.txt ] && break; done
[ -f /$d/sums.txt ] || { echo "VERIFY: no volume with sums.txt"; exit 1; }
cd /$d && echo "volume ${d^^}:" && sha256sum -c --quiet sums.txt && echo "VERIFY: all $(wc -l < sums.txt) files intact on ${d^^}:"; cat hello.txt'
