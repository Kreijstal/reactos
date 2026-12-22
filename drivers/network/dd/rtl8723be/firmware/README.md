# rtl8723befw_36.bin, rtl8723befw.bin

Firmware for the Realtek RTL8723BE (802.11n PCIe Wi-Fi with Bluetooth),
downloaded by the rtlwifi rtl8723be driver into the chip's 8051 at every
power-on (rtl8723_download_fw).  Without it the MAC never starts: the
firmware does rate adaptation, the Bluetooth coexistence mailbox, the
reserved-page/keep-alive work and power save.

- Source: linux-firmware, `rtlwifi/rtl8723befw_36.bin` and
  `rtlwifi/rtl8723befw.bin` (https://gitlab.com/kernel-firmware/linux-firmware),
  commit `dcf330c88b44b9ab3748323a03e4cbb4501843ec` (2026-12-08)
- rtl8723befw_36.bin: version 36.0, 31762 bytes,
  SHA-256 `adba42ade555a5e4383373b76706443f27bf0f006fbc296a640c7155192febf2`
  (WHENCE: "Update to version 36 - Sent by Realtek"); what Linux loads
  (rtl8723be_init_sw_vars)
- rtl8723befw.bin: version 15.17, 30746 bytes,
  SHA-256 `1bfa6d0910e072ed26d793ccf27889ebd774851be95d2d2543fd8de7cf31b969`;
  rtl8723be's `alt_fw_name`, taken when the first one is missing
- Licence: redistributable in unmodified binary form, see
  `LICENCE.rtlwifi_firmware.txt` (linux-firmware WHENCE, driver rtl8723be:
  "Licence: Redistributable. See LICENCE.rtlwifi_firmware.txt for
  details."; the same licence file rtw88's firmware ships with)

Both files are shipped unmodified and installed as
`%SystemRoot%\System32\drivers\rtl8723befw_36.bin` and
`%SystemRoot%\System32\drivers\rtl8723befw.bin`, where
`drivers/network/dd/rtl8723be/firmware.c` reads them.  The host test
(`tool/host/build-and-run.sh`) downloads the first into the RTL8723BE model
and checks that the 8051's RAM ends up holding exactly the image after its
32-byte header.

To update: replace the files with newer linux-firmware copies, update the
versions, commit and hashes above, and run the host test.
