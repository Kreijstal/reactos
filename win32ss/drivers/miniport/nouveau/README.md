# Experimental Nouveau framebuffer for ReactOS amd64

Build with `ninja -C build_nt10 nouveau uefifb framebuf`. The miniport directory
in the build tree contains nouveau.sys and the UTF-16LE nouveau.inf.
Use `-DENABLE_NOUVEAU=ON` at CMake configuration time to include them on
test media. The default build keeps the existing display selection.

The driver accepts 10de:1200 (GF114) and 10de:1c03 (GP106). When the loader
hands over a 32-bit linear framebuffer inside the assigned BAR1, the driver
scans out of it and leaves the display engine, clocks and graphics engine
as the firmware set them. A matching PCI ID alone cannot guarantee display
output. Keep a working fallback boot entry.

Check the videoport log for `nouveau: PCI` and compare the reported pitch
and refresh rate against the firmware display. Zero Hz in the log means
the head could not be identified unambiguously. In that case the shared
single-mode driver retains its 60 Hz reporting default. No timing is changed.
Confirm the active service is nouveau before attributing a visible desktop
to this driver.

## GF114 without a GOP framebuffer

A UEFI firmware without a GOP driver for the card (a legacy-only option ROM
with CSM disabled) never runs the option ROM, so the GPU comes out of reset
un-POSTed and no framebuffer exists. On a GF114 the driver then takes the
display over itself, following Linux Nouveau:

1. Shadow the VBIOS from PROM (BAR0 + 0x300000, with the PCI ROM shadow
   bit at 0x088050 cleared for the read) and log each image's code type.
2. If 0x2240c bit 1 is clear, run the VBIOS init scripts and the DCB output
   scripts (`nvbios_post`, `nv50_devinit_init`).
3. Read EDID over the DCB/CCB DDC buses and keep the digital monitors.
4. Map BAR1 through a GF100 VM, set up the core EVO channel in VRAM and
   drive one head per monitor at its preferred EDID timing. The supervisor
   stages are polled, so no interrupt is needed.
5. Head 0 is the primary display device, head 1 a secondary one created
   with `VideoPortCreateSecondaryDisplay`. Each monitor's EDID is reported
   as a child device.

Expected log lines, in order: `VBIOS image 0 code type 00 (x86)`,
`no GOP framebuffer; GPU not POSTed`, `devinit 0, ... POST done`, one
`connector N: SAM0b43 "S24D300" digital` line per monitor,
`modeset 2 head(s): 0` and `PCI 10de:1200 NV0ce driving 2 head(s)`.
If two heads cannot be brought up the driver retries with one.

The files in `nvkm/` are ported from Linux Nouveau (MIT licence, Red Hat
and others; see each file) and build both into the miniport and into the
host tests below. Only PCI resources assigned by PnP are used; BAR sizes
are never probed.

Chip identification follows Linux Nouveau
nvkm/engine/device/base.c. GF114 uses the gt215 display implementation
with nv50 head layout, GP106 uses gp102 with gf119 head layout.
The default display driver is framebuf.dll. The optional mesafb.dll build
advertises the RosMesa OpenGL ICD through the XPDM OPENGL_GETINFO escape.
Gallium Softpipe renders on the CPU and presents via GDI. GPU firmware
upload and engine initialization are still required for hardware submission.

Run the host tests from this directory with
`cc -std=c11 -Wall -Wextra -Werror -fsanitize=undefined test_scanout.c -o /tmp/nvscan && /tmp/nvscan`.
The VBIOS/devinit and display tests run the nvkm port against a simulated
GF114 (synthetic VBIOS, DDC EEPROMs holding the two Samsung S24D300 EDIDs,
core channel and supervisor model):

```sh
for t in devinit disp gpu; do
    cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
        -Wno-unused-function -fsanitize=address,undefined test_$t.c -o /tmp/nv$t -lm &&
    /tmp/nv$t
done
```

## GF114 engines: PFIFO, PGRAPH and the self-test

After the modeset, the GF114 takeover path brings up PFIFO and PGRAPH
(`nvkm/gpu_gf100.c`, ported from Linux v6.6 nouveau) and runs
`gpu_selftest.c` on one kernel channel. PGRAPH runs nouveau's own
open-source context-switch microcode (`nvkm/fuc/`, MIT, Red Hat). No
NVIDIA firmware is used. Kernel objects live in a 64 MiB VRAM heap at
64 MiB. USERD is mapped into BAR1 above the scanout surfaces. Everything
is polled, so no interrupt is enabled.

The test stages, in order, are fence (host semaphore), GR objects
(FERMI_A and M2MF bound, context loaded), an M2MF copy of 4 KiB, and a
3D clear of a 64x64 target with guard pixels. Each result is read back
from VRAM. On success the engines stay up and the log shows
`gpu: self-test PASS: ...`. On failure the driver logs
`gpu: self-test FAIL at <stage>` and the register snapshot lines
`gpu: PMC`, `gpu: PGRAPH`, and `gpu: MMU fault`/`gpu: PBDMA` when they
apply. It then resets both engines and logs `gpu: teardown: ...`. The
display keeps scanning out in every case.

`Services\nouveau\Parameters\GfxProbe` (REG_DWORD, default 1) set to 0
skips the bring-up and leaves both engines in reset.

`test_gpu.c` runs the bring-up against `test_gpusim.h`, a model of the
MMU, FECS/GPCCS, PFIFO, M2MF and the 3D clear, including injected faults.
`nvkm/gr_tables.py` regenerates `nvkm/gr_gf100_tables.h` from a Linux
checkout.

## Mesa nvc0: the nouveau kernel ABI subset

After a passing self-test, `nouveau_drm.c` serves `drm/ndrm.c`, the part of
the Linux v6.6 nouveau kernel ABI that Mesa 25.0.7's nvc0 driver uses
(drmGetVersion 1.4.0, NVIF device/info/sclass/objects, GETPARAM, channels,
GEM_NEW/INFO/CLOSE/CPU_PREP, mmap, GEM_PUSHBUF). Requests come from
`rosmesa.dll` through the display driver's escape (the radeonfb transport,
IOCTL 0x987, protocol `NVD1`).

- Every process gets its own GPU address space per channel. It holds the
  ring pages, the PGRAPH context and that process's buffers only.
- Buffers come from VRAM above the 64 MiB kernel heap, up to 1 MiB below
  the top. They are zeroed before use.
- A CPU mapping borrows pages of BAR1 above USERD and is mapped
  write-combined into the process.
- A process's channels, buffers and mappings go when it exits.
- After every submission a semaphore release fences the work.
- Software methods on the GF100 software object are skipped, polled.

An MMU fault, a PGRAPH error, an unhandled PBDMA error or 2 s without
fence progress stops all further work: the device answers ENODEV until
the next boot, and the boot log shows `drm: device lost` with the
fault registers. The display keeps scanning out.

`Services\nouveau\Parameters\Drm` (REG_DWORD, default 1) set to 0 keeps
the engines to the self-test.

`test_ndrm.c` runs Mesa's request sequence on the GF114 model to pixels
read back through the mapping, every refusal, isolation between processes
by handle and by GPU address, busy and closed buffers, hangs and process
exit:

```sh
cc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare \
    -Wno-unused-function -fsanitize=address,undefined test_ndrm.c -o /tmp/nvndrm -lm &&
/tmp/nvndrm
```

On the Mesa side, `mesa/nvdrm/` is libdrm for the nouveau winsys (names
prefixed so that rosmesa.dll can hold radeon's rosdrm too), and
`mesa/patches/` builds the nvc0 driver into the WGL ICD next to r600 and
softpipe. `mesa/test-nvc0-wine.sh` runs `mesa/nvc0-gl.c` under Wine
against `mesa/nvdrm/model.c`, the same `drm/ndrm.c` on the GF114 model;
nouveau.sys names the ICD to the stock framebuf.dll: the `OpenGLDriver`
value of its device key (nouveau.inf and nouveau_reg.inf set `RosMesa`)
answers `IOCTL_FB_QUERY_OPENGL`, so with `-DROSMESA_BUILD=ON` (which puts
rosmesa.dll and its `OpenGLDrivers\RosMesa` key on the image) opengl32
loads rosmesa.dll without mesafb or a registry override; without that key
it draws in software. `test_opengl.c` checks the value, the answer and
what framebuf makes of it:
`cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_opengl.c -o /tmp/nvgl && /tmp/nvgl`.

`nvc0-gl.exe` is also the test to run on the GTX 560 Ti. In a graphical
session, with rosmesa.dll from `../radeon/mesa/build.sh`:

```sh
mesa/test-nvc0-wine.sh build_nt10 WORKDIR/rosmesa.dll 10
```

It passes only if nvc0-gl prints PASS (renderer NVCE, clears read back,
fenced submissions, no rejection, device not lost), nothing crashes, and
the model reports the device not lost and no violation (the GPU never
read a page the process changed after the kernel's last flush).

## Optional Mesa 3D build

Use a configured amd64 ReactOS build directory. The Mesa build requires
MinGW-w64 GCC/G++, Meson, Ninja, Python with Mako, packaging and PyYAML,
curl, sha256sum, tar and xz. Run from the repository root.

```sh
nv=win32ss/drivers/miniport/nouveau
"$nv/mesa/build.sh" "$PWD/build_nt10/mesa-work"
cmake -S . -B build_nt10 -DENABLE_NOUVEAU=ON -DENABLE_RADEON_MESA=ON \
    -DFRAMEBUF_MESA_DLL="$PWD/build_nt10/mesa-work/rosmesa.dll"
ninja -C build_nt10 nouveau radeonfb mesafb framebuf opengl32
"$nv/mesa/test-wine.sh" build_nt10
```

The build script verifies the Mesa 25.0.7 release archive and builds the
Windows Gallium WGL ICD. ReactOS CMake performs no downloads. The two miniports share
mesafb.dll and rosmesa.dll. The generated nouveau.inf and radeonfb.inf
register the same RosMesa ICD. Clear FRAMEBUF_MESA_DLL and any legacy
NOUVEAU_MESA_DLL setting and set ENABLE_NOUVEAU, ENABLE_RADEON_MESA,
ENABLE_UEFIFB_MESA and ENABLE_CDD_MESA to OFF to restore the normal
media configuration. See the [Radeon notes](../radeon/README.md) for
the optional UEFI GOP and WDDM fallback paths.

Run the Wine test in an existing graphical session. It uses the built
ReactOS opengl32.dll and a temporary registry
preference to exercise the ICD independently of kernel drivers. On ReactOS
install the generated nouveau.inf with its three files on a matching test
machine. Run mesa-test.exe without a registry override to test automatic
selection. Expect softpipe, OpenGL 3.3 compatibility and a PASS line for
depth, GLSL, readback, swap and context teardown. The package does not
replace the system opengl32.dll. Only 64-bit applications are covered.

## GPU command submission status

The mesafb display variant queries IOCTL_FB_QUERY_UPLOAD before enabling
HOOK_BITBLT. Only unmasked, unscaled, trivially clipped 32-bit SRCCOPY
from a system bitmap is eligible. Other blits use EngBitBlt. IOCTL_FB_UPLOAD
takes one bounded span of inline pixels. The miniport constructs the GPU
addresses, method headers and fence. Raw user command streams are unsupported.

submit.c implements GF114 M2MF and GP106 P2MF uploads into a 16-entry GPFIFO.
The synchronous path polls a per-slot 16-byte semaphore. A timeout quarantines
the queue. The owner must stop DMA before recycling any mapping.

**Hardware activation is pending.** No production caller binds the queue yet.
channel.c builds the RAMFC fields and a runlist entry in memory for
GF114 and GP106. A GPU VM and PFIFO owner must pin and map the scanout and NV_DMA allocation,
configure an idle channel and USERD, bind the matching transfer engine on
subchannel 2, then call NvBindQueue before the display surface is enabled.
The GOP physical address cannot substitute for a GPU virtual address.
Until those resources exist the capability query returns zero and GDI keeps
the framebuffer path. This is a pixel upload path. Mesa's NVC0 3D draw
submission, resource relocation and shader execution on the GPU remain open.

Run from the nouveau directory to exercise both packet formats using a
host-only simulated PFIFO consumer.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_submit.c -o /tmp/nvsubmit
/tmp/nvsubmit
```

The Wine test additionally sends the pixels read back from Mesa through
the same submit.c implementation. This bypasses the display DDI and
videoport transport. It checks all 128 rows on both simulated devices.
