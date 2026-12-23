# rtw8821c_fw.bin, rtw8814a_fw.bin

Firmware for the Realtek RTL8821C (RTL8821CE/CU/CS, RTL8811CU) and
RTL8814A (RTL8814AE/AU) Wi-Fi MACs, loaded by the rtw88 driver into the
chip's DMEM/IMEM/EMEM at power-on.  Without it the chip does nothing: these
chips run their MAC sublayer management, rate adaptation and power
tracking in this firmware.

## rtw8821c_fw.bin

- Source: linux-firmware, `rtw88/rtw8821c_fw.bin`
  (https://gitlab.com/kernel-firmware/linux-firmware), commit
  `dcf330c88b44b9ab3748323a03e4cbb4501843ec` (2026-12-08)
- Version: 24.11.0, H2C interface version 12
- Size: 139472 bytes
- SHA-256: `2ef409bc418549fcf294061dd0cae1fc22fd9da79b60524950b25de18732f3f0`

## rtw8814a_fw.bin

- Source: linux-firmware, `rtw88/rtw8814a_fw.bin`
  (https://gitlab.com/kernel-firmware/linux-firmware), commit
  `b50f6f2c307df1b7338fae0122ba8fc37df819e7` (2026-12-22)
- Version: 33.6.0, H2C interface version 6
- Size: 68320 bytes
- SHA-256: `aa6bf9d62b2d2d8a37254fd6d917ba2839888cdedc21850d4481874cb1d3d7cb`

## Licence

Both are redistributable in unmodified binary form, see
`LICENCE.rtlwifi_firmware.txt` (linux-firmware WHENCE, rtw88 section:
"Licence: Redistributable. See LICENCE.rtlwifi_firmware.txt for details.").

## Use

The files are shipped unmodified and installed as
`%SystemRoot%\System32\drivers\rtw8821c_fw.bin` and `...\rtw8814a_fw.bin`,
where `drivers/network/dd/rtw88/firmware.c` reads the one for the chip
the adapter's USB ID names.  The host test (`tool/host/build-and-run.sh`)
downloads each into its chip model and checks that DMEM, IMEM and EMEM end
up holding exactly its sections.

To update: replace a file with a newer linux-firmware copy, update its
version, commit and hash above, and run the host test.
