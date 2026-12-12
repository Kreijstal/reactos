# Experimental Bluetooth audio

The default configuration continues to use FreeBT. To build the alternate
USB transport, radio and A2DP source, use a local LiberNT checkout at
`8f778c83a9ff253ac52645663a17a32b2dfe91cc`. Append the following to the
fork's normal cross-build configuration.

```sh
-DLIBERNT_BLUETOOTH=ON -DLIBERNT_BT_SOURCE_DIR=/absolute/path/to/LiberNT
```

Build `bthusb bthmini btha2dp bluetooth_infs bluetoothapis`. Build a fresh
image to install the replacement USB radio binding and the audio sink
profile INF. The A2DP source uses the existing SBC target. Only the optional
drivers use newer DDK declarations. The NT 5.2 API DLL uses kernel32_vista
for synchronization.

The alternative stack changes which driver handles USB Bluetooth radios.
Use a test system. First check that a supported radio exposes
`MS_BTHX_BTHMINI` and that the radio is discoverable via the classic API.
With an already paired sink, check the Audio Sink service PDO
(`BTHENUM\\{0000110b-0000-1000-8000-00805f9b34fb}`), endpoint creation,
render start/stop and radio removal.

New pairing requires Configuration Manager device notifications. The fork
lacks working CM_Register_Notification support, so registration can return
ERROR_CALL_NOT_IMPLEMENTED. The classic API configuration keeps the fork's
GATT stubs. Vendor firmware is not bundled. Hardware operation and WaveRT
playback have not been verified. This is a build integration for development.

The external driver code and SBC encoder are GPL-3.0-or-later. Review all
linked library licenses and the user-mode sources before distribution.
