#!/usr/bin/env python3
#
# PROJECT:     ReactOS Realtek rtw88 USB Wi-Fi Driver
# LICENSE:     GPL-2.0-or-later
# PURPOSE:     Regenerate the verbatim part of rtw88/ from a Linux tree
# COPYRIGHT:   Copyright 2026 ReactOS contributors
#
"""Recreate the files of drivers/network/dd/rtw88/rtw88 that are Linux rtw88
with only mechanical changes, from a Linux tree's
drivers/net/wireless/realtek/rtw88.

    import.py UPSTREAM_RTW88 DEST          write the files into DEST
    import.py --check UPSTREAM_RTW88 DEST  only report what differs

Every file listed here is upstream's with its <linux/...>, <net/...> and
<asm/...> includes removed (rtw_compat.h, through main.h, stands for them)
plus the edits below, each of which says why.  The rest of rtw88/ is
trimmed or written by hand; rtw88/README.md lists which is which.
"""
import os, re, sys

# Upstream files kept whole.
VERBATIM = [
    'bf.h', 'coex.c', 'coex.h', 'debug.h', 'efuse.c', 'efuse.h', 'led.h',
    'mac.c', 'mac.h', 'phy.c', 'phy.h', 'ps.h', 'reg.h', 'regd.h', 'rx.h',
    'sar.h', 'sec.c', 'sec.h', 'tx.h', 'wow.h',
    # RTL8821C (RTL8811CU / RTL8821CU)
    'rtw8821c.c', 'rtw8821c.h', 'rtw8821c_table.c', 'rtw8821c_table.h',
    # RTL8814A (RTL8814AU); rtw88xxa.h only for the Jaguar PHY status and
    # MAC timing definitions rtw8814a.c shares with the 8812A/8821A
    'rtw8814a.c', 'rtw8814a.h', 'rtw8814a_table.c', 'rtw8814a_table.h',
    'rtw88xxa.h',
]

INCLUDE = re.compile(r'^#include[ \t]*<(linux|net|asm)/[^>]*>\n', re.M)

# (file, old, new): applied after the include lines are gone.  An anchor
# that is no longer there stops the import, so a changed upstream is
# looked at rather than silently mis-edited.
EDITS = [
]


def generate(up):
    out = {}
    for f in VERBATIM:
        with open(os.path.join(up, f), encoding='utf-8') as fp:
            out[f] = INCLUDE.sub('', fp.read())
    for f, old, new in EDITS:
        if old not in out[f]:
            sys.exit('%s: edit anchor not found: %r' % (f, old[:60]))
        out[f] = out[f].replace(old, new, 1)
    return out


def main(argv):
    check = argv[1:2] == ['--check']
    if check:
        argv = argv[1:]
    if len(argv) != 3:
        sys.exit(__doc__)
    up, dest = argv[1], argv[2]
    differ = 0
    for f, text in generate(up).items():
        p = os.path.join(dest, f)
        if check:
            try:
                with open(p, encoding='utf-8', newline='') as fp:
                    same = fp.read() == text
            except FileNotFoundError:
                same = False
            if not same:
                print('differs: ' + f)
                differ += 1
        else:
            with open(p, 'w', encoding='utf-8', newline='') as fp:
                fp.write(text)
    if check:
        print('%d of %d files differ' % (differ, len(VERBATIM)))
        return 1 if differ else 0
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
