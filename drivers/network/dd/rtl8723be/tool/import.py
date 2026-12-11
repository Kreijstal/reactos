#!/usr/bin/env python3
#
# PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
# LICENSE:     GPL-2.0-or-later
# PURPOSE:     Regenerate rtlwifi/ from a Linux tree
# COPYRIGHT:   Copyright 2026 ReactOS contributors
#
"""Recreate drivers/network/dd/rtl8723be/rtlwifi from a Linux tree's
drivers/net/wireless/realtek/rtlwifi.  Usage: import.py UPSTREAM_RTLWIFI DEST"""
import os, re, shutil, subprocess, sys

up, dest = sys.argv[1], sys.argv[2]
trim = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'trim.py')

FILES = ['wifi.h', 'base.c', 'base.h', 'cam.c', 'cam.h', 'core.c', 'core.h',
         'debug.c', 'debug.h', 'efuse.c', 'efuse.h', 'pci.h', 'ps.c', 'ps.h',
         'pwrseqcmd.h', 'rc.h', 'regd.h', 'stats.c', 'stats.h',
         'rtl8723ae/dm.h', 'rtl8723ae/reg.h']
for d in ('rtl8723be', 'rtl8723com', 'btcoexist'):
    for f in sorted(os.listdir(os.path.join(up, d))):
        if f.endswith(('.c', '.h')) and (d, f) != ('rtl8723com', 'main.c'):
            FILES.append(d + '/' + f)

for f in FILES:
    os.makedirs(os.path.dirname(os.path.join(dest, f)) or dest, exist_ok=True)
    shutil.copy(os.path.join(up, f), os.path.join(dest, f))
    p = os.path.join(dest, f)
    s = open(p).read()
    s = re.sub(r'^#include[ \t]*<(linux|net)/[^>]*>\n', '', s, flags=re.M)
    open(p, 'w').write(s)

def edit(f, old, new, count=1):
    p = os.path.join(dest, f)
    s = open(p).read()
    if old not in s:
        sys.exit('%s: edit anchor not found: %r' % (f, old[:60]))
    s = s.replace(old, new, count)
    open(p, 'w').write(s)

def drop(f, *names):
    subprocess.check_call([sys.executable, trim, os.path.join(dest, f)] + list(names))

# wifi.h: the kernel comes from rtl_compat.h
edit('wifi.h', '#include "debug.h"', '#include "rtl_compat.h"\n#include "debug.h"')
# wifi.h: the BAR's virtual address in an integer: unsigned long is 32 bits
# on LLP64 (Windows x64)
for f in ('pci_mem_end', 'pci_mem_start', 'pci_base_addr'):
    edit('wifi.h', '\tunsigned long %s;' % f, '\tuintptr_t %s;' % f)
edit('rtl8723be/table.h', '#define __RTL8723BE_TABLE__H_\n',
     '#define __RTL8723BE_TABLE__H_\n\n#include "../rtl_compat.h"\n')
edit('btcoexist/halbtc8822bwifionly.c', '#include "halbt_precomp.h"\n',
     '#include "halbt_precomp.h"\n#include "halbtc8822bwifionly.h"\t/* ReactOS: used before its definition */\n')

# base.c: no mac80211 registration, aggregation sessions, action frames
drop('base.c', '_rtl_init_hw_ht_capab', '_rtl_init_hw_vht_capab',
     '_rtl_init_mac80211', '_rtl_init_deferred_work', 'rtl_deinit_deferred_work',
     'rtl_init_rfkill', 'rtl_deinit_rfkill', 'rtl_init_core',
     'rtl_make_del_ba', 'process_agg_start', 'rtl_action_proc',
     'rtl_tx_agg_start', 'rtl_tx_agg_stop', 'rtl_rx_agg_start', 'rtl_rx_agg_stop',
     'rtl_tx_agg_oper', 'rtl_watch_dog_timer_callback', 'rtl_fwevt_wq_callback',
     'rtl_c2hcmd_wq_callback', 'rtl_make_smps_action', 'rtl_send_smps_action',
     'rtl_phy_scan_operation_backup', 'rtl_core_module_init', 'rtl_core_module_exit')
p = os.path.join(dest, 'base.c'); s = open(p).read()
s = s[:s.index('MODULE_AUTHOR("lizhaoming')].rstrip() + '\n'
s += '''
/* ReactOS: the 2.4 GHz band, for the glue's wiphy (_rtl_init_mac80211()
 * hands the same table to mac80211 upstream). */
struct ieee80211_supported_band *rtl_get_band_2ghz(void)
{
	return (struct ieee80211_supported_band *)&rtl_band_2ghz;
}

/* ReactOS: one pass of the watchdog work, which the glue runs every
 * RTL_WATCH_DOG_TIME ms in place of the watchdog timer. */
void rtl_watchdog(struct ieee80211_hw *hw)
{
	rtl_watchdog_wq_callback(&rtl_priv(hw)->works.watchdog_wq.work);
}
'''
open(p, 'w').write(s)
edit('base.c', '\ttx_report->last_recv_sn = sn;\n',
     '\ttx_report->last_recv_sn = sn;\n\trtl_glue_tx_report(hw, sn, st == 0);\t/* ReactOS: to the miniport */\n')
p = os.path.join(dest, 'base.h'); s = open(p).read(); i = s.rindex('#endif')
s = s[:i] + '''/* ReactOS: base.c additions, and the glue's hook for firmware TX reports */
struct ieee80211_supported_band *rtl_get_band_2ghz(void);
void rtl_watchdog(struct ieee80211_hw *hw);
void rtl_glue_tx_report(struct ieee80211_hw *hw, u16 sn, bool acked);

''' + s[i:]
open(p, 'w').write(s)

# core.c: the mac80211 ops are glue.c's
drop('core.c', 'rtl_op_start', 'rtl_op_stop', 'rtl_op_tx', 'rtl_op_add_interface',
     'rtl_op_remove_interface', 'rtl_op_change_interface', 'crc16_ccitt',
     '_calculate_wol_pattern_crc', '_rtl_add_wowlan_patterns', 'rtl_op_suspend',
     'rtl_op_resume', 'rtl_op_config', 'rtl_op_configure_filter', 'rtl_op_sta_add',
     'rtl_op_sta_remove', '_rtl_get_hal_qnum', 'rtl_op_conf_tx', 'send_beacon_frame',
     'rtl_update_beacon_work_callback', 'rtl_op_bss_info_changed', 'rtl_op_get_tsf',
     'rtl_op_set_tsf', 'rtl_op_reset_tsf', 'rtl_op_sta_notify', 'rtl_op_ampdu_action',
     'rtl_op_sw_scan_start', 'rtl_op_sw_scan_complete', 'rtl_op_set_key',
     'rtl_op_rfkill_poll', 'rtl_op_flush', 'rtl_op_set_tim')
p = os.path.join(dest, 'core.c'); s = open(p).read()
s = s.replace('#ifdef CONFIG_PM\n\n#endif\n\n', '')
a = s.index('const struct ieee80211_ops rtl_ops = {')
b = s.index('EXPORT_SYMBOL_GPL(rtl_ops);\n') + len('EXPORT_SYMBOL_GPL(rtl_ops);\n\n')
open(p, 'w').write(s[:a] + s[b:])

# ps.c: no inactive PS (IPS), software LPS or P2P
drop('ps.c', '_rtl_ps_inactive_ps', 'rtl_ips_nic_off_wq_callback', 'rtl_ips_nic_off',
     'rtl_ips_nic_on', 'rtl_swlps_beacon', 'rtl_swlps_rf_awake',
     'rtl_swlps_rfon_wq_callback', 'rtl_swlps_rf_sleep', 'rtl_swlps_wq_callback',
     'rtl_p2p_noa_ie', 'rtl_p2p_action_ie', 'rtl_p2p_info')

# debug.c: the print functions only, through the compat printer
p = os.path.join(dest, 'debug.c'); s = open(p).read()
s = s[:s.index('struct rtl_debugfs_priv {')].rstrip() + '\n#endif\n'
open(p, 'w').write(s)
edit('debug.c', '''		struct va_format vaf;
		va_list args;

		va_start(args, fmt);

		vaf.fmt = fmt;
		vaf.va = &args;

		pr_info("%pV", &vaf);

		va_end(args);''', '''		va_list args;

		va_start(args, fmt);
		rtl_compat_vprint(fmt, args);
		va_end(args);''')
edit('debug.c', '''		pr_info("In process \\"%s\\" (pid %i): %s\\n",
			current->comm, current->pid, titlestring);''',
     '''		pr_info("%s\\n", titlestring);''')

# rtl8723be/sw.c: no pci_driver; the glue asks for the configuration
p = os.path.join(dest, 'rtl8723be/sw.c'); s = open(p).read()
s = s[:s.index('static const struct pci_device_id rtl8723be_pci_ids[]')] + \
'''/* ReactOS: there is no pci_driver to register; the glue takes the
 * configuration from here instead of from the PCI ID table. */
const struct rtl_hal_cfg *rtl8723be_get_hal_cfg(void)
{
	return &rtl8723be_hal_cfg;
}
'''
open(p, 'w').write(s)
print('imported %d files' % len(FILES))
