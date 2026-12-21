# AR9485 Wi-Fi Direct

This is an experimental, single-radio backend for the ASUS X550DP's
AR9485 (PCI `168c:0032`). The normal station driver continues to own the
radio until an administrator explicitly starts Direct while the station
is disconnected. Keep an Ethernet or local console session for testing.
The AR9287 remains station-only.

## Build

Start with a configured amd64 ReactOS build on a Unix host with a MinGW-w64
cross compiler, GNU make, patch, tar and sha256sum. Supply the official
[wpa_supplicant 2.12.2 release](https://w1.fi/releases/wpa_supplicant-2.12.2.tar.gz)
as a local file. The build verifies the pinned SHA-256 digest and applies
`windows.patch` in a temporary directory. Normal builds stay offline and
omit the helper when `AR9485_WPA_SOURCE` is empty.

From the repository root, set `B` to the build directory and `WPA` to
the absolute path of the archive.

```sh
cmake -S . -B "$B" -DMIRACAST=ON -DAR9485_LAB=OFF -DAR9485_WPA_SOURCE="$WPA"
JOBS=8 ninja -C "$B" -j 5 ar9485 ar9485_wpa roscast
```

The image manifests place `ar9485.sys` in `System32\\drivers` and
`ar9485wpa.exe`, `ar9485wpa.txt`, `ar9485.conf` and `roscast.exe` in
`System32`. The usual image build includes those files. Use the matching
miniport and helper together. The AR9485 bring-up lab is optional.

## Operation

Follow the [roscast pairing and streaming instructions](../../../../../base/applications/network/roscast/README.md#wi-fi-direct).
On a system with the new driver loaded, start from an administrator shell.

```bat
roscast direct-start ar9485
roscast direct-find ar9485
```

The source selects an available Wi-Fi Display receiver by P2P device
address. `direct-connect` requests push-button pairing. On a receiver
use `direct-listen` for one selected source, or `direct-sink` followed by
`direct-pair` to open pairing for an autonomous group. Only open that
window with the intended peer present. Group creation can complete before
a peer pairs. Wait for authorization and check `ipconfig` on both peers.

The supplied configuration uses owner address `192.168.49.1/24` and
reserves `192.168.49.2` for the one peer. The client accepts private /24
addresses through P2P IP Address Allocation. A client of a different owner
that omits this facility relies on the operating system's DHCP client.
An owner also handles DHCP discovery, request and renewal for the authorized
peer through the radio's protected data path. It opens no DHCP socket.
No gateway, DNS server, forwarding or Internet sharing is configured.
Address assignment requires a unique interface MAC and a free subnet.
Use a free range if this network overlaps another active interface.

```bat
roscast direct-remove ar9485 ar9485
roscast direct-stop ar9485
```

Stopping releases the radio for station use. Station reconnection is up
to the existing WLAN manager. The helper does not save group credentials.

## Architecture and limits

* The miniport's chip worker handles tuning, software beacon timing, RX,
  TX completions and the hardware key cache. A single admin control file
  owns the radio. Cleanup clears the keys and restores station operation.
* The private control device `\\\\.\\AR9485Direct` serves the bundled driver
  backend for wpa_supplicant. The upstream P2P, WPS and WPA2 state machines
  perform negotiation and pairing. This does not implement a general
  Windows Wi-Fi Direct API for arbitrary applications.
* Direct uses one channel in 1–11, one peer and a conservative 6 Mbit/s
  OFDM rate. There is no concurrent connection to an access point, channel
  switching during streaming, client power-save buffering or rate control.
  Group membership alone says nothing about display codec compatibility.
* There is no physical AR9485 in the VM. On the ASUS, verify discovery
  with a real receiver, both roles, an IP exchange, video and audio,
  teardown and station reconnection. These remain hardware checks.

## Focused tests

With Wine available, use a temporary build directory for the two-peer
test executable. Both commands run from the repository root.

```sh
P=drivers/network/dd/ar9485/p2p
BUILD_RADIO_TEST=1 JOBS=8 sh "$P/build-supplicant.sh" "$WPA" "$OUT"
sh "$P/run-tests.sh" "$OUT" "$B/base/applications/network/roscast/roscast.exe"
```

The host tests exercise the miniport's actual frame and DHCP helpers
under AddressSanitizer and UndefinedBehaviorSanitizer. The Windows tests
use the real named-pipe client and two supplicant processes. The test
transport exchanges management and EAPOL frames through local mailslots
and checks key installation, authorization, address selection, the DHCP
offer and group removal. It does not retune a radio, program the hardware
key cache, change host IP addresses or transmit over the air.

To repeat in an amd64 ReactOS guest, compile `test_pair.c` as a Windows
console program, then put it next to `test-radio.exe`, `ar9485.conf` and
`roscast.exe` and run `test_pair.exe`. The test radio is never added to
the ReactOS image.
