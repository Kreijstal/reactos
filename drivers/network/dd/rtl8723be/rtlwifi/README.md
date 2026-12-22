# Linux rtlwifi, RTL8723BE hardware layer

Imported from Linux `drivers/net/wireless/realtek/rtlwifi` at commit
`a881f0a88e12fc971c84ea699875540ecc3681e0` (the same tree rtw88 was taken
from; GPL-2.0, the SPDX lines and copyrights in each file are upstream's).
`tool/import.py` (next to this file's parent) regenerates every file below
from an upstream tree, applying exactly the changes listed here.

## What is upstream, and how it was changed

Every file: the `#include <linux/...>` / `<net/...>` lines removed.
Otherwise unchanged:

- `rtl8723be/` (all but the module boilerplate of `sw.c`), `rtl8723com/`
  (`main.c`, the module boilerplate, left out), `btcoexist/` (all chips:
  `halbtcoutsrc.c` dispatches to them), `rtl8723ae/dm.h` and
  `rtl8723ae/reg.h` (included by rtl8723com);
- `efuse.c/.h`, `cam.c/.h`, `stats.c/.h`, `core.h`, `base.h`, `ps.h`,
  `pci.h`, `debug.h`, `pwrseqcmd.h`, `rc.h`, `regd.h`.

Changed:

- `wifi.h`: includes `rtl_compat.h`; `pci_mem_start`, `pci_mem_end` and
  `pci_base_addr` are `uintptr_t` (the mapped BAR's virtual address is
  kept in them, and `unsigned long` is 32 bits on LLP64).
- `rtl8723be/table.h`: includes `rtl_compat.h` for `u32`.
- `btcoexist/halbtc8822bwifionly.c`: includes its own header (a function
  is used before its definition).
- `base.c`: without the mac80211 registration (`rtl_init_core` and
  helpers), aggregation sessions, action-frame and SMPS builders, the
  watchdog timer and work-queue callbacks, module init; plus
  `rtl_get_band_2ghz()` and `rtl_watchdog()` for the glue, and one line in
  `rtl_tx_report_handler()` that hands the report to `rtl_glue_tx_report()`.
- `core.c`: only what is not a mac80211 op (`rtl_fw_cb`, the power
  sequence parser, `rtl_cmd_send_packet`, `rtl_dm_diginit`, ...).
- `ps.c`: no inactive power save (IPS), software LPS or P2P NoA parsing.
- `debug.c`: the two print functions only, through `rtl_compat_vprint()`.
- `rtl8723be/sw.c`: no PCI ID table, module parameters or `pci_driver`;
  `rtl8723be_get_hal_cfg()` hands the configuration to the glue.

Not imported: `pci.c`, `usb.c` (the glue stands where `pci.c` does),
`regd.c` (cfg80211 regulatory: the miniport scans channels 1-13), `rc.c`
(mac80211 rate control: the firmware adapts data rates; the glue picks
the lowest rate for management and special frames, as `rc.c` does), the
other chips.

New, ReactOS:

- `rtl_compat.h`, `rtl_compat.c`: the Linux primitives.  The generic ones
  are rtw88's (`../../rtw88/rtw88/rtw_compat.h/.c`, kernel and host
  backends); this adds the slice of mac80211/cfg80211 rtlwifi names
  (`ieee80211_tx_info` laid out as mac80211 lays it out), MMIO accessors,
  DMA mapping and firmware requests that resolve to the glue, and
  tasklets/timers/work that never run.
- `glue.c`: what `core.c` (the mac80211 ops) and `pci.c` (probe, the TX/RX
  rings, the interrupt handler) do upstream, for one station interface;
  every entry point runs the same rtlwifi calls in the same order as the
  function it replaces.
- `rtl8723be_hw.h`: the only header the NDIS side includes.

The driver runs with rtl8723be's `inactiveps`, `swctrl_lps`, `fwctrl_lps`
and `msi` module parameters off and leaves ASPM as the firmware set it:
no power saving yet, legacy interrupt line.

## Syncing with upstream

Run `tool/import.py <linux>/drivers/net/wireless/realtek/rtlwifi rtlwifi`
over a copy, keep `rtl_compat.*`, `glue.c`, `rtl8723be_hw.h` and this
file, and carry anything new upstream needs into the glue;
`tool/host/build-and-run.sh` must still pass.
