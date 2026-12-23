# intelfb: Intel HD Graphics (Broadwell, Gen8) and Iris Xe (Raptor Lake-P, Gen12)

A video port miniport for the GPUs of Broadwell CPUs, developed for the
HD Graphics 5500 (8086:1616) of an HP laptop. It works with the stock
framebuf.dll display driver.

On the Iris Xe of Raptor Lake-P (8086:a7a0) it keeps the picture and the mode
that the firmware set up, and adds 3D. The list below is about Broadwell.

- Panel (eDP on DDI A): takes over the picture the firmware left, or powers
  the panel, trains the link and sets the mode itself. Lower resolutions are
  scaled by the panel fitter. Backlight and display power management.
- One external monitor (HDMI or DisplayPort) mirrors the panel, and is
  followed when it is plugged in or out. Interrupts stay off: a thread looks
  at the hotplug pins once a second.
- Hardware pointer for ARGB shapes. GDI draws pointers that invert.
- The blitter copies and fills through one execlist context, with polling.

OpenGL works on both, through Mesa's iris in rosmesa.dll. Programs reach the
driver with ExtEscape and a subset of the i915 kernel interface (`drm/`); each
has its own GPU address space. Finished frames are drawn by GDI. Both engines
of the Iris Xe are used, only the render engine on Broadwell. There is no RC6
and no control over the GPU's frequency.

Set the DWORD `DisableAcceleration` to 1 in the device key
(`Services\intelfb\Device0`) to do without the blitter and 3D.

| File | |
|---|---|
| intelfb.c | video port interface, resources, modes |
| intel_display.c | outputs, power, backlight, mode setting |
| intel_dp.c | DisplayPort AUX, link training, GMBUS |
| intel_gt.c | global GTT and blitter |
| intel_exec.c | 3D: starts engines, submits contexts to them, resets them |
| intel_drm.c | 3D: requests, processes, memory |
| drm/idrm_core.c | buffers, address spaces, fences, requests (host tested) |
| drm/idrm_lrc.c | context images and ring commands (host tested) |
| drm/test_gpu.c | tests the 3D interface in ReactOS |
| mesa/ | iris on Windows; built by ../radeon/mesa/build.sh |
| intel_vbt.c | Video BIOS Table, EDID, clocks (host tested) |

Registers and sequences follow the Linux i915 driver.

## Tests

    cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_intel.c -o "$TMPDIR/intel" && "$TMPDIR/intel"

Everything else was developed on a QEMU model of the GPU, which Linux's i915
drives without complaint, and which reports sequences that the hardware does
not allow. As an Iris Xe the model passes batches on to the same GPU of the
host, so there OpenGL draws on real hardware, while the engines, page tables
and the display are the model's. The driver itself has not run on a real GPU.
