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

After the WRITE probe the miniport writes a private word and copies it
twice with linear COPY packets, each copy reading what the previous one
wrote. If that reads back, framebuf draws the primary in a cached
system-memory shadow (framebuf/shadow.c) instead of the uncached
framebuffer, so text, blending and moves no longer read VRAM. After each
call it brings the framebuffer level with the shadow. Screen-to-screen
SRCCOPY (scrolling, window moves) and solid fills (PATCOPY with a solid
brush, BLACKNESS) are repeated on the framebuffer by DMA0. Everything
else is a write-only CPU copy of the changed rectangle. A fill writes its
first row inline and copies it down. A move runs its rows away from the
overlap and splits a same-row move into chunks no wider than the shift.
Moves of fewer than eight pixels within a row use the CPU copy. Complex
clips are enumerated in the direction of the move, 64 rectangles per
request. If DMA0 refuses or faults part-way, the CPU copy from the shadow
repairs the framebuffer. The SRCCOPY upload above is then unused. The
boot log shows `COPY passed` or `COPY failed` after the DMA0 line, and
the first GPU blit prints
`radeonfb: Aruba DMA0 first screen blit completed`.

The shadow is chosen at run time: framebuf uses it exactly when the
miniport answers IOCTL_FB_QUERY_BLIT with COPY and FILL. There is no
build option to force it on other displays.

The host test accepts a 1366 × 768 raw frame with 5,632-byte rows via
`"$TMPDIR/aruba" panel.raw`. It drives the display hook through a GDI
shim and simulated registers, checking ring publication, wraparound,
padding, rollback, rebinding and faults. Physical DMA requires a separate
test on the ASUS.

Register and packet references are Linux Radeon
[ni_dma.c](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/ni_dma.c),
[nid.h](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/nid.h)
and [r600_dma.c](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/r600_dma.c).

## ASUS X550DP offscreen triangle

After the DMA0 self-test passes on the 990D board above, radeonfb can run
a single draw on graphics ring CP0. Every build contains the code.
The microcode is not kept in the tree: `firmware/firmware.cmake` downloads
it from linux-firmware at configure time, pinned by SHA-256, and puts it
with AMD's license (`firmware/LICENSE.radeon`) in
`System32\drivers\firmware\radeon` on the boot media. A build that cannot
download it leaves it out, and the driver keeps the CP off.
Keep the previous boot image available. A graphics reset or an MMIO
access can hang the machine even with bounded polling.

The probe needs the uncompressed `ARUBA_pfp.bin` and `ARUBA_me.bin` from
linux-firmware's `radeon/` directory. Linux ni.c requires 2,176 dwords
for each (CAYMAN_PFP_UCODE_SIZE, CAYMAN_PM4_UCODE_SIZE), so each file must
be exactly 8,704 bytes. FindAdapter reads both from the directory in the
REG_SZ value `FirmwareDirectory` under
`HKLM\SYSTEM\CurrentControlSet\Services\radeonfb\Parameters`. This is
an NT path. The default is
`\SystemRoot\System32\drivers\firmware\radeon`. A missing file or
directory gives one line, and the probe is skipped:

```text
radeonfb: Aruba CP firmware not found in \SystemRoot\System32\drivers\firmware\radeon, GFX ring disabled
```

A file of the wrong size or a read error is reported with its size and
also disables the probe. The DMA0 copies and fills above do not use
either file. The REG_DWORD `GfxProbe` in the same key (default 1) turns
the probe off when set to 0. The firmware is then not read.
`DisableArubaDma` also skips the probe, which runs only after DMA0. Private VRAM
for the CP is reserved only once both images have loaded.

The host test reads the firmware the same way. At run time it decompresses
`/usr/lib/firmware/radeon/ARUBA_{pfp,me}.bin.zst` (or the plain `.bin`)
into a new directory under `$TMPDIR` and removes it afterwards. Without
those files it uses synthetic microcode. It covers `GfxProbe` 0, a missing
directory or image, short, long and empty images, and checks the
big-endian conversion against the linux-firmware hashes. Build and run
it with the `test_aruba.c` command shown above, with `TMPDIR` set.

The host model decodes packets, checks addresses above 4 GiB, and uses a
CPU edge function to model coverage. It also checks for lost writes, stalls,
incorrect pixels, guard corruption and changes of ring ownership.
Only the physical board can validate microcode and shader execution.

The miniport reserves 96 KiB of private VRAM between the cursor and DMA0.
It requires idle, unused rings and an inactive RLC. After ME_INITIALIZE,
CP0 first runs the Linux ring and IB tests. The ring writes
`0xDEADBEEF` to SCRATCH_REG0. A three-dword indirect buffer in the
private pages writes it to SCRATCH_REG1. An end-of-pipe fence follows.
Both registers start at `0xCAFEDEAD`. The miniport polls the fence for
20 ms and the registers for 1 ms. It restores them after the test. The
boot log then shows exactly one of

```text
radeonfb: Aruba GFX IB passed
radeonfb: Aruba GFX IB failed, ring scratch ... IB scratch ... fence ... rptr ... wptr ... GRBM ...
```

The draw runs only if the IB test passed. A failed line identifies the
stage that broke. A ring scratch value other than `deadbeef` means the CP
did not execute from the ring. An IB scratch value of `cafedead` with
fence `41524942` means the CP skipped the indirect buffer. Fence zero
means the CP stopped before the fence. The rptr value shows how far it
read; the IB stage spans dwords 16 to 48. If work remains the rings stay
halted and quarantined, as after any other timeout. `wglgears -aruba`
prints the same three values.

CP0 then executes a fixed program with a vertex shader, a pixel shader
and a green texture. The miniport waits for an end-of-pipe write, checks
all 4,096 pixels and both guard pages, then halts the CP. It accepts
either fill rule for the 48 pixel centers on the diagonal. After a
timeout, pages remain reserved and a ring with outstanding work stays
halted. The test does not use GPU interrupts.

Run `%SystemRoot%\bin\wglgears.exe -aruba -info -verify -frames 120`
on the ReactOS desktop. The read-only query prints the last stage,
ring pointers and completion word. If activation was rejected, look for a
DMA0 diagnostic or the first conflicting CP register and value. A successful
hardware test prints
`Aruba CP0 triangle: PASS`, zero mismatches and `EOP 41525542`.
The separate gears check still uses the selected OpenGL renderer.
On virtual VGA or with another display driver, omit `-aruba` to run
only the OpenGL check.

The register sequence follows Linux Radeon
[ni.c](https://github.com/torvalds/linux/blob/v6.6/drivers/gpu/drm/radeon/ni.c).
The fixed shaders and initial context come from
[cayman_blit_shaders.c](https://github.com/torvalds/linux/blob/v3.7/drivers/gpu/drm/radeon/cayman_blit_shaders.c).

## Mesa R600 offline capture

Run these commands from this directory with the Mesa cross-build tools
and a separate writable work directory.

```sh
mesa/build-trace.sh "$TMPDIR/aruba-trace"
wine "$TMPDIR/aruba-trace/aruba-trace.exe"
```

This builds the Windows R600 Gallium driver and a memory-only winsys
for one fixed 64 × 64 draw. The test checks buffer references, relocation
indices, shader data, target layout and draw parameters before releasing
the buffers. The executable also runs directly on ReactOS. Its addresses
are synthetic. It has no path to a device, and a capture PASS says only
that Mesa generated the expected commands. Hardware OpenGL still requires
a device-backed winsys, validated submission, synchronization and WGL
presentation. Keep Softpipe installed for desktop rendering.

## PM4 reference stream and CP model

[mesa/aruba_clear_triangle.h](mesa/aruba_clear_triangle.h) is the graphics
command stream that unmodified Mesa 25.0.7 R600 generates for a 64 × 64
GLES2 clear and one triangle on ARUBA 990D. It was captured on a host with
no AMD GPU through Mesa's radeon_noop drm-shim
(`MESA_LOADER_DRIVER_OVERRIDE=r600 RADEON_GPU_ID=ARUBA_990D`), whose CS
ioctl was changed to write out the submitted chunks and buffers. Each PM4
packet is decoded in a comment. The stream uses relocations instead of GPU
virtual addresses, and the kernel appends the fence.

[test_pm4.h](test_pm4.h) models CP0 for the host tests. It covers the ring
pointers, wraparound, the read-pointer shadow, PACKET2 padding, NOP,
MODE_CONTROL, INDIRECT_BUFFER, SET_CONFIG_REG, SET_CONTEXT_REG,
SURFACE_SYNC, EVENT_WRITE_EOP and MEM_WRITE. A malformed packet or an
access outside the private window stops the ring at that packet with
GRBM_STATUS busy, like a CP that hangs. The packet formats follow Linux
Radeon nid.h, ni.c and r600.c. `test_aruba.c` runs these checks in every
build and requires the Mesa stream to frame exactly, with both draws.
