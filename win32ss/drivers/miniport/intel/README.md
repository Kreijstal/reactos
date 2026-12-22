# intelfb: Intel HD Graphics (Broadwell, Gen8)

A video port miniport for the GPUs of Broadwell CPUs, developed for the
HD Graphics 5500 (8086:1616) of an HP laptop. It works with the stock
framebuf.dll display driver.

- Panel (eDP on DDI A): takes over the picture the firmware left, or powers
  the panel, trains the link and sets the mode itself. Lower resolutions are
  scaled by the panel fitter. Backlight and display power management.
- One external monitor (HDMI or DisplayPort) mirrors the panel, and is
  followed when it is plugged in or out. Interrupts stay off: a thread looks
  at the hotplug pins once a second.
- Hardware pointer for ARGB shapes. GDI draws pointers that invert.
- The blitter copies and fills through one execlist context, with polling.
- No 3D yet.

Set the DWORD `DisableAcceleration` to 1 in the device key
(`Services\intelfb\Device0`) to do without the blitter.

| File | |
|---|---|
| intelfb.c | video port interface, resources, modes |
| intel_display.c | outputs, power, backlight, mode setting |
| intel_dp.c | DisplayPort AUX, link training, GMBUS |
| intel_gt.c | global GTT and blitter |
| intel_vbt.c | Video BIOS Table, EDID, clocks (host tested) |

Registers and sequences follow the Linux i915 driver.

## Tests

    cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined test_intel.c -o "$TMPDIR/intel" && "$TMPDIR/intel"

Everything else was developed on a QEMU model of the GPU, which Linux's i915
drives without complaint, and which reports sequences that the hardware does
not allow. The driver has not run on a real GPU yet.
