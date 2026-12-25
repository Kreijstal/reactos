#!/bin/bash
# linux.sh <outdir> <cissemu> <volume file> [write|check] [cissemu options]
# Boot a small Linux guest whose hpsa driver talks to cissemu, as a check of
# the model against the reference driver.  Needs the host's kernel and its
# hpsa / scsi_transport_sas modules (KVER, default: the newest installed).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
O=$(realpath -m "$1"); EMU=$(realpath "$2"); VOL=$(realpath "$3"); MODE=${4:-write}; shift 4 || true
KVER=${KVER:-$(ls /usr/lib/modules | sort -V | tail -1)}
M=/usr/lib/modules/$KVER
rm -rf "$O"; mkdir -p "$O/root"
gcc -static -O2 -o "$O/root/init" "$HERE/init.c"
for k in kernel/drivers/scsi/scsi_transport_sas.ko kernel/drivers/scsi/hpsa.ko; do
    zstd -q -d -f "$M/$k.zst" -o "$O/root/$(basename $k)"
done
(cd "$O/root" && find . | cpio -o -H newc --quiet) > "$O/initrd.cpio"
"$EMU" -c "$O/ctl.sock" "$@" "$O/vfu.sock" "$VOL" > "$O/cissemu.log" 2>&1 & EPID=$!
for i in $(seq 50); do [ -S "$O/vfu.sock" ] && break; sleep 0.1; done
timeout ${TIMEOUT:-240} qemu-system-x86_64 -enable-kvm -m 512 -smp 2 -no-reboot -display none \
  -object memory-backend-memfd,id=mem,size=512M,share=on -machine q35,memory-backend=mem \
  -kernel "$M/vmlinuz" -initrd "$O/initrd.cpio" \
  -append "console=ttyS0 panic=-1 loglevel=7 cissmode=$MODE" \
  -device "{\"driver\":\"vfio-user-pci\",\"socket\":{\"type\":\"unix\",\"path\":\"$O/vfu.sock\"}}" \
  -serial file:"$O/serial.log" > "$O/qemu.log" 2>&1 || echo "qemu exit $?" >> "$O/qemu.log"
sleep 1; kill $EPID 2>/dev/null; wait $EPID 2>/dev/null || true
grep -a -E 'INIT:|hpsa|sd 0:|scsi 0:|sda' "$O/serial.log" | tr -d '\r'
echo "--- cissemu"; tail -n 25 "$O/cissemu.log"
