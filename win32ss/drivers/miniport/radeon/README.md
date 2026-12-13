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

The shared display driver queries each miniport for its upload limit.
On a physical ReactOS boot the expected limit is currently zero, so GDI
handles display copies. Run mesa-test.exe to verify ICD selection, GLSL,
depth, readback and swap. The simulated transfer tests run separately
from the actual display path. Their success does not confirm GPU execution.

From the Radeon source directory run the ring tests with

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_dma.c -o "$TMPDIR/rdma"
"$TMPDIR/rdma"
```

Set `TMPDIR` to a writable test directory first. The default inputs include
the ASUS firmware and panel layouts. To replay two captured frames,
pass `"$TMPDIR/rdma" firmware.raw panel.raw`. Supply raw, top-down,
32-bit rows with padding included. The first file is 800 × 600 with
3,328 bytes per row. The second is 1366 × 768 with 5,632 bytes per row.
An optional third file supplies a 1360 × 768 source at the same stride.
The host test checks the visible pixels and the untouched row padding
in a simulated destination, including the split at 1,000 pixels.

## DMA status

The NI/SI encoder emits bounded linear WRITE, FENCE and NOP packets.
The CPU test consumes the published words, including ring wraparound,
for Aruba, Oland and Hainan. A hardware owner must first reserve coherent
ring and fence storage, initialize an idle DMA engine and supply its GPU
addresses and mapped read/write pointer registers to RadeonDmaBind.
Mode changes and power transitions must stop and drain DMA before
releasing or rebinding those resources. There is no live binding yet.
Never infer free VRAM from the size of the PCI aperture. A DMA timeout
requires a reset before the storage can be reused.

Both miniports currently use CPU rendering. The upload engines handle
pixel copies only. Neither implements a hardware 3D command stream.
