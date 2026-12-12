# KDUSB: kernel debugging over the xHCI Debug Capability

`kdusb.dll` is a KD transport for WinKD builds (`-D_WINKD_=TRUE`) that uses the
Debug Capability (DbC, xHCI 1.1 section 7.6) of an xHCI controller. FreeLoader
loads it in place of `kdcom.dll` for:

```text
/DEBUG /DEBUGPORT=USB [/BUSPARAMS=bus.device.function] [/KDUSBTRACE]
```

- `/BUSPARAMS` selects the xHCI controller; by default the first one is used.
- `/KDUSBTRACE` writes a trace of the transport to COM1.

The DbC makes one USB 3 root port of the controller a USB device with a bulk
IN and a bulk OUT endpoint, independent of the host controller driver. Connect
that port to the debug host with a USB 3 debug cable (A-to-A, no VBUS). The
target identifies as `1d6b:0010` like Linux's DbC, so a Linux debug host binds
`usb_debug` and gets `/dev/ttyUSBn`. The byte stream carries the KD serial
protocol (`kddll.c` and `kdserial.c` are shared with kdcom), so a debugger that
speaks KD over a serial line works on it.

Everything is polled. The HAL (`KdSetupPciDeviceForDebugging`) finds and maps
the controller and allocates the DMA memory below 4 GB: the event ring, the
DbC context, the OUT and IN transfer rings and their buffers. Without a debug
host the transport reports timeouts at once, so the system boots as with an
unconnected serial port.

## Testing without hardware

[dbcemu](https://github.com/Kreijstal/dbcemu) emulates an xHCI controller with
a DbC for an unmodified QEMU over vfio-user. Its `test/kdusb.sh` boots ReactOS
with `/DEBUGPORT=USB` against it, with a small KD client as the debugger.

## Native USB packet transport

With WinKD enabled, configure with `-DKDUSB_PACKET=ON` to build DarkFire01's
native USB KD packet transport. It tries xHCI and then EHCI. Select a controller
with `/BUSPARAMS=bus.device.function` and set `/TARGETNAME=name` for the host.
This mode requires the HAL PCI debugging callbacks. The ARM64 timer backend
alone does not provide PCI discovery. The serial protocol and dbcemu test
above apply to the default xHCI transport.
