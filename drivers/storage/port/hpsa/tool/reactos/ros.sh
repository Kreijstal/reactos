#!/bin/bash
# ros.sh: run a ReactOS live CD under QEMU with cissemu as its HP Smart Array.
#   ros.sh start DIR ISO VOLUME [cissemu options]   (env PORT: ssh forward, MEM: guest MB,
#                                                    QEXTRA: more QEMU options)
#   ros.sh stop DIR                                 kills that run's QEMU and cissemu by PID
#   ros.sh ssh DIR COMMAND                          runs COMMAND in the guest (MSYS2 bash)
#   ros.sh waitssh DIR SECONDS                      waits until the guest's sshd answers
# The guest key is DIR/../key (ssh-keygen'ed if missing); its public half
# must be in the ISO's authorized_keys (mkliveiso.sh -k).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
EMU=${EMU:-$HERE/../../cissemu}
CMD=$1; D=$(realpath -m "$2"); shift 2
KEY=$(dirname "$D")/key
SSHO="-i $KEY -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=10"
case $CMD in
start)
    ISO=$(realpath "$1"); VOL=$(realpath "$2"); shift 2
    mkdir -p "$D"; cd "$D"
    [ -f q.pid ] && kill "$(cat q.pid)" 2>/dev/null || true
    [ -f emu.pid ] && kill "$(cat emu.pid)" 2>/dev/null || true
    rm -f q.pid emu.pid vfu.sock ctl.sock
    echo "${PORT:-2341}" > port
    "$EMU" -c "$D/ctl.sock" "$@" "$D/vfu.sock" "$VOL" >> emu.log 2>&1 & echo $! > emu.pid
    for i in $(seq 50); do [ -S vfu.sock ] && break; sleep 0.1; done
    M=${MEM:-2048}
    qemu-system-x86_64 -enable-kvm -cpu host -smp 2 -m $M \
      -object memory-backend-memfd,id=mem,size=${M}M,share=on -machine pc,memory-backend=mem \
      -cdrom "$ISO" -boot d \
      -device "{\"driver\":\"vfio-user-pci\",\"socket\":{\"type\":\"unix\",\"path\":\"$D/vfu.sock\"}}" \
      -netdev user,id=n,hostfwd=tcp:127.0.0.1:$(cat port)-:22 -device e1000,netdev=n \
      -display none -vga std $QEXTRA \
      -serial file:"$D/com1.log" \
      -monitor unix:"$D/mon.sock",server=on,wait=off -daemonize -pidfile "$D/q.pid" >> qemu.log 2>&1
    echo "started: qemu $(cat q.pid), cissemu $(cat emu.pid), ssh port $(cat port)"
    ;;
stop)
    cd "$D"
    [ -f q.pid ] && kill "$(cat q.pid)" 2>/dev/null || true
    sleep 1
    [ -f emu.pid ] && kill "$(cat emu.pid)" 2>/dev/null || true
    sleep 1
    rm -f q.pid emu.pid
    ;;
ssh)
    exec timeout ${STO:-600} ssh $SSHO -p "$(cat "$D/port")" Administrator@127.0.0.1 "export MSYS2_ARG_CONV_EXCL='*'; $*"
    ;;
waitssh)
    END=$(( $(date +%s) + $1 ))
    while [ "$(date +%s)" -lt $END ]; do
        if ssh $SSHO -p "$(cat "$D/port")" Administrator@127.0.0.1 true 2>/dev/null; then echo "ssh up"; exit 0; fi
        sleep 10
    done
    echo "ssh did not come up"; exit 1
    ;;
*)
    sed -n '2,9p' "$0"; exit 2;;
esac
