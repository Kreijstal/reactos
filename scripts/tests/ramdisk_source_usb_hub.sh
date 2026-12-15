#!/bin/bash
#
# Boots the live system from a USB stick behind a USB hub, as a boot image
# that the loader puts only in part in memory (/RDLOADLENGTH=): the rest is
# read from the image file on the stick. The disk only comes up after the
# boot drivers are loaded, so the kernel must not read the part that is not
# in memory before ramdisk.sys has found the file (see IopWaitForRamdiskSource).
#
# The image is the boot CD's file tree with only fs_rec.sys and fastfat.sys,
# which find the file, at its start; every other driver is past the part in
# memory. Passes when the device installer starts within the time limit.
#
# Usage: ramdisk_source_usb_hub.sh <build dir> <scratch dir> [seconds]
# Needs qemu-system-x86_64 with KVM, OVMF, mtools, sfdisk, mkfs.vfat, xorriso.
#
set -e
BUILD=$(cd "$1" && pwd); WORK=$(mkdir -p "$2" && cd "$2" && pwd); LIMIT=${3:-180}
OVMF_CODE=${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE_4M.fd}
OVMF_VARS=${OVMF_VARS:-/usr/share/OVMF/OVMF_VARS_4M.fd}
RESIDENT=54525952
export MTOOLS_SKIP_CHECK=1

# The image: the boot CD's tree, the file system drivers first
rm -rf "$WORK/tree" "$WORK/image.iso"
mkdir "$WORK/tree"
xorriso -osirrox on -indev "$BUILD/bootcd.iso" -extract / "$WORK/tree" >/dev/null 2>&1
chmod -R u+w "$WORK/tree"
(cd "$WORK" && printf 'tree/reactos/system32/drivers/fs_rec.sys 100\ntree/reactos/system32/drivers/fastfat.sys 99\n' > sort &&
 "$BUILD/host-tools/bin/mkisofs" -quiet -o image.iso -iso-level 4 -volid ReactOS -sort sort -no-cache-inodes tree 2>/dev/null)
rm -rf "$WORK/tree"

# The stick: one FAT32 partition with the UEFI loader, freeldr.ini and the image
SIZE=$(( $(stat -c %s "$WORK/image.iso") / 1048576 + 64 ))
rm -f "$WORK/stick.img" "$WORK/part.img"
truncate -s ${SIZE}M "$WORK/stick.img"
printf 'label: dos\nstart=2048, type=ef, bootable\n' | sfdisk -q "$WORK/stick.img"
truncate -s $(( SIZE * 1048576 - 1048576 )) "$WORK/part.img"
mkfs.vfat -F 32 "$WORK/part.img" >/dev/null
cat > "$WORK/freeldr.ini" <<EOF
[FREELOADER]
DefaultOS=Live
TimeOut=0

[Operating Systems]
Live="Live"

[Live]
BootType=Windows2003
SystemPath=ramdisk(0)\\reactos
Options=/DEBUG /DEBUGPORT=COM1 /BAUDRATE=115200 /SOS /NOGUIBOOT /FASTDETECT /MININT /RDEXPORTASCD /RDPATH=IMAGE.ISO /RDLOADLENGTH=$RESIDENT
EOF
xorriso -osirrox on -indev "$BUILD/bootcd.iso" -extract /efi/boot/bootx64.efi "$WORK/bootx64.efi" >/dev/null 2>&1
mmd -i "$WORK/part.img" ::/EFI ::/EFI/BOOT
mcopy -i "$WORK/part.img" "$WORK/bootx64.efi" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$WORK/part.img" "$WORK/freeldr.ini" ::/freeldr.ini
mcopy -i "$WORK/part.img" "$WORK/image.iso" ::/IMAGE.ISO
dd if="$WORK/part.img" of="$WORK/stick.img" bs=1M seek=1 conv=notrunc status=none
rm -f "$WORK/part.img" "$WORK/image.iso" "$WORK/bootx64.efi"

# Boot it, the stick behind a hub, without a GOP display
cp "$OVMF_VARS" "$WORK/vars.fd"
rm -f "$WORK/com1.log" "$WORK/com1.sock"
timeout -k 10 $(( LIMIT + 60 )) qemu-system-x86_64 -enable-kvm -machine q35 -cpu host -m 4096 -smp 2 -snapshot \
    -drive if=pflash,format=raw,readonly=on,file="$OVMF_CODE" \
    -drive if=pflash,format=raw,file="$WORK/vars.fd" \
    -device qemu-xhci,id=xhci -device usb-hub,bus=xhci.0,port=1 \
    -drive if=none,id=stick,format=raw,file="$WORK/stick.img" \
    -device usb-storage,bus=xhci.0,port=1.4,drive=stick,removable=on \
    -vga none -nic user,model=e1000 -display none \
    -chardev socket,id=com1,path="$WORK/com1.sock",server=on,wait=off,logfile="$WORK/com1.log" \
    -serial chardev:com1 &
QEMU=$!

# OVMF offers no boot option for a disk behind a hub: start the loader from
# its shell, which also reads the serial console
for i in $(seq 120); do
    sleep 1
    grep -aq "Shell>" "$WORK/com1.log" 2>/dev/null && break
done
sleep 2
python3 -c '
import socket, sys, time
s = socket.socket(socket.AF_UNIX)
s.connect(sys.argv[1])
for line in ("map -r", "fs0:", "\\EFI\\BOOT\\BOOTX64.EFI"):
    for ch in line + "\r":
        s.send(ch.encode()); time.sleep(0.02)
    time.sleep(1)
' "$WORK/com1.sock"

RESULT=FAIL
for i in $(seq $LIMIT); do
    sleep 1
    if grep -aq "install.c:[0-9]*) Installing:" "$WORK/com1.log" 2>/dev/null; then
        RESULT=PASS
        break
    fi
    kill -0 $QEMU 2>/dev/null || break
done
kill $QEMU 2>/dev/null || true
wait $QEMU 2>/dev/null || true

grep -a -E "BOOT DRIVERS LOADED|boot image file found|waits for the boot image|Installing:" "$WORK/com1.log" | head -4
echo "$RESULT"
[ $RESULT = PASS ]
