#!/bin/bash
# mkstick.sh BOOTCD.ISO FREELDR_DIR STICK.IMG
# A FAT USB stick image that boots under UEFI (OVMF) into the live system
# of BOOTCD.ISO, loaded whole into a RAM disk (/RDPATH= /RDEXPORTASCD), with
# KDBG output on COM1.  FREELDR_DIR is the build's boot/freeldr/freeldr
# (uefildr.efi, rosload.exe, freeldr.sys).  Booting the ISO from a RAM disk
# is much faster under QEMU than from the emulated CD-ROM.
set -e
ISO=$1; B=$2; OUT=$3
[ -f "$ISO" ] && [ -f "$B/uefildr.efi" ] && [ -n "$OUT" ] || { sed -n '2,7p' "$0"; exit 2; }
W=$(mktemp -d); trap 'rm -rf "$W"' EXIT
printf '%s\r\n' '[FREELOADER]' 'DefaultOS=Live' 'TimeOut=1' '[Display]' 'MinimalUI=Yes' \
    '[Operating Systems]' 'Live="ReactOS Live (KDBG on COM1)"' '[Live]' 'BootType=Windows2003' \
    'SystemPath=ramdisk(0)\reactos' \
    'Options=/KERNEL=ntkrnlk.exe /DEBUG /DEBUGPORT=COM1 /BAUDRATE=115200 /SOS /NOGUIBOOT /FASTDETECT /MININT /RDPATH=bootcd.iso /RDEXPORTASCD' \
    > "$W/freeldr.ini"
SZ=$(( $(stat -c %s "$ISO") / 1048576 + 100 ))
rm -f "$OUT"; truncate -s ${SZ}M "$OUT"
echo 'start=2048, type=c, bootable' | sfdisk -q "$OUT"
truncate -s $(( SZ - 1 ))M "$W/part.img"; mkfs.fat -F32 -n STICK "$W/part.img" > /dev/null
mmd -i "$W/part.img" ::/EFI ::/EFI/BOOT
mcopy -i "$W/part.img" "$B/uefildr.efi" ::/EFI/BOOT/BOOTX64.EFI
mcopy -i "$W/part.img" "$B/uefildr.efi" "$B/rosload.exe" "$B/freeldr.sys" "$W/freeldr.ini" ::/
mcopy -i "$W/part.img" "$ISO" ::/bootcd.iso
dd if="$W/part.img" of="$OUT" bs=1M seek=1 conv=notrunc status=none
