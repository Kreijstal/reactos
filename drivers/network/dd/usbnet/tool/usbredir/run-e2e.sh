#!/bin/bash
# End-to-end test of usbnet.sys in QEMU: boot the ReactOS live system from a
# stick made by mkstick.sh (UEFI, KDBG on COM1), attach one USB Ethernet
# adapter to an xHCI controller, and let netprobe (10.0.2.99, on the same hub
# as QEMU's user network) watch for the DHCP lease and ping the guest.
#
#   run-e2e.sh ecm|ncm|ax88179|rtl8153 OUTDIR [SECONDS] [model options...]
#
#   ecm      QEMU's own usb-net (CDC-ECM configuration, 0525:a4a2)
#   ncm      ncm_model (a generic CDC-NCM device) over usb-redir
#   ax88179  ax88179_model over usb-redir
#   rtl8153  rtl8153_model over usb-redir
#
# Environment: QEMU (a qemu-system-x86_64 with usb-redir), STICK (from
# mkstick.sh; opened with snapshot=on, so runs can share it), OVMF_CODE and
# OVMF_VARS (edk2 x64 firmware), BIN (where build.sh put the models and
# netprobe), PORTBASE (default 47400), MEM (MiB, default 3072).  Optional:
# HOSTFWD, a QEMU user-net hostfwd rule (e.g. tcp:127.0.0.1:2222-:22), and
# HOOK, a command run once netprobe is done, with the VM still up (its
# output goes to OUTDIR/hook.log).
#
# For example:
#   ./build.sh ~/usbnet-bin
#   ./mkstick.sh build/bootcd.iso build/boot/freeldr/freeldr ~/stick.img
#   QEMU=... STICK=~/stick.img BIN=~/usbnet-bin ./run-e2e.sh rtl8153 ~/rtl1 600
# passes when netprobe prints "RESULT: PASS" (OUTDIR/probe.log); the
# driver's log is OUTDIR/usbnet.log.
set -u
MODE=$1; O=$2; SECS=${3:-420}; shift 3 2>/dev/null || shift $#
: "${QEMU:=qemu-system-x86_64}" "${STICK:?set STICK}" "${BIN:?set BIN}" "${PORTBASE:=47400}"
: "${OVMF_CODE:=/usr/share/edk2/x64/OVMF_CODE.4m.fd}" "${OVMF_VARS:=/usr/share/edk2/x64/OVMF_VARS.4m.fd}"
PR=$PORTBASE; QM=$((PORTBASE+1)); MM=$((PORTBASE+2)); QP=$((PORTBASE+3)); PP=$((PORTBASE+4))
rm -rf "$O"; mkdir -p "$O"
cp "$OVMF_VARS" "$O/vars.fd"

udp() { echo "dgram,id=$1,local.type=inet,local.host=127.0.0.1,local.port=$2,remote.type=inet,remote.host=127.0.0.1,remote.port=$3"; }

NET=(-nic none
     -netdev user,id=u,restrict=on${HOSTFWD:+,hostfwd=$HOSTFWD} -netdev hubport,id=hu,hubid=0,netdev=u
     -netdev "$(udp pr $QP $PP)" -netdev hubport,id=hp,hubid=0,netdev=pr
     -device qemu-xhci,id=xhci)
MPID=
case $MODE in
ecm)
    DEV=(-netdev hubport,id=hg,hubid=0 -device usb-net,netdev=hg,bus=xhci.0) ;;
ax88179|rtl8153|ncm)
    "$BIN/${MODE}_model" $PR $QM $MM "$@" > "$O/model.log" 2>&1 & MPID=$!
    sleep 1
    DEV=(-netdev "$(udp md $QM $MM)" -netdev hubport,id=hm,hubid=0,netdev=md
         -chardev socket,id=rd,host=127.0.0.1,port=$PR -device usb-redir,chardev=rd,bus=xhci.0) ;;
*)
    echo "unknown mode $MODE"; exit 2 ;;
esac

"$BIN/netprobe" $QP $PP "$SECS" -tcp 135 -tcp 445 -tcp 80 > "$O/probe.log" 2>&1 & NPID=$!

"$QEMU" -enable-kvm -cpu host -m ${MEM:-3072} -smp 2 -machine q35 -display none -vga std \
    -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
    -drive if=pflash,format=raw,file="$O/vars.fd" \
    -drive if=none,id=stick,file="$STICK",format=raw,snapshot=on \
    "${NET[@]}" -device usb-storage,drive=stick,bus=xhci.0 "${DEV[@]}" \
    -serial file:"$O/com1.log" -monitor unix:"$O/mon.sock",server=on,wait=off \
    > "$O/qemu.log" 2>&1 & QPID=$!
echo "qemu $QPID model ${MPID:--} probe $NPID" > "$O/pids"

mon() { python3 - "$O/mon.sock" "$@" <<'MON'
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
try: s.connect(sys.argv[1])
except OSError: sys.exit(0)
s.settimeout(3); time.sleep(0.3)
try: s.recv(65536)
except OSError: pass
for c in sys.argv[2:]:
    s.send(c.encode() + b"\n"); time.sleep(1.5)
    try: s.recv(65536)
    except OSError: pass
MON
}

wait $NPID; echo "probe exit $?" > "$O/probe.rc"
[ -n "${HOOK:-}" ] && { bash -c "$HOOK" > "$O/hook.log" 2>&1; echo "hook exit $?" >> "$O/hook.log"; }
# Leave the link idle for a while, then look at the screen.
sleep 5
mon "screendump $O/screen.ppm" quit
for i in $(seq 1 20); do kill -0 $QPID 2>/dev/null || break; sleep 1; done
kill $QPID 2>/dev/null; wait $QPID 2>/dev/null
[ -n "$MPID" ] && { kill $MPID 2>/dev/null; wait $MPID 2>/dev/null; }
grep -a 'usbnet' "$O/com1.log" > "$O/usbnet.log"
rm -f "$O/vars.fd"
grep -a 'RESULT' "$O/probe.log"
echo done > "$O/done"
