# bnx2x-e2-7.13.21.0.fw

Firmware for the storm processors (XSTORM, TSTORM, USTORM, CSTORM) of the
Broadcom/QLogic E2 and E3 chips (BCM57712, BCM57800, BCM57810, BCM57811,
BCM57840), together with the init tables that set up the chip's blocks.
The driver writes the tables and the storm code into the chip when it loads
the first function after a reset. Without it the chip does nothing: the
storms run the fast path (the Rx/Tx rings, the ramrods of the slow path).

- Source: linux-firmware, `bnx2x/bnx2x-e2-7.13.21.0.fw`
  (https://gitlab.com/kernel-firmware/linux-firmware), commit
  `b50f6f2c307df1b7338fae0122ba8fc37df819e7`
- Version: 7.13.21.0, the version Linux bnx2x 6.12 asks for
  (`BCM_5710_FW_*_VERSION` in `bnx2x.h`)
- Size: 323416 bytes
- SHA-256: `7ee27cf191ddbca40da2db7469471889a7a9f4831addcad010762fee74019498`
- Licence: redistributable, see `LICENCE.bnx2x` (linux-firmware WHENCE:
  "License: Redistributable. See LICENCE.bnx2x for details.")

The file is shipped unmodified and installed as
`%SystemRoot%\System32\drivers\bnx2x-e2-7.13.21.0.fw`, where
`drivers/network/dd/bnx2x/main.c` reads it. `hw_init.c` checks its sections
and its version before using it.

To update: replace the file with a newer linux-firmware copy whose interface
(`linux/bnx2x_hsi.h`) matches the vendored headers, update the name in
`nic.h`, `netbnx2x.inf` and `CMakeLists.txt`, and the version, commit and hash
above.
