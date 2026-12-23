# Bluetooth

The default build has this stack: the USB transport, the radio and the Classic
and LE profiles. `-DBLUETOOTH=OFF` selects FreeBT instead.

To pair a device, open *Bluetooth Devices* in the control panel, click *Search*,
select the device and click *Pair*.

Run the following command in a configured Ninja build directory.

```sh
ninja -j 5 bthmini hidavrcp hidbth hidbthle btha2dp bthusb bthpan bluetoothapis btprofile roscast bluetooth_infs cfgmgr32 portcls
```

Build a fresh image to install the matching drivers, INF files, APIs and
console client. The A2DP source uses the existing SBC target. Only the
optional drivers use newer DDK declarations. The NT 5.2 API DLL uses
kernel32_vista for synchronization.

To test a radio, first check that it exposes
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

## Roles and limits

These are development implementations. Finding devices and the firmware of the
Intel AX211 were tested on the real radio. Pairing, A2DP, Classic HID and GATT
were tested with simulated peers (Bumble) only. Interoperability with real
devices and simultaneous playback still require testing. Old devices that need a
PIN (before Bluetooth 2.1) cannot be paired yet.

| Profile | Available role | Limits |
|---|---|---|
| VDP | [roscast](../../../base/applications/network/roscast/README.md) projects the desktop to a paired Classic Video Sink over AVDTP. | One sender per radio. H.263 baseline level 10 at 176×144 and up to 5 fps. Close audio to the same peer before starting. |
| A2DP | Classic SBC source with one WaveRT endpoint per paired Audio Sink. Each has separate encoder, RTP and volume state. | To use two sinks, select a different output for each player. Both streams share radio bandwidth. There is no synchronized mirroring. |
| AVRCP | Media keys, volume, track metadata and playback status notifications | Players must publish track changes using the media request. |
| HID and HOGP | Classic HID and LE HID over GATT miniports for HIDClass | Requires a paired device with a supported report descriptor. |
| SPP | Outgoing serial ports resolved from SDP, plus the radio's incoming serial services | Use the returned COM name with a serial application. |
| PAN | PAN user with an NDIS Ethernet adapter for each paired Network Access Point | Connect explicitly. The remote NAP must offer network access. No NAP server. |
| OPP, FTP, PBAP, MAP | OBEX client for file push, folder listings, uploads, downloads, vCards and bMessages | Client only. The remote service must grant access. |
| HFP and HSP | Hands-free service-level connection, call status, answer, hang up and headset button | The USB transport lacks SCO/eSCO voice data. |
| SAP / rSAP | SAP client negotiation, card reader status and disconnect | No SIM APDU forwarding or modem integration. |
| ATT and GATT | Service and characteristic discovery, reads, writes, descriptors, reliable writes and value change events through BluetoothApis | Use an individual service handle for attribute access. |
| CAP and LE Audio | Discover Common Audio, Published Audio Capabilities and Audio Stream Control services. Read exposed capabilities and endpoint states. | No CAP stream setup, LC3 codec or isochronous transport. |
| Auracast | Broadcast assistant control of an external BASS receiver with known broadcast parameters | One subgroup, no periodic advertising sync transfer. Local broadcast transmission and reception require an ISO-capable controller and host support. |
| Mesh | GATT Proxy bearer with segmentation and reassembly | The caller supplies and interprets protected PDUs. Provisioning, key management, network routing and models are outside this client. |

The ASUS AR3012 can use Classic and ordinary BLE. It lacks the isochronous
channels required by [LE Audio](https://www.bluetooth.com/de/media/le-audio/le-audio-faqs/).
The [Broadcast Audio Scan Service](https://www.bluetooth.com/wp-content/uploads/Files/Specification/HTML/BASS_v1.0.1/out/en/index-en.html)
lets an assistant give another receiver the source parameters over GATT.

## Profile client

Run `btprofile` for the argument list. Pair through the radio API first.
Use twelve hex digits or a colon-separated address. Each command targets
one peer. Choose a trusted device and obtain permission before sharing
files, controlling calls, sending messages or contacting a SIM server.
Starting a SIM session can interrupt the phone's own access to the SIM.

```bat
btprofile spp 123456010201
btprofile pan-connect 123456010201
btprofile pan-disconnect 123456010201
btprofile media 123456010202 playing "Title" "Artist" "Album"
btprofile hfp-status 123456010201
btprofile push 123456010201 photo.jpg
btprofile ftp-list 123456010201 / listing.xml
btprofile ftp-get 123456010201 Music/song.wav copy.wav
btprofile pbap 123456010201 telecom/pb.vcf contacts.vcf
btprofile map-list 123456010201 inbox messages.xml
btprofile le-list
btprofile le-info 123456010201
btprofile le-read 123456010201 180f 2a19
btprofile le-watch 123456010201 180d 2a37
btprofile mesh-receive 123456010201
```

`le-watch` and `mesh-receive` wait up to 20 seconds for one value or
complete PDU, then restore the previous subscription. For a writable
characteristic use `btprofile le-write ADDRESS SERVICE_UUID16 CHAR_UUID16 HEX`
with 1 to 512 bytes as hex pairs. A write without response must fit a
single ATT command. It provides no confirmation from the peer.
`pan-connect`
queues a request. Check the link and DHCP result using `ipconfig`.
Use an unused local file name for downloads.

For an external broadcast receiver, supply the broadcaster address,
address type, advertising SID and broadcast ID. Read the source ID
assigned by the receiver using `le-info`. Stop synchronization and check
the receive state before removing the source. All IDs are hexadecimal.

```bat
btprofile auracast-add 123456010201 112233445566 public 3 a1b2c3
btprofile le-info 123456010201
btprofile auracast-stop 123456010201 01
btprofile auracast-remove 123456010201 01
```

## Profile tests

Run the host checks with a native compiler that supports AddressSanitizer
and UndefinedBehaviorSanitizer. These cover the packet encoders and
parsers, simulated responses, malformed inputs, interleaved SBC state and
AR3012 firmware loader. They use no radio.

```sh
sh drivers/bluetooth/tests/run-profiles.sh
```

Cross-compile the guest test separately from the repository root.

```sh
PF=$(mktemp -d)
x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror drivers/bluetooth/tests/dual_audio.c -o "$PF/dual_audio.exe" -lwinmm
```

In the guest, pair two SBC sinks, wait for both audio devices to start,
and substitute their addresses below. This explicit test requests half
a second of quiet audio from each device. Set a comfortable volume first.

```bat
dual_audio.exe 123456010201 123456010202
```

Check for 500 Hz on the first sink and 375 Hz on the second. The program
checks the waveOut completion flags and resets and closes both handles.
To verify transport, inspect the receivers or decode separate captures
of each stream. Check that unplugging the radio retires both outputs.
For automated checks, concatenate just the SBC frames at each receiver
for one run, stripping RTP and A2DP headers. Run the following command
on the host with Python 3 and FFmpeg. It checks duration and tone
separation independently for each stream.

```sh
python3 drivers/bluetooth/tests/verify_dual_audio.py first.sbc second.sbc
```

### LE integration checks

Use an emulated or dedicated test peripheral. Pair it before testing.
Start `btprofile le-info` as soon as the address appears in `le-list`.
Discovery should work while the service interfaces are still starting.

* With a readable and notifiable Battery Level characteristic, check
  `le-read` and `le-watch` against two different values. Inspect the
  Client Characteristic Configuration descriptor before and after the
  event. It should return to its original value.
* With ATT MTU 23, a 21-byte BASS Add Source uses Prepare Write at offsets
  0 and 18 followed by Execute Write. Check the reconstructed value at
  the receiver. A 512-byte test value on an ordinary writable test
  characteristic should take 29 Prepare Writes and one Execute Write.
  Oversized values, odd hex digit counts and writes to a read-only
  attribute should produce no ATT write.
* For a 22-byte Proxy network PDU at that MTU, check for the first 19
  bytes after header `40` and the last three after header `c0`.
* Disconnect the radio with the PAN link active. Check that the adapter,
  both audio sinks and the LE device disappear from the active lists.

## Intel firmware

The AX210 and AX211 (USB 8087:0032 and 8087:0033) start in a bootloader. BTHUSB
loads `ibt-*.sfi` and `ibt-*.ddc` from `%SystemRoot%\System32\drivers\intel`.
The configure step downloads the files from linux-firmware and checks their
SHA-256 hashes, see `boot/bootdata/packages/CMakeLists.txt`. The AX210 is untested.

## Atheros AR3012 firmware

For an AR3012 such as the ASUS X550DP radio (USB 13d3:3362), configure with
`-DAR3012_FIRMWARE_DIR=/path/to/ar3k`. The directory is the
[ar3k directory in linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware/-/tree/main/ar3k)
with uncompressed DFU files. Both LiveCD and BootCD use the supplied files.
On an installed system, put them in `%SystemRoot%\System32\drivers\ar3k`.
The build never fetches this firmware. Check the upstream redistribution terms
before sharing an image.

On USB revisions 0000 and 0001, BTHUSB reads the ROM version and reference
clock before starting HCI. For example, ROM `0x01020201` at 40 MHz uses
`AthrBT_0x01020201.dfu` and `ramps_0x01020201_40.dfu`. The clock suffixes
`26`, `40` and `19` correspond to 26, 40 and 19.2 MHz. The driver logs
the ROM, build, clock index and state with the `BTHUSB: AR3012` prefix.
Missing or mismatched files leave the existing firmware untouched. A failed
transfer stops startup on that instance. After a successful upload, the
controller disconnects and returns as a normal HCI device.

Run the host test from the repository root with

```sh
cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined \
    drivers/bluetooth/bthusb/test_ar3012.c -o /tmp/test_ar3012
/tmp/test_ar3012
```

## Source and licensing

The driver and support code comes from [LiberNT 8f778c83](https://github.com/LiberNT/LiberNT/tree/8f778c83a9ff253ac52645663a17a32b2dfe91cc).
The fork integrates the notification and lifetime changes directly in
`bthmini/conn.c` and `dll/win32/bluetoothapis/classic/main.c`. The driver
uses the existing ReactOS AES and CMAC implementations. The new P-256
implementation is compiled only for this stack. The Realtek helper loads
firmware from the target system. Bluetooth requires no source download.

The imported drivers and SBC encoder are GPL-3.0-or-later. Review all
linked library licenses and the user-mode sources before distribution.
