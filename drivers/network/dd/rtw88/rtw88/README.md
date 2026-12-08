# Linux rtw88, RTL8821C hardware layer

Imported from Linux `drivers/net/wireless/realtek/rtw88` at commit
`a881f0a88e12fc971c84ea699875540ecc3681e0` (GPL-2.0 OR BSD-3-Clause; the
SPDX lines and copyrights in each file are upstream's).

## What is upstream, and how it was changed

Kept with only the `#include <linux/...>` / `<net/...>` lines removed:
`reg.h`, `rtw8821c.c/.h`, `rtw8821c_table.c/.h`, `efuse.c/.h`, `sec.c/.h`,
`mac.c/.h`, `phy.c/.h`, `coex.c/.h`, `bf.h`, `ps.h`, `wow.h`, `sar.h`,
`led.h`, `debug.h`, `hci.h`, `regd.h`, `fw.h`, `rx.h`, `tx.h` (`mac.c`
and `main.c` include `sdio.h` after `debug.h`).

Trimmed (functions that only serve mac80211 removed, nothing else changed):

- `main.c`: no wiphy/band/rate tables, no work items, no recovery or
  station-iteration code; `rtw_core_init()` takes the firmware image
  instead of calling `request_firmware_nowait()`, and does not invent a
  MAC address when the efuse has none.
- `main.h`: includes `rtw_compat.h`; `rtwtxq_to_txq()`/`rtwvif_to_vif()`
  removed; three glue prototypes appended.
- `fw.c`: no reserved-page builders, beacon/PNO/hardware-scan code; the CCX
  transmit report and RA report go to `glue.c`.
- `tx.c`: descriptor filling only.  `rx.c`: descriptor parsing only, with
  `rtw_rx_addr_match()` provided by `glue.c`.
- `regd.c`: no cfg80211 notifier; `rtw_regd_init()` applies the efuse
  country, or worldwide.
- `bf.c`: no association hooks.  `util.c`/`util.h`: the vif/station
  iterators are `glue.c`'s (one interface, at most one peer).
- `sdio.h`: register definitions only.

New, ReactOS:

- `rtw_compat.h/.c`: the Linux primitives the above use (types, bitfields,
  locks, completions, delays, `read_poll_timeout`, `sk_buff`, the few
  802.11 header helpers), with a kernel and a host backend.
- `glue.c`: what `mac80211.c` and `usb.c` do upstream, for one station
  interface: the `rtw_hci_ops` over the miniport's USB bus, and the calls
  in `rtw88_hw.h`, each running the same rtw88 sequence as the mac80211
  op it replaces.
- `rtw88_hw.h`: the only header the NDIS side includes.

## Syncing with upstream

Diff the kept files against the new upstream and carry the changes over;
`tool/host/build-and-run.sh` must still pass (it runs every file here
against the chip model, including the firmware download).
