# roscast

Project the primary ReactOS desktop to one selected receiver or open a
receiver window for one selected source. Start from the interactive
desktop. No background service starts automatically. The sender captures
visible windows and optionally desktop audio. Use trusted peers on a trusted
network. The default Wi-Fi Display stream is unencrypted.

## Build

Enable the required CMake options in the build tree. `-DBLUETOOTH=ON`
selects the experimental Bluetooth stack and includes the VDP source.
`-DMIRACAST=ON` enables Wi-Fi Display independently. Its initial default
follows the Bluetooth setting. Set both explicitly when reconfiguring an
existing build. With both off the executable is omitted.

For both transports, run the following in a configured build directory.

```sh
ninja -j 5 roscast bthmini mmdevapi afd tcpip
```

Use a fresh image with the matching Bluetooth drivers and APIs. For
Miracast alone, build `ninja -j 5 roscast mmdevapi afd tcpip`. The executable
installs in `System32`. Boot with the matching network drivers and MMDevice
library to pick up UDP burst handling and shared audio capture.

## Bluetooth Video Distribution Profile

```bat
roscast vdp 123456010204 30
```

Replace the example with the 12 hexadecimal digits of an already paired
Classic Video Sink address. Session duration defaults to 60 seconds and
accepts 1 through 3600.
Ctrl+C ends projection early.

The radio publishes a Video Source record during the session. It queries
the remote Video Sink service (0x1304), negotiates H.263 baseline level 10
over AVDTP and sends RTP on the encrypted media channel. The encoder
sends independent 176×144 intra pictures at up to five frames per second.
This is a low-bandwidth preview. The radio supports one video sender and
rejects an existing AVDTP connection to that same peer. An audio-only
headset cannot receive video.

## Wi-Fi Display over an existing LAN

For example, the sender has IPv4 address `192.0.2.9` and the receiving
computer is named `Studio` at `192.0.2.10`. Start the receiver first.

```bat
roscast receive 192.0.2.9 90 --audio
```

The receiver waits up to 30 seconds for the selected source to connect.
While waiting, it answers DNS-SD queries from that address. On the sender,
list available displays, then select one.

```bat
roscast discover
roscast miracast Studio 60 --audio
```

Passing a name triggers a new three-second search for
`_display._tcp.local`. Duplicate names require an explicit address.
Discovery uses the responder's source address and requires matching PTR
and SRV records for TCP 7250 in one answer. A subnet broadcast query also
reaches roscast listeners where multicast membership is unavailable.
For a known IP, `roscast miracast 192.0.2.10 60 --audio` skips discovery.
Infrastructure signaling uses Source Ready without a PIN or DTLS.

### Wi-Fi Direct

The [AR9485 backend](../../../../drivers/network/dd/ar9485/p2p/README.md)
supports one peer at a time on 2.4 GHz. Enable `MIRACAST` and supply
`AR9485_WPA_SOURCE` when building the image. Other compatible Windows
wpa_supplicant control pipes can still be used by replacing `ar9485` with
their interface name for group commands.

Start from the local console or a wired connection. Disconnect the AR9485
from its access point first. As administrator, take control of this idle
radio and look for Wi-Fi Display receivers.

```bat
roscast direct-start ar9485
roscast direct-find ar9485
roscast direct-connect ar9485 02:aa:bb:cc:dd:22
```

Replace the example MAC with the receiver's P2P device address. Confirm
push-button pairing on that receiver. The source joins an existing group
or negotiates ownership with the peer.

On a ReactOS receiver, run `roscast direct-start ar9485` first. Use
`roscast direct-listen ar9485 02:aa:bb:cc:dd:11` to accept a push-button
request from the selected source within 60 seconds. Alternatively, create
an autonomous receiver group and open a two-minute pairing window while
the intended peer is present.

```bat
roscast direct-sink ar9485
roscast direct-pair ar9485
```

Use `direct-create` instead of `direct-sink` for an autonomous source group.
The owner and client normally get `192.168.49.1` and `192.168.49.2`
respectively when using the supplied configuration. Check `ipconfig` on
both peers. Ownership is independent of which peer supplies the video.

For a receiver that owns the group, start the source first. Then start
the receiver with the source's IP. Use the actual addresses of the group.

```bat
roscast wfd 192.168.49.1 60 --audio
roscast receive-wfd 192.168.49.2 90 --audio
```

After streaming, remove the group and return the radio to station mode.
Use the group name printed at creation if it differs from `ar9485`.

```bat
roscast direct-remove ar9485 ar9485
roscast direct-stop ar9485
```

### Media and content protection

The source binds TCP 7236 on the selected interface and accepts RTSP only
from the chosen peer. The receiver must support H.264 Constrained Baseline,
CEA 640×480p60 and a unicast UDP RTP port of at least 1024. The sender
scales the screen to fit, uses the [minih264 encoder](../../../../sdk/lib/3rdparty/minih264/README.md)
and packages the video as MPEG-2 TS over RTP. Slow captures can skip
display periods. RTSP supports pause, resume, keyframe requests,
keepalive and teardown. The receiver uses UDP 18546, reorders short
packet bursts and requests keyframes after loss. It displays the baseline
stream with [h264bsd](../../../../sdk/lib/3rdparty/h264bsd/README.md).
Input forwarding, higher resolutions and additional codecs are unsupported.

Audio is opt-in. Use `--audio` on both ends for 48 kHz stereo 16-bit LPCM.
The source captures shared-mode WASAPI output on the default multimedia
endpoint for the current logon. Exclusive streams, unrelated audio APIs and
the microphone are outside this capture path. The receiver uses waveOut.
Omit the flag on both ends for video only.

`--hdcp` requires a build with system-only DLL search support and a
provisioned system provider at
`%SystemRoot%\System32\roscast_hdcp.dll` exporting `RoscastGetHdcpV1`.
The [provider contract](hdcp.h) covers the separate HDCP TCP connection,
authentication, protected packetization, key renewal and protected
presentation. The receiver advertises HDCP 2.1 only with a provider
listener. The sender checks that capability before SETUP. Missing support
or authentication failure stops projection. This tree ships no licensed
implementation, device keys or facility to capture protected windows.

## Validation

From the repository root, run the host checks with a C11 compiler,
AddressSanitizer, UndefinedBehaviorSanitizer, FFmpeg and ffprobe.

```sh
sh base/applications/network/roscast/run-tests.sh
```

For a loopback integration test, use QEMU user networking with
`hostfwd=tcp:127.0.0.1:29764-:7236` and the default guest subnet. Start
the Python 3 receiver on the host first, then run the corresponding guest
command. The connected-mode test waits two seconds for the guest to open
its listener. The test checks packet sequence, teardown, decoded frame
count and dimensions. It deletes the temporary capture on exit.

| Host command from this directory | ReactOS guest command |
|---|---|
| `python3 -B test_receiver.py` | `roscast miracast 10.0.2.2 17` |
| `python3 -B test_receiver.py --receiver-stop` | `roscast miracast 10.0.2.2 8` |
| `python3 -B test_receiver.py --connected` | `roscast wfd 10.0.2.2 3` |
| `python3 -B test_receiver.py --audio` | `roscast miracast 10.0.2.2 6 --audio` |

Build the local supplicant fixture in this directory and run the resulting
program in a Windows or ReactOS test environment. It uses private named
pipes and checks commands, event filtering, refusal and cleanup.

```sh
x86_64-w64-mingw32-gcc -Wall -Wextra -Werror -O2 direct.c test_direct.c -o test_direct.exe
```

With `-DENABLE_ROSTESTS=ON`, build `ws2_32_apitest` and run
`ws2_32_apitest.exe udpburst` in the guest to verify reception after
filling and draining a UDP socket.

For Bluetooth, use a paired test Video Sink. Verify that a sink offering
only audio or unsupported codecs receives no media. With a compatible
sink, check the H.263 picture start flag on the first RTP fragment, a
single 90 kHz timestamp per picture and a marker on its last fragment.
Repeat after disconnecting to check session cleanup.

## References

* [Bluetooth SIG Video Distribution Profile 1.1](https://www.bluetooth.com/specifications/specs/video-distribution-profile-1-1/)
* [H.263 RTP payload format](https://www.rfc-editor.org/rfc/rfc2429)
* [Microsoft Miracast over Infrastructure protocol](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-mice/940d808c-97f8-418e-a8a9-c471dc0d21bb)
* [Wi-Fi Direct commands](https://android.googlesource.com/platform/external/wpa_supplicant_8/+/refs/heads/main/wpa_supplicant/README-P2P)
* [DCP HDCP specifications](https://www.digital-cp.com/hdcp-specifications)
