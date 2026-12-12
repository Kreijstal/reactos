# Experimental Bluetooth audio

The default configuration continues to use FreeBT. To build the alternate
USB transport, radio and A2DP source, use a local LiberNT checkout at
`8f778c83a9ff253ac52645663a17a32b2dfe91cc`. Append the following to the
fork's normal cross-build configuration.

```sh
-DLIBERNT_BLUETOOTH=ON -DLIBERNT_BT_SOURCE_DIR=/absolute/path/to/LiberNT
```

Build `bthusb bthmini btha2dp bluetooth_infs cfgmgr32 bluetoothapis`. Build a fresh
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

Pairing uses a private device-handle notification path between bthmini and
cfgmgr32. It queues up to eight pairing prompts per handle. BluetoothApis
opens the radio's Win32 device link and checks the event payload size before
dispatch. The last listener releases its lock before waiting for notification
callbacks to drain. A failed registration also releases its subscription.
Install all three components from the same build. This path does not provide
general-purpose Configuration Manager notifications.

The classic API configuration retains the fork's GATT stubs. Vendor firmware
is not bundled. Hardware pairing and WaveRT playback have not been verified.
This is a build integration for development.

The external driver code and SBC encoder are GPL-3.0-or-later. Review all
linked library licenses and the user-mode sources before distribution.
