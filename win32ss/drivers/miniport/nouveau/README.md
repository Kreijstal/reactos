# Experimental Nouveau framebuffer for ReactOS amd64

Build with `ninja -C build_nt10 nouveau uefifb framebuf`. The miniport directory
in the build tree contains nouveau.sys and the UTF-16LE nouveau.inf.
Use `-DENABLE_NOUVEAU=ON` at CMake configuration time to include them on
test media. The default build keeps the existing display selection.

The driver accepts 10de:1200 (GF114) and 10de:1c03 (GP106) with an existing
32-bit linear framebuffer inside the assigned BAR1. Legacy boots without
a loader-provided surface are unsupported. A matching PCI ID alone cannot
guarantee display output. Keep a working fallback boot entry.

Check the videoport log for `nouveau: PCI` and compare the reported pitch
and refresh rate against the firmware display. Zero Hz in the log means
the head could not be identified unambiguously. In that case the shared
single-mode driver retains its 60 Hz reporting default. No timing is changed.
Confirm the active service is nouveau before attributing a visible desktop
to this driver.

BAR0 access is read-only. Chip identification follows Linux Nouveau
nvkm/engine/device/base.c. GF114 uses the gt215 display implementation
with nv50 head layout, GP106 uses gp102 with gf119 head layout.
The default display driver is framebuf.dll. The optional mesafb.dll build
advertises the RosMesa OpenGL ICD through the XPDM OPENGL_GETINFO escape.
Gallium Softpipe renders on the CPU and presents via GDI. GPU firmware
upload and engine initialization are still required for hardware submission.

Run the host tests from this directory with
`cc -std=c11 -Wall -Wextra -Werror -fsanitize=undefined test_scanout.c -o /tmp/nvscan && /tmp/nvscan`.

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
