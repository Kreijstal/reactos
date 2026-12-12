# KDNET Ethernet transport

This boot-time AMD64 transport debugs over Ethernet without NDIS. FreeLoader
selects it as `kdnet.dll` with `DEBUGPORT=NET`.

As on Windows, `kdnet.dll` is only the generic half (ARP, IPv4/UDP, the KDNET
crypto and the KD session). The adapter is driven by a KDNET extensibility
module that implements Microsoft's extensibility interface
(`sdk/include/reactos/kdnetextensibility.h`, the Windows 11 22H2+ revision:
15 exports, 33 imports):

| Module           | Hardware                                             |
|------------------|------------------------------------------------------|
| `kd_02_10ec.dll` | Realtek RTL8168/8111 (`10ec:8168`, `8161`, `8162`)   |
| `kd_02_8086.dll` | Intel e1000/e1000e family (QEMU `e1000`, `e1000e`)   |
| `kdstub.dll`     | fallback; reports `STATUS_NOT_IMPLEMENTED`           |

`kdnet.dll` imports `KdInitializeLibrary` from `kdstub.dll`. When the kernel
debug DLL is `kdnet.dll`, FreeLoader finds the debug NIC, loads
`kd_<PCI base class>_<PCI vendor>.dll` under the name `kdstub.dll`, and records
the device in `LOADER_PARAMETER_EXTENSION::KdDebugDevice`, the way winload
does. The device is `/BUSPARAMS=bus.device.function` if given, otherwise the
first network controller (PCI class 02) for which a module exists. Without a
module, `kdstub.dll` itself is loaded and the transport reports that there is
no usable adapter.

The interface is binary-compatible both ways: Microsoft's in-box modules of
Windows 11 22H2 and later load on ReactOS, and these modules load on Windows.
(Windows 10 modules expect the older 13/30 revision of the tables and refuse
this one, as they would refuse Windows 11's `kdnet.dll`.) The modules have
exactly one export and no imports; everything reaches the hardware through
the import table `kdnet.dll` supplies. ReactOS modules additionally answer two
private `KdDeviceControl` requests (`sdk/include/reactos/kdnetrosctl.h`) that
feed the NIC harvest and `KdNetShareRingStats`.

Build ReactOS with the WinKD debugger core. The built-in KDBG core consumes
state-change packets locally and cannot drive a remote KDNET session:

```text
cmake -S . -B build-kdnet -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
  -DARCH=amd64 -DCMAKE_BUILD_TYPE=Debug \
  -D_WINKD_=TRUE -DKDBG=FALSE
cmake --build build-kdnet --target kdnet ntoskrnl
```

## Combined KDBG and WinKD boot CD

`KDBG` and `_WINKD_` may both be enabled in one AMD64 CMake configuration.
This does not put the two debugger cores in the same kernel image. Instead,
CMake builds and packages two kernels in one boot CD:

- `ntkrnlmp.exe` contains the WinKD core used by serial WinKD and KDNET;
- `ntkrnlk.exe` contains the integrated KDBG core used by screen and file
  logging.

Configure and build the combined NT 10 boot CD with:

```text
cmake -S . -B build-nt10-debug -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=toolchain-gcc.cmake \
  -DARCH=amd64 -DCMAKE_BUILD_TYPE=Debug \
  -DREACTOS_TARGET_NT=0x0A00 \
  -DKDBG=TRUE -D_WINKD_=TRUE
cmake --build build-nt10-debug --target bootcd
```

The resulting `build-nt10-debug/bootcd.iso` contains both kernels and
`kdnet.dll`. Its generated `freeldr.ini` provides local KDBG screen and file
entries that select `ntkrnlk.exe`, plus hardware and QEMU KDNET entries that
use the default WinKD kernel. No additional "dual debug" CMake option is
required.

The hardware KDNET entry can be customized at configure time:

```text
-DKDNET_BOOT_HOST_IP=192.168.250.1
-DKDNET_BOOT_TARGET_IP=192.168.250.2
-DKDNET_BOOT_PORT=50000
-DKDNET_BOOT_KEY=1.2.3.4
```

These values affect the generated boot menu; they do not add DHCP. KDNET still
uses the configured static addresses.

The boot-CD packaging rules also put `kdnet.dll` in the AMD64 setup source and
list it for installation into `system32`.

The initial implementation deliberately uses static IPv4 and polling. A
typical direct-link configuration is:

```text
/DEBUG /DEBUGPORT=NET /HOSTIP=192.168.250.1 /TARGETIP=192.168.250.2 /PORT=50000 /KEY=1.2.3.4
```

Configure the debugger host's Ethernet interface as `192.168.250.1/24` and
start the KDNET consumer. As on Windows, the debugger does not have to be
running when the target boots: the transport comes up with the adapter, and
the debugger can attach at any later time. For Radare2:

```text
r2 -d winkd://192.168.250.2:50000:1.2.3.4
```

The target resolves the host MAC with ARP. `HOSTMAC=xx-xx-xx-xx-xx-xx` can be
supplied to bypass ARP.

### Buffered DbgPrint mode

The default hardware KDNET entries add `/KDBUFFERED`. In this mode, ordinary
`DbgPrint` output is appended to the kernel's standard 32 KiB circular buffer
without sending a synchronous KD debug-I/O packet for every call. KDNET stays
fully attached: exceptions, assertions, prompts, break-ins, register and memory
requests, and state changes continue to work normally.

The buffered hardware entries retain `/SOS`, so driver-loading progress remains
visible on the target screen while ordinary `DbgPrint` traffic is collected in
the kernel buffer. Do not combine `/SOS` with `/NOGUIBOOT`: ReactOS disables
boot-video display strings when `/NOGUIBOOT` is present, which defeats the
on-screen progress needed to distinguish a slow boot from a hard hang. The
file-log entry remains headless because it is intended for unattended capture.

At every debugger stop, `scripts/roskd_cli.py` saves both the chronological log
as `dbgprint.log` and the underlying ring as `dbgprint-ring.bin` in the harvest
directory. The interactive `dmesg [PATH]` command can display or save the same
buffer. Select the explicit `hardware Ethernet KDNET (verbose harvest)` entry
when live, line-by-line `DbgPrint` streaming is required instead.

The transport mirrors its initialization and protocol diagnostics to the boot
screen and to plaintext UDP port 50001. This diagnostic stream is independent
of KDNET authentication and the inner KD session, so handshake failures remain
observable. It intentionally contains status and packet metadata, but never the
pre-shared key or derived session keys. A host can capture both channels with:

```text
tcpdump -ni <interface> -A 'udp port 50001'
tcpdump -ni <interface> -w kdnet.pcap 'udp port 50000 or udp port 50001 or arp'
```

A warm restart from another operating system does not reset the RTL8168's
PHY, so whatever its driver left there (power-down, a wake-on-LAN
advertisement, auto-negotiation disabled) is still in effect when KDNET
starts. `kd_02_10ec.dll` therefore records the PHY registers as it found
them (`RTL8168 PHY as found: ...` in the trace, the `phy*` values in the NIC
harvest), resets the PHY, restarts auto-negotiation advertising every mode, and
waits up to six seconds for the link before the transport starts.

## Early-boot harvesting

Add `/KDNET-HARVEST=ALL` to a NET-debug boot entry to enable bounded,
read-only diagnostic snapshots. The generated dual-debug boot menu enables it
for the explicitly verbose hardware entry and the QEMU KDNET entry; the default
hardware and one-CPU entries keep automatic harvesting disabled. Automatic
snapshots cover the loader memory map and loaded images during phase 0, then the
selected debug NIC and the reachable PCI topology during phase 1. PCI records
include class codes, BARs, interrupt routing, bridge topology, and enough
information to identify UHCI/OHCI/EHCI/xHCI controllers before the PnP manager
starts them.

The same option enables a plaintext, read-only request channel on UDP 50001.
It deliberately does not provide arbitrary memory writes or register writes;
those remain behind the authenticated inner KD protocol. Supported commands
are `PING`, `HELP`, `STATUS`, `NIC`, `PCI`, `USB`, `LOADER`, and `ALL`.
The host helper binds the diagnostic port before boot, records automatic and
transport diagnostics immediately, retries commands for up to five minutes by
default, and waits for explicit begin/end records:

```text
python3 scripts/kdnet_harvest.py USB STATUS \
  --output asus-kdnet-harvest.log
```

For a hardware session, keep the same socket open after the requested snapshot
so later boot diagnostics cannot fall into a listener gap:

```text
python3 scripts/kdnet_harvest.py ALL --listen-seconds 3600 \
  --output asus-kdnet-harvest.log
```

`--listen-only` records indefinitely (or for `--listen-seconds`) without
sending a request. This is useful when only automatic phase snapshots are
wanted. Every received datagram is written immediately; a partial or timed-out
command therefore does not discard the diagnostics already harvested.

`USB` filters the PCI snapshot to USB-class controllers and is a distinct
`/KDNET-HARVEST` option; `ALL` runs both the full PCI walk and this searchable
USB-only summary. `PCI` includes every
reachable function and discovers secondary buses through PCI bridges. While
the debugger has the other CPUs frozen on x86/x64, these commands use read-only
PCI configuration mechanism 1 directly. They therefore work at the initial KD
break even when the HAL's PCI bus handlers are not initialized yet. Records
report both the number of matching functions and the total functions found.
While the PnP manager starts devices, the independent `/PNP-HARVEST` option
enables high-volume `PNPHARVEST` records containing the devnode state, complete
device stack, raw and translated resources, IRP target driver, pending wait,
and completion status. The generated menu combines it with the explicitly
verbose entries only. Boot-driver entry failures include their exact status
and image entry point as `DRIVERHARVEST` records.

Diagnostic trace storage is recycled after every successful flush. A long
debugging session therefore continues emitting transport diagnostics instead
of becoming silent after the initial 8 KiB.

The transport initializes as soon as the adapter does, whether or not a
debugger answers. Boot gives an already-listening debugger two Poke round
trips (about two seconds) so it sees the boot from the start. After that, the
target announces itself from the kernel's break-in poll, once a second: one
Poke (or an ARP request while the host MAC is unknown), with the reply read by
the ordinary non-blocking poll. A debugger started later, or a late link-up,
is therefore picked up within a second, without stalling the running system.

Until a debugger attaches, the transport reports `KdDebuggerNotPresent`, as
KDCOM does, so the kernel drops `DbgPrint` output and symbol-load
notifications instead of sending them (`/KDBUFFERED` output stays in the
kernel's ring for a later `dmesg`). A stop - an exception, a breakpoint, a
prompt - waits for a debugger to attach, as on Windows. If an attached debugger
stops acknowledging output, the transport detaches the same way and goes back
to announcing the target, so the same debugger, or a new one, can pick it up
again. Adapter sharing (`/KDNETSHARE`) works whether or not a debugger ever
attaches.

The transport reserves the NIC through the HAL debug-device interface. The
normal NDIS miniport therefore must not use the selected device while KDNET
is active.

For QEMU user networking, use `10.0.2.2` as the host and `10.0.2.15` as the
target, then start QEMU with `-device e1000,netdev=kdnet -netdev user,id=kdnet`.
The corresponding boot options are:

```text
/DEBUG /DEBUGPORT=NET /HOSTIP=10.0.2.2 /HOSTMAC=52-55-0A-00-02-02 /TARGETIP=10.0.2.15 /PORT=50000 /KEY=1.2.3.4
```

`HOSTMAC` is the fixed QEMU user-network gateway address and avoids waiting for
ARP while the emulator is still servicing early boot.
