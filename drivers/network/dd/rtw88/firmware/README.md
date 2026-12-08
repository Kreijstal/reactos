# rtw8821c_fw.bin

Firmware for the Realtek RTL8821C (RTL8821CE/CU/CS, RTL8811CU) Wi-Fi MAC,
loaded by the rtw88 driver into the chip's DMEM/IMEM/EMEM at power-on.
Without it the chip does nothing: the 8821C runs its MAC sublayer
management, rate adaptation and power tracking in this firmware.

- Source: linux-firmware, `rtw88/rtw8821c_fw.bin`
  (https://gitlab.com/kernel-firmware/linux-firmware), commit
  `dcf330c88b44b9ab3748323a03e4cbb4501843ec` (2026-12-08)
- Version: 24.11.0, H2C interface version 12
- Size: 139472 bytes
- SHA-256: `2ef409bc418549fcf294061dd0cae1fc22fd9da79b60524950b25de18732f3f0`
- Licence: redistributable in unmodified binary form, see
  `LICENCE.rtlwifi_firmware.txt` (linux-firmware WHENCE: "Licence:
  Redistributable. See LICENCE.rtlwifi_firmware.txt for details.")

The file is shipped unmodified and installed as
`%SystemRoot%\System32\drivers\rtw8821c_fw.bin`, where
`drivers/network/dd/rtw88/firmware.c` reads it.  The host test
(`tool/host/build-and-run.sh`) downloads it into the RTL8821CU model and
checks that DMEM, IMEM and EMEM end up holding exactly its sections.

To update: replace the file with a newer linux-firmware copy, update the
version, commit and hash above, and run the host test.
