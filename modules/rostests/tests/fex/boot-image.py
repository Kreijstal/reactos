#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Build a minimal ARM64 kernel boot test disk from a Ninja build tree."""
import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

DRIVERS = """
acpi atapi battc beep blue buslogic cdfs cdrom classpnp cng disk fastfat
fltmgr fs_rec hidclass hidparse hidusb isapnp kbdclass kbdhid ks ksecdd
mouclass mouhid mountmgr msfs npfs mup ndis netio nmidebug ntfs null partmgr pci
pciide pciidex ramdisk rp1 rp1gem sacdrv scsiport sdbus sdport serial
storahci stornvme storport swenum ucx01000 uniata usbccgp usbd usbehci
usbhub usbhub3 usbohci usbport usbstor usbuhci usbxhci vga videoprt
viogpudo viostor watchdog wdf01000 wdfldr wmilib
"""
SYSTEM = """
bootvid.dll hal.dll kdcom.dll kernel32.dll ntdll.dll ntoskrnl.exe smss.exe
win32k.sys ftfd.dll framebuf.dll csrss.exe csrsrv.dll basesrv.dll
wmi.dll wow64.dll wow64win.dll wow64fex.dll arm64ecfex.dll c_1252.nls
c_437.nls l_intl.nls unicode.nls locale.nls
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("build", type=Path)
    parser.add_argument("image", type=Path)
    parser.add_argument("--config", default="Debug")
    parser.add_argument("--build-files", action="store_true")
    parser.add_argument("--native-test", type=Path,
                        help="use a native test executable as the initial process in this test disk")
    args = parser.parse_args()
    build = args.build.resolve()
    manifest = build / "boot" / f"livecd.{args.config}.lst"
    sources = {}
    for line in manifest.read_text().splitlines():
        dest, sep, src = line.partition("=")
        if sep:
            sources[dest.lower()] = Path(src)
    names = ["reactos/system32/" + name for name in SYSTEM.split()]
    names += ["reactos/system32/drivers/" + name + ".sys" for name in DRIVERS.split()]
    names += ["reactos/system32/config/" + name for name in
              ("default", "sam", "security", "software", "system")]
    names += ["reactos/syswow64/ntdll.dll", "reactos/syswow64/kernel32.dll"]
    names.append("reactos/winsxs/manifests/systemcompatible.manifest")
    names += [name for name in sources if name.startswith("reactos/winsxs/manifests/")
              and "_microsoft.windows.common-controls_" in name and "_5.82." in name]
    files = {name: sources[name] for name in names}
    files["EFI/BOOT/BOOTAA64.EFI"] = build / "boot/freeldr/freeldr/uefildr.efi"
    if args.build_files:
        guest = build / "wow64-guest"
        subprocess.run(["ninja", "-C", guest, "ntdll", "kernel32"], check=True)
        targets = [str(src.relative_to(build)) for src in files.values()
                   if build in src.parents and guest not in src.parents]
        subprocess.run(["ninja", "-C", build, *targets], check=True)

    if args.native_test:
        # Only the temporary disk layout changes. Never modify the build tree.
        files["reactos/system32/smss.exe"] = args.native_test
    source = Path(__file__).resolve().parents[4]
    ini = (source / "boot/bootdata/liveimg.ini").read_bytes()
    ini = ini.replace(b"DefaultOS=ReactOS\r", b"DefaultOS=ReactOS_Debug\r")
    ini = ini.replace(b"DefaultOS=ReactOS\n", b"DefaultOS=ReactOS_Debug\n")
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for dest, src in files.items():
            (root / dest).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(src, root / dest)
        for dest in ("freeldr.ini", "EFI/BOOT/freeldr.ini"):
            (root / dest).write_bytes(ini)
        # One active FAT32 LBA partition after a 1 MiB gap. Never overwrite a disk.
        with args.image.open("xb") as disk:
            disk.truncate(384 * 1024 * 1024)
            disk.seek(446)
            disk.write(struct.pack("<B3sB3sII", 128, b"\x20\x21\x00", 12,
                                   b"\xfe\xff\xff", 2048, 383 * 2048))
            disk.seek(510)
            disk.write(b"\x55\xaa")
        image = str(args.image.resolve()) + "@@1M"
        subprocess.run(["mformat", "-i", image, "-F", "-H", "2048", "-v", "ROSLIVE", "::"], check=True)
        subprocess.run(["mcopy", "-i", image, "-s", *root.iterdir(), "::"], check=True)


if __name__ == "__main__":
    main()
