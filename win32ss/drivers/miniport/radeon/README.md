# Radeon and Nouveau experimental Mesa display package

The amd64 package shares mesafb.dll and the Mesa 25.0.7 Softpipe ICD
rosmesa.dll between radeonfb.sys and nouveau.sys. Keep the system
opengl32.dll. Each INF references only its own miniport and the two
shared DLLs. Use radeonfb.inf on the ASUS and nouveau.inf on the GTX
desktops. Keep the existing fallback boot entry during hardware tests.
The stock framebuf configuration remains the default in the source tree.

The ASUS 1002:990D Aruba APU drives the panel. Its 1002:6660 Hainan
companion has no display engine. Hainan is tested with off-screen
memory only. This package does not implement GPU switching.

## Build and verification

For a configured amd64 build, run these commands from the source root.
The [Nouveau notes](../nouveau/README.md) list the Mesa build prerequisites.

```sh
win32ss/drivers/miniport/nouveau/mesa/build.sh "$PWD/build_nt10/mesa-work"
cmake -S . -B build_nt10 -DENABLE_ROSTESTS=ON \
    -DENABLE_RADEON_MESA=ON -DENABLE_UEFIFB_MESA=ON -DENABLE_CDD_MESA=ON \
    -DFRAMEBUF_MESA_DLL="$PWD/build_nt10/mesa-work/rosmesa.dll"
ninja -C build_nt10 radeonfb uefifb mesafb framebuf cdd opengl32 livecd_hives wglgears
```

Rebuild the LiveCD to include the new drivers, registry hives and
[native gears demo](../../../../modules/rostests/tests/wglgears/README.md).
The UEFI option also selects the Mesa display driver for early startup
through the GOP service, before Plug and Play installs the device INF.
This allows a firmware-initialized panel to use the same ICD when
uefifb owns the display. The CDD option covers WDDM displays that have
no OpenGL driver of their own. ReactOS queries the adapter for its native
ICD first. Each option can be enabled independently. Turn all three
options off and clear `FRAMEBUF_MESA_DLL` to restore the
default configuration on a build without Nouveau.

Run `%SystemRoot%\bin\wglgears.exe -info -verify -frames 1800` on
the ReactOS desktop. Look for `GL_RENDERER = softpipe` and a PASS line.
The built-in OpenGL 1.1 driver can run the demo independently, so a
visible animation by itself does not establish which driver loaded.

Run mesa-test.exe to verify ICD selection, GLSL, depth, readback and swap.
For hardware upload confirmation, check the kernel log as described below.

From the Radeon source directory run the ring tests with

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_dma.c -o "$TMPDIR/rdma"
"$TMPDIR/rdma"
cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined test_aruba.c -o "$TMPDIR/aruba"
"$TMPDIR/aruba"
```

Set `TMPDIR` to a writable test directory first. The default inputs include
the ASUS firmware and panel layouts. To replay two captured frames,
pass `"$TMPDIR/rdma" firmware.raw panel.raw`. Supply raw, top-down,
32-bit rows with padding included. The first file is 800 × 600 with
3,328 bytes per row. The second is 1366 × 768 with 5,632 bytes per row.
An optional third file supplies a 1360 × 768 source at the same stride.
The host test checks the visible pixels and the untouched row padding
in a simulated destination, including the split at 1,000 pixels.

## ASUS X550DP DMA0

When radeonfb owns the internal panel on PCI 1002:990D with subsystem
21AD1043, both framebuf and mesafb request hardware uploads. The Hainan
companion and other boards stay on their existing paths. A desktop owned
by uefifb or CDD cannot activate Radeon DMA0. Mesa Softpipe still performs
OpenGL rendering on the CPU. The GPU copies eligible 32-bit SRCCOPY spans.

The miniport checks the assigned PCI ranges, MC and HDP mapping, firmware
reservation, VM context and engine state. Before mapping the framebuffer
it reserves five private pages above the cursor. Four pages hold the ring
and the fifth holds a completion counter and test word. The GPU address
comes from MC_VM_FB_LOCATION. The PCI address is used for CPU access only.

After modesetting, the miniport checks CRTC0 and programs an empty DMA0
ring with interrupts, indirect buffers and pointer writeback disabled.
It flushes host writes before advancing the byte write pointer. It only
advertises uploads after a private WRITE, FENCE and read-pointer check.
No external caller supplies a packet or GPU address. Each request carries
up to 1,000 inline pixels from a single row.

For a hardware check, use a boot entry with kernel logging and run the
gears check above. The first message confirms a private GPU write. The
second confirms completion of the first real display transfer.

```text
radeonfb: Aruba DMA0 WRITE + FENCE passed
radeonfb: Aruba DMA0 first scanout upload completed
```

A rejected probe leaves the software bitmap in place. Mode changes,
reset, last unmap and panel power-down drain and disable the ring.
A failed queue stays retired. If a display transfer cannot be drained,
the driver keeps the private storage reserved and refuses to repeat the
copy. Reboot after a hang. To bypass activation, set the DWORD
`DisableArubaDma` to 1 in the videoport adapter key for radeonfb
(usually `Services\radeonfb\Device0` under the current control set)
and restart. Keep a working firmware framebuffer entry available.

The host test accepts a 1366 × 768 raw frame with 5,632-byte rows via
`"$TMPDIR/aruba" panel.raw`. It drives the display hook through a GDI
shim and simulated registers, checking ring publication, wraparound,
padding, rollback, rebinding and faults. Physical DMA requires a separate
test on the ASUS.

Register and packet references are Linux Radeon
[ni_dma.c](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/ni_dma.c),
[nid.h](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/nid.h)
and [r600_dma.c](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/r600_dma.c).
