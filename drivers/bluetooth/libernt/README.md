# Experimental Bluetooth audio

The default configuration continues to use FreeBT. To build the alternate
USB transport, radio and A2DP source, enable the option below in the
fork's normal cross-build configuration.

```sh
-DLIBERNT_BLUETOOTH=ON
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

## Source and licensing

The driver and support code comes from [LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc).
The fork integrates the notification and lifetime changes directly in
`bthmini/conn.c` and `dll/win32/bluetoothapis/classic/main.c`. The driver
uses the existing ReactOS AES and CMAC implementations. The new P-256
implementation is compiled only for this stack. The Realtek helper loads
firmware from the target system. Bluetooth requires no source download.

The imported drivers and SBC encoder are GPL-3.0-or-later. Review all
linked library licenses and the user-mode sources before distribution.
