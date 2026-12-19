# Radeon and Nouveau experimental Mesa display package

Every amd64 image carries the Mesa 25.0.7 ICD rosmesa.dll, shared by
radeonfb.sys, nouveau.sys, uefifb.sys and cdd.dll, with the stock
framebuf.dll display driver. Built by [mesa/build.sh](mesa/build.sh), the
ICD also renders through the ARUBA GFX ring (see
[OpenGL through Mesa R600](#opengl-through-mesa-r600)). Keep the system
opengl32.dll. Use radeonfb.inf on the ASUS and nouveau.inf on the GTX
desktops. Keep the existing fallback boot entry during hardware tests.

The ASUS 1002:990D Aruba APU drives the panel. Its 1002:6660 Hainan
companion has no display engine. Hainan is tested with off-screen
memory only. This package does not implement GPU switching.

## Build and verification

### The ICD from the build

An amd64 build makes rosmesa.dll: [rosmesa.cmake](../../rosmesa.cmake)
downloads the Mesa archive at configure time, checked against the hash in
[mesa/build.sh](mesa/build.sh), and runs build.sh whenever its inputs in
this tree change. It puts the DLL and its `OpenGLDrivers\RosMesa` key on
the image. There is no option. It needs bash, meson 1.1 or newer, ninja,
flex, bison, patch, tar, xz, python3 with mako and yaml, and an
x86_64-w64-mingw32 toolchain that links a Windows C++17 program. When a
tool or the network is missing, configure warns and says why, and the
image ships without the ICD.

```sh
cmake -S . -B build_nt10
ninja -C build_nt10 bootcd
```

The display driver stays the stock framebuf.dll. radeonfb reads the ICD
name from the `OpenGLDriver` value of its device key (radeonfb.inf and
radeonfb_reg.inf set `RosMesa`) and returns it through
`IOCTL_FB_QUERY_OPENGL`
([framebuf/opengl.h](../../displays/framebuf/opengl.h)). framebuf answers
opengl32's `OPENGL_GETINFO` with it. uefifb and nouveau name it the same
way, and cdd names `RosMesa` for WDDM displays without a native ICD
(opengl32 asks for the native ICD first). Without the ICD on the image,
opengl32 finds no `OpenGLDrivers\RosMesa` key and draws in software, as
it does for a miniport that names no ICD. `test_opengl.c` checks the
escapes:

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_opengl.c -o "$TMPDIR/opengl"
"$TMPDIR/opengl"
```

On the ASUS (boot 48, an image built this way, stock framebuf.dll)
`wglgears -info` reports `AMD ARUBA`, and `wglgears -verify`, `aruba-gl`
and `gl-compare` (19 of 19) pass. With the `OpenGLDrivers\RosMesa` key
deleted, the next `wglgears` runs on `Mesa ReactOS SW Implementation`.

### Checking which driver renders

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

## Hardware pointer

The DCE6 cursor plane shows framebuf's pointer, so GDI never draws it
into the screen. Colour pointers with alpha go out as 64 × 64
premultiplied ARGB (`CURSOR_MODE` 2). Monochrome pointers go out as
`VIDEO_MODE_MONO_POINTER` AND and XOR masks, which
[cursor.h](cursor.h) packs for `CURSOR_MODE` 0 (MONO): 2 bits a pixel,
16 bytes a row, pixel x in bits 2 × (x mod 4) of byte x / 4. The code
(AND << 1) | XOR selects `CUR_COLOR1` (black), `CUR_COLOR2` (white), the
screen, or the screen inverted. ARGB cannot invert the screen, so
before MONO GDI drew the I-beam and every other inverting pointer
itself. A colour pointer without alpha is still declined and drawn by
GDI, and GPU presentation stops while it is shown (see below).

Linux names the modes but does not document the MONO layout. It was
measured on the ASUS through the debugger, without rebooting: the
DCP CRC (`DCP_CRC_CONTROL` 1 with line select 3, `DCP_CRC_MASK` all
ones) changes when the cursor is switched on, and is stable between
frames. An image written to unused cursor VRAM through `MM_INDEX` bit
31 was shown at a 16 × 16 size. Uniform fills of 0x00, 0x55 and 0xaa
gave the CRC of a black, white and fully transparent ARGB image. The
fill with the first 4 bytes set changed one 16-pixel row only. A random
image of black, white and transparent pixels matched its ARGB twin only
with the least significant pixel first. Over a white patch written into
the primary, code 3 gave the CRC of code 0 (black), and over a black
patch that of code 1 (white). The plane reads its image when
`CUR_SURFACE_ADDRESS` is written, not every frame, so radeonfb writes
the image before the address.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_cursor.c -o "$TMPDIR/cursor"
"$TMPDIR/cursor"
```

`test_cursor.c` runs framebuf's real pointer.c against cursor.h and a
model of the plane, and compares the I-beam and the arrow, placed
anywhere on and off the screen, with what GDI draws (screen AND mask
XOR mask). Without MONO the I-beam must be declined.

On the ASUS (boot 47) the arrow and the I-beam are MONO images in the
cursor VRAM, read back through the debugger. `aruba-gl 600 ibeam` puts
the I-beam over its window and passes with every swap a GPU present.
`aruba-gl 300 color` puts a colour pointer without alpha there, which
GDI draws; it passes with no GPU present at all, the frames reaching the
screen through the readback path. `wglgears -uncapped -verify` and
`gl-compare` (19 of 19) pass as on boot 46.

## ASUS X550DP DMA0

When radeonfb owns the internal panel on PCI 1002:990D with subsystem
21AD1043, framebuf requests hardware uploads. The Hainan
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
reset, last unmap and panel power-down drain and disable the ring,
then wait for the engine to go idle before the firmware's DMA0
registers go back.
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

## ARUBA engine clock (SCLK DPM)

[aruba_dpm.c](aruba_dpm.c) ports the SCLK DPM of Linux trinity_dpm.c.
At FindAdapter the miniport reads IntegratedSystemInfo v1.7 and the PPLib
PowerPlayInfo from the VBIOS. It takes the first UI_PERFORMANCE state,
the one Linux sets by default, and applies Linux's adjust rules to it.
Once the CP0 probe has run (the end of the first DMA0 activation), it
starts SCLK DPM through the SMC mailbox. It programs the boot level, the
voltage change time, the activity monitor, thermal throttling at the HTC
limit and the DPM interval, then sets the state's levels and lets the SMU
choose among them. BAPM stays off. UVD/VCE clocks and thermal interrupts
are not done; clock and power gating follow below. Dividers come from ATOM
ComputeMemoryEnginePLL (format 4) and VIDs from the sys-info SCLK table.
Linux programs no deep-sleep dividers on Trinity (see
`DpmSleepDivider`), so neither does the miniport.

One line in the kernel log gives the result:

```text
radeonfb: Aruba DPM on (SMU running), state 2 of 3, 4 levels kHz/vid 200000/0x48 300000/0x40 400000/0x38 497000/0x30 0/0x00, boot 300000, SMC resp 0x1
```

Any parse error, SMU refusal or timeout restores every register it
changed, stops DPM if it had started, and logs `off` with the reason.
The engine clock then stays at the boot state. Set the DWORD
`DisableDpm` to 1 under `Services\radeonfb\Parameters` to skip DPM.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_aruba_dpm.c -o "$TMPDIR/dpm"
"$TMPDIR/dpm"
```

The test builds a synthetic VBIOS and runs the enable on a model of the
MMIO and SMC spaces. It compares the writes with values worked out by
hand from Linux, and checks that each failure leaves every register as
it was. Built with `-DARUBA_DPM_STUB` against a stub, it fails.

## ARUBA GFX clock and power gating

[aruba_gating.c](aruba_gating.c) ports what Linux does for Trinity with
its defaults: GFX clock gating and GFX power gating on, medium-grain clock
gating and dynamic MGPG off. It runs once, after SCLK DPM and before the
KMS subset gets CP0, and only with SCLK DPM on and CP0 kept running by the
probe. It loads `ARUBA_rlc.bin` into the RLC and starts it the way
`evergreen_rlc_resume` does, with the save/restore list
(`tn_rlc_save_restore_register_list`) and the clear state
([clearstate_cayman.h](clearstate_cayman.h)) that `sumo_rlc_init` builds,
in 12 KiB of private VRAM below the CP0 probe's. Then, under the SMU
mutex, it programs `sumo_gfx_clockgating_initialize` and
`trinity_gfx_powergating_initialize` and sets `DYN_GFX_CLK_OFF_EN` and
`DYN_PWR_DOWN_EN` in `SCLK_PWRMGT_CNTL`. CG_CGTT_LOCAL_0/1,
CGTS_SM_CTRL_REG, SMU_S_PG_CNTL and PM_I_CNTL_1 belong to the parts Linux
leaves off and are not written.

After the RLC starts, ring 0's CP_INT_CNTL gets `CNTX_BUSY_INT_ENABLE`
and `CNTX_EMPTY_INT_ENABLE`. Linux sets them whenever it starts the CP,
even with the IH disabled (`evergreen_disable_interrupt_state`); the
miniport has no interrupt handler, so it requires the IH to be off. The
first build without them passed its ring tests with the RLC running but
lost CP0 after the first idle with CG and PG on.

The enable goes in three stages: the RLC, then clock gating, then power
gating. Each is followed by three fences on CP0, each after 10 ms of idle;
the end-of-pipe event needs the GFX block, so each one shows the block
came back. A CG or PG stage that fails is switched off and its registers
put back, keeping the stages before it; a failed RLC stage, or a CP0 that
still does not answer, turns everything off, stops the RLC and restores
every register. A ring that stays dead is halted and the KMS subset stays
off. `ARUBA_GATING.Stage` holds the last stage that passed and
`FailedStage` the one that failed (1 RLC, 2 CG, 3 PG). One line in the
kernel log gives the result:

```text
radeonfb: Aruba GFX gating on (all stages passed), RLC on CG on PG on, stage 3 failed 0, 9 ring tests passed, RLC_CNTL 00000181 SCLK_PWRMGT_CNTL 022f3886 CG_PG_CTRL 0000c350 CG_GIT c350076c
```

A missing or wrong-sized `ARUBA_rlc.bin` (6,144 bytes,
ARUBA_RLC_UCODE_SIZE) is reported at FindAdapter instead, and nothing is
gated. `firmware/firmware.cmake` fetches it with the CP microcode. The
DWORDs `DisableGfxCg` and `DisableGfxPg` set to 1 under
`Services\radeonfb\Parameters` leave either part off; with both, the RLC
is not started.

```sh
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_aruba_gating.c -o "$TMPDIR/gating"
"$TMPDIR/gating"
```

The test runs the start on a model of the MMIO and SMC spaces and of the
RLC. The model gates the block when it has been idle with power gating
armed, saving the listed registers through the save/restore block and
losing them, and stops its clocks when only clock gating is armed. Only
ring 0's context busy/empty signal to a running RLC with the loaded
microcode wakes it; the RLC then brings the registers back and replays the
clear state from the addresses in its header. Each stage's failure and
undo is checked. The test
compares the writes with values worked out by hand from Linux, and checks
that every failure, including a missing or wrong-sized file, leaves the
registers as they were. Built with `-DARUBA_GATING_STUB` against a stub,
it fails.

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
linux-firmware's `radeon/` directory (`ARUBA_rlc.bin`, in the same
directory, is for the GFX gating above). Linux ni.c requires 2,176 dwords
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

The REG_DWORD `Drm` (default 1) keeps CP0 running after the probe passes,
for the KMS subset below. With `Drm` set to 0, the probe halts CP0 and
puts back the registers it found, as it did before the KMS subset existed.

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

## Radeon KMS subset for Mesa (drm/)

[drm/](drm/) is the part of the Linux radeon kernel driver that Mesa's
R600 Gallium driver and radeon winsys use on ARUBA: RADEON_INFO, GEM
create, close, mmap, busy, wait-idle, set-domain and tiling, and RADEON_CS.
It has no per-process GPU virtual memory, so Mesa emits relocations and
the checker patches addresses, as Linux does for Evergreen without VM.
Buffers that ask for GTT only live in system pages behind the GART;
the rest live in VRAM, and a VRAM buffer that does not fit goes to GTT,
as `radeon_gem_object_create` retries it.

- [drm/evergreen_cs.c](drm/evergreen_cs.c) is Linux v6.6
  `evergreen_cs.c` up to `evergreen_cs_parse`, verbatim apart from the
  changes listed in its header. The register tables
  `drm/*_reg_safe.h` were generated with Linux's `mkregtable`.
  [drm/radeon_cs_util.c](drm/radeon_cs_util.c) holds the helpers it
  needs from `r600_cs.c` and `radeon_cs.c`.
- [drm/rdrm.c](drm/rdrm.c) owns buffers per process, resolves
  relocations, runs the checker, submits the indirect buffer on CP0
  through [aruba_cp.c](aruba_cp.c) and tracks fences. Waits are short
  polls. A fence that does not move for 2 s halts CP0 and marks the device
  lost, so further CS calls return `-EDEADLK`.
- [drm/rdrm_info.c](drm/rdrm_info.c) answers RADEON_INFO with the values
  Linux reports after `cayman_gpu_init` on ARUBA.
- [drm/rdrm_proto.h](drm/rdrm_proto.h) is the escape protocol shared
  by the kernel, the display driver and the user-mode shim.

### In the miniport

After a PASS with `Drm` set, the probe hands ring 0 to
[aruba_cp.c](aruba_cp.c) instead of halting the CP. The ring, the
probe's other rings, its configuration and the clear-state preamble it
sent stay in place. The fence is a dword in the probe's private writeback
page. [radeon_drm.c](radeon_drm.c) then sets up the rest:

- The IB pool is 8 slots of 64 KiB at the first page past the 32 MiB
  framebuffer window. The kernel maps it.
- The buffer heap runs from the end of the IB pool to the end of BAR0 or
  the start of the ATOM firmware reservation, whichever comes first. On
  the ASUS that is 32.5 to 256 MiB. Buffers are mapped write-combined
  into the process that creates them, with `VideoPortMapMemory`.
- The GART (`gart.c`, after Linux `cayman_pcie_gart_enable`) takes
  516 KiB from the start of the heap: a flat 256 MiB context 0 page table
  and the scratch page that system-aperture misses go to. The GTT sits
  next to VRAM where `radeon_gtt_location` puts it (0xF30000000 on the
  ASUS). It is turned on live: the system aperture first covers VRAM,
  so scanout, the rings and DMA0 keep their physical path, and the L1 TLB
  leaves physical mode last. A GTT buffer is cached, zeroed system pages
  from `MmAllocatePagesForMdlEx`, entered page by page as valid, system,
  snooped, readable and writeable, and mapped cached into its owner with
  `MmMapLockedPagesSpecifyCache`. On close its entries go back to a dummy
  page before the pages are freed. Before any client, a CP0 COPY_DW from
  a GTT page and a MEM_WRITE into it must arrive; otherwise the
  registers are put back and every buffer stays in VRAM. DMA0 checks VM
  context 0 against the driver's own GART. `Parameters\Gart` (REG_DWORD,
  default 1) set to 0 leaves the GART off.
- `IOCTL_RADEON_DRM` passes one request to `drm/rdrm.c` under a mutex.
  The owner of a request is the calling process ID. framebuf.dll forwards
  `ExtEscape(RDRM_ESCAPE)` to the IOCTL in the caller's thread.
- A process notify routine releases a process's buffers when its last
  thread exits, before its address space goes. It waits for the GPU to
  finish with them first.

Without a heap of at least 16 MiB, the IB pool mapping or the notify
routine, the subset stays off. Requests then fail with
`ERROR_DEV_NOT_EXIST` and Mesa falls back to softpipe. The kernel log
shows one of these lines:

```text
radeonfb: GART of 256M at 0xf30000000, table at VRAM +0x2080000
radeonfb: KMS subset ready, IB pool at VRAM +0x2000000, heap 0x2101000-0x10000000, GTT 256M, GB_ADDR_CONFIG 12010001 backend map 10
radeonfb: GART off, the self-test failed
radeonfb: KMS subset off, no VRAM past the window (BAR 33554432, usable 469741568)
```

`test_radeon_drm.c` tests this glue on the host, with the kernel and
video port calls replaced by stubs and the CP model of `test_drm.c`:

```sh
cc -std=c11 -O1 -Wall -Wextra -Werror -Wno-sign-compare -Wno-unused-parameter \
   -Wno-unused-function -Wno-multichar -fsanitize=address,undefined -I. \
   test_radeon_drm.c drm/rdrm.c drm/rdrm_info.c drm/evergreen_cs.c \
   drm/radeon_cs_util.c -o "$TMPDIR/rdrm" && "$TMPDIR/rdrm"
```

It checks the handover and every refusal, which must leave the ring as
it was. It checks the IOCTL and its lock, mappings in the calling process,
a NOP command stream on ring 0, and cleanup on exit. Process creation,
other processes and a second exit must leave the buffers alone. For the
GART, the CP model reaches system pages through the table the driver
wrote: the register values, the self-test, GTT buffers in scattered pages,
their mappings and their release are checked, and every way the GART
cannot come up (no pages, no table mapping, a short allocation, no room,
VRAM elsewhere, a GPU that misses the pages, a hung CP) must leave the VM
registers and system memory as they were. `test_drm.c` runs every
captured Mesa stream with its GTT buffers behind an identity GART.

On the ASUS (boot 50, with the ntoskrnl fix that makes
`MmAllocatePagesForMdlEx` pages map with the cache type asked for):
glReadPixels 512x512 went from 14.8 MB/s (staging in write-combined
VRAM) to 542 MB/s, glTexSubImage2D runs at 718 MB/s, `gl-compare`
matches 19 of 19 scenes, `aruba-gl` passes with 1.5 MiB in GTT, and
`wglgears -verify` has no mismatches at 59.6 FPS.
`test_aruba.c` checks that only a passing probe keeps CP0 running, and
that a CP halted during the readback is not handed over.

### OpenGL through Mesa R600

[mesa/build.sh](mesa/build.sh) cross-builds rosmesa.dll with the R600 and
Softpipe Gallium drivers from the pinned Mesa 25.0.7 archive and the
patches in [mesa/patches](mesa/patches). Mesa's radeon winsys calls
libdrm; [mesa/rosdrm/rosdrm.c](mesa/rosdrm/rosdrm.c) answers those calls
with `ExtEscape(RDRM_ESCAPE)` on a display DC, one request per call. It
copies the data behind the Linux structures' user pointers into the
request, and returns Linux error numbers as errno. `mmap` hands back the
address GEM_MMAP returned, and `munmap` releases it. WGL tries R600 first
when STATS says the subset is ready and not lost, and uses Softpipe
otherwise, or when `LIBGL_ALWAYS_SOFTWARE` is set. `GALLIUM_DRIVER`
names one driver. R600 frames reach the screen on the GPU (see
"GPU presentation" below); where that is refused, they are read back
and drawn with `SetDIBitsToDevice`. The same DLL serves Nouveau and the
other Mesa display drivers, which refuse the escapes.

```sh
mesa/build.sh "$TMPDIR/radeon-mesa"
DISPLAY=:10 mesa/test-wine.sh ../../../../build_nt10 "$TMPDIR/radeon-mesa/rosmesa.dll" 60
```

`test-wine.sh` runs both under Wine against
[mesa/rosdrm/model.c](mesa/rosdrm/model.c), a DLL that answers the
requests with `drm/rdrm.c`, the checker and `aruba_cp.c`, laid out like
the ASUS, on the CP model of `test_pm4.h`. First
[mesa/rosdrm/test_rosdrm.c](mesa/rosdrm/test_rosdrm.c) checks the libdrm
calls one by one. Then [mesa/aruba-gl.c](mesa/aruba-gl.c) creates a
context through the ReactOS opengl32.dll, draws a triangle, swaps the
given number of frames and compares the subset's counters before and
after. The model executes no shaders, so the pixels it reads back are not
checked there. A run ends with:

```text
GL_RENDERER AMD ARUBA (DRM 2.50.0)
RDRM after: ready 1 lost 0 submitted 123 rejected 0 fence 123/123 buffers 25 owners 1 ...
PASS r600 on ARUBA: 122 command streams accepted and fenced
rosdrm model: CS submitted 123 refused 0, fence 123/123, lost 0, IBs 123, packets 27461, draws 184, CP faults 0, checker lines 0
```

"last error 22 cmd 0x27" is RADEON_INFO_MAX_SH_PER_SE, which the winsys
always asks for and which Linux also refuses before SI.

On the ASUS, boot an amd64 image (it carries rosmesa.dll), and copy aruba-gl.exe
(built by `x86_64-w64-mingw32-gcc aruba-gl.c -lopengl32 -lgdi32 -luser32`)
to the box. `aruba-gl 300` prints the renderer, checks that the triangle
read back is red on blue, and requires every frame's command streams to
be accepted and fenced. It exits 2 with the counters if R600 was not
chosen. `wglgears -info -verify` then reports the renderer it ran on.

### GPU presentation

[mesa/patches/0003-windows-r600-gpu-present.patch](mesa/patches/0003-windows-r600-gpu-present.patch)
makes a swap two GPU copies and no CPU work:

1. Mesa copies the back buffer (2D tiled) into a linear buffer of the KMS
   subset, one per back buffer and window, and flushes.
2. `ExtEscape(RDRM_PRESENT_ESCAPE)` on the window's DC hands the display
   driver the window, the buffer's handle, pitch and size.
   [framebuf/present.c](../../displays/framebuf/present.c) cuts the
   client rectangle to the window's visible rectangles and sends
   `RDRM_CMD_PRESENT` in the caller's process. `drm/rdrm.c` checks that
   the caller owns the buffer, that it is linear and that every rectangle
   lies inside it, and waits for its fence. `RadeonDmaPresent` in
   [dma.c](dma.c) copies the rows into the primary on DMA0 and waits.

The display driver learns the visible rectangles from a WNDOBJ, which
Mesa asks for once per buffer with `ExtEscape(WNDOBJ_SETUP)`, as XDDM
OpenGL drivers do. win32k updates it under the display's device lock,
which the present escape also holds, so a present never paints over a
window GDI has just drawn on top. `RDRM_CMD_PRESENT` through
`RDRM_ESCAPE` is refused: it would bypass that clip.

A WNDOBJ belongs to one PDEV. When the window is destroyed, or a mode
change replaces the PDEV, win32k sends `WOC_DELETE` to the driver and
frees the WNDOBJ itself. The present escape of the next PDEV then
answers `RDRM_PRESENT_SETUP` for the window it does not know, and Mesa
sets the window up again and presents, without a restart. `aruba-gl N
modes` checks this across mode changes, with the count of win32k's
WNDOBJs (pool tag `Gwnd`).

GDI draws into framebuf's shadow, which the GPU does not write. The
presented rectangles are listed as stale in the shadow (at most 16, else
merged), and each hooked drawing call first copies the stale part of
what it draws on or reads from back from the framebuffer. Reading the
screen (`GetPixel`, `BitBlt` from the screen DC) therefore sees the
frame.

`test_drm.c` checks the request's refusals and the fence wait,
`test_radeon_drm.c` the call into the miniport, and `test_aruba.c` the
DMA0 copy and, through the real present.c and shadow.c on the DMA0
model, a clipped window, retries, refusals, batches of rectangles, and
GDI reading, moving and drawing over a presented frame. On the ASUS,
`aruba-gl` checks the screen with `GetPixel` and `BitBlt` before and
after a window covers part of its own, and that every swap was a GPU
present. While GDI draws the pointer itself (a shape the cursor plane
declined), the present escape answers 0 and Mesa falls back to the
readback, which GDI draws around the pointer; `aruba-gl FRAMES color`
checks this (see [Hardware pointer](#hardware-pointer)).

On the ASUS (boot 46), `wglgears -uncapped -verify` passes with no
mismatches. `-uncapped` also sets a swap interval of 0; with Mesa's
default interval of 1 every size runs at about 63 FPS.

| wglgears -uncapped | read back + SetDIBitsToDevice | GPU present |
|--------------------|-------------------------------|-------------|
| 300 x 300          | 35.4 FPS                      | 516 FPS     |
| 700 x 700          | 7.1 FPS                       | 247 FPS     |

On the box, "last error 16 cmd 0x24" after a run is GEM_WAIT_IDLE answering
EBUSY, which Mesa retries until the buffer is idle, as with Linux.

### R600 against Softpipe

[mesa/gl-compare.c](mesa/gl-compare.c) renders a set of 128 x 128 scenes
once with R600 and once with Softpipe, each in a child process with
`GALLIUM_DRIVER` set, reads them back from the back buffer and compares
them pixel by pixel. The scenes cover flat and smooth shading, lines and
points, nearest, linear and repeating textures, other texture formats,
sub-image updates and copies from the frame buffer, mipmaps chosen by
level and blended between levels and generated ones, blending, depth,
stencil, scissor, culling, polygon offset, alpha test, fog, GLSL with
vertex and index buffers and with two samplers and `discard`, vertex
buffers with fixed function, and a framebuffer object with a depth
buffer. A pixel matches if each channel is within the scene's tolerance
(lines: or a neighbour's); a scene passes with at most 0.2% unmatched
pixels. `-keep DIR` writes both images of each scene as PPM files.

```sh
x86_64-w64-mingw32-gcc -O1 -Wall -Wextra -Werror mesa/gl-compare.c -o gl-compare.exe \
    -lopengl32 -lgdi32 -luser32
```

On the ASUS (boot 46), all 19 scenes match, most within one step per
channel. Two kinds of first-run differences turned out to be allowed by
GL, and the scenes were changed so that they no longer depend on them:
the level of detail in a perspective plane, which GL lets implementations
approximate (R600's level boundaries curve, Softpipe's are straight), and
which pixels a line covers. The scenes now draw mipmaps on axis-aligned
quads with exact scales, and compare lines against neighbouring pixels.
Run it from a writable directory (luagent's `R:\Temp`); the children's
images go to the temporary directory.

Mesa's stock winsys enables SDMA on every Evergreen chip.
[mesa/patches/0001-radeon-winsys-dma-ring-working.patch](mesa/patches/0001-radeon-winsys-dma-ring-working.patch)
makes it ask RADEON_INFO_RING_WORKING first. radeonfb answers 0 for DMA.

[mesa/capture/capture.sh](mesa/capture/capture.sh) builds pinned Mesa
25.0.7 for Linux with a drm-shim that answers through `rdrm_info.c`.
It runs the scenes in [mesa/capture/scenes.c](mesa/capture/scenes.c),
which are a clear and triangle, three glxgears frames and a texture
upload. The shim writes every submitted CS.
[mesa/capture/streams.py](mesa/capture/streams.py) turns them into
[mesa/aruba_streams.h](mesa/aruba_streams.h).

```sh
mesa/capture/capture.sh "$TMPDIR/r600hw"
python3 mesa/capture/streams.py "$TMPDIR/r600hw/capture" tri gears tex > mesa/aruba_streams.h
cc -std=c11 -O1 -Wall -Wextra -Werror -Wno-sign-compare -Wno-unused-parameter \
   -fsanitize=address,undefined -I. test_drm.c drm/rdrm.c drm/rdrm_info.c \
   drm/evergreen_cs.c drm/radeon_cs_util.c -o "$TMPDIR/drm" && "$TMPDIR/drm"
python3 test_drm_fuzz.py "$TMPDIR/fuzz" > mesa/aruba_crafted.h
python3 test_drm_mutate.py "$TMPDIR/mutate"
```

`test_drm.c` replays every captured stream through GEM_CREATE, CS, the
ring and the CP model. An independent oracle checks each patched dword: it
must be a relocated address that lies inside a buffer named by the
packet's relocations. The test also sends crafted streams that must be
refused before they reach the ring. These use forbidden or out-of-range
registers, PACKET0 and PACKET1, privileged and unknown opcodes, and
truncated packets. They also cover IBs that are empty or too large,
relocations that are out of range, malformed, foreign or CPU-domain,
VM flags, the DMA ring, and colour buffers, textures and
SURFACE_SYNC ranges larger than their buffer. Other tests cover fences,
IB slot reuse, closing a busy buffer, hang timeout and halt, process exit,
and a CP that will not halt. `test_drm_mutate.py` disables each `if`
condition in turn and checks that the test fails.

The checks in `evergreen_cs.c` are too many to write by hand.
`test_drm_fuzz.py` makes about half a million single changes to the
captured streams: bit flips and boundary values in every IB dword, other
buffer sizes, and other CS flags. It also changes every dword
of the `Snippets` in `test_drm.c`. Those are valid packets and state that
Mesa does not send on ARUBA, such as CP_DMA, COPY_DW, streamout,
predication, indirect draws and dispatches, and stencil and 3D, mipmapped
and MSAA textures. It builds the checker once per mutant and keeps the
fewest changed streams that tell every killable mutant apart from the real
checker. The result is [mesa/aruba_crafted.h](mesa/aruba_crafted.h), which
lists the mutants no case reaches. The fuzzing found a divide by zero in
Linux's `evergreen_cs_track_validate_cb`: a CB_COLOR*_PITCH outside its
11-bit field wraps the surface width to 0. The port refuses such a pitch.

As in Linux, shader and constant base addresses and index counts are
relocated but not checked against the buffer size, and vertex buffer
sizes are clamped to the buffer. Unlike Linux, a CS must set
KEEP_TILING_FLAGS, as Mesa always does. This leaves the checker's path
that takes tiling from each buffer unused.

The mutation results are as follows.

- `rdrm.c`, `rdrm_info.c` and `aruba_cp.c`: 106 of 106 mutants killed.
- `evergreen_cs.c`: 174 of 232 killed.
- `radeon_cs_util.c`: 13 of 23 killed.

The surviving mutants fall into four groups:
- Branches the device or this port cannot reach: the per-buffer tiling
  path, chip family tests, `nomm` and log-only branches.
- Packet count checks on packets that need a relocation, where a wrong
  count also loses the relocation.
- Checks after a format or bounds check that already refused the input.
- Surface checks for states no captured stream comes near: 2D-tiled
  colour buffers, linear HTILE, separate stencil and depth tile surfaces,
  and texture alignment and mip chains.
