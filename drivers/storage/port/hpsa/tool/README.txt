HP Smart Array (CISS) test bench
================================

There is no QEMU model of a Smart Array, so cissemu.c is one: a Smart Array
P420i (PCI 103C:323B, subsystem 103C:3354) served to stock QEMU over
vfio-user (libvfio-user), each logical volume backed by a file.  It speaks
the CISS simple and performant transports with INTx or (-M) MSI, and has a
control socket to inject faults ("drop N", "error N", "hang", "stats").
It is checked against the Linux hpsa driver as well as against hpsa.sys.

Build (needs a built libvfio-user tree):

    LIBVFIO_USER=/path/to/libvfio-user tool/build.sh /path/to/testdir

Linux cross-check (the host kernel's hpsa.ko and scsi_transport_sas.ko in a
static initramfs; writes and reads back the volume with O_DIRECT):

    tool/linux/linux.sh OUT ./cissemu vol.img write [-M|-S]
    tool/linux/linux.sh OUT ./cissemu vol.img check [-M|-S]

ReactOS (environment: HPSA_TEST test dir holding cissemu and key/key.pub,
ROS_BUILD the build dir with bootcd.iso and bootcdregtest.iso, MKLIVEISO the
live-ISO-with-sshd script; the guest is driven over ssh as Administrator):

    reactos/runall.sh  boot the live CD with a blank 2 GB volume, diskpart
                       it, format FAT32, write 200 MB + 51 files with their
                       checksums; reboot and check; power off, check the
                       volume file from the host (mtools), cold start with a
                       new QEMU and cissemu, check again
    reactos/run4.sh    on that volume: a lost completion (LUN reset), failed
                       writes (class driver retries), a controller that stops
                       answering (doorbell reset and recovery); then boots
                       with MSI and with the simple transport only
    reactos/run2.sh    unattended first-stage setup (bootcdregtest.iso) onto
                       a blank volume, then checks the installed files and
                       the installed SYSTEM hive from the host

reactos/ros.sh starts and stops one QEMU + cissemu pair (by PID) and runs
commands in the guest; mon.py and shot.py talk to the QEMU monitor.

The live entry boots with /KDBAUTO=CONTINUE: diskpart sends
IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS to the RAM disk, whose UNIMPLEMENTED
break would otherwise stop the run at the KDBG prompt.
