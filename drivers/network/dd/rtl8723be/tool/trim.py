#!/usr/bin/env python3
#
# PROJECT:     ReactOS Realtek RTL8723BE Wi-Fi Driver
# LICENSE:     GPL-2.0-or-later
# PURPOSE:     Remove named functions from a C file (for tool/import.py)
# COPYRIGHT:   Copyright 2026 ReactOS contributors
#
"""trim.py FILE NAME... : remove top-level C functions (and their prototypes,
the EXPORT_SYMBOL lines after them, and a comment block directly above) by name."""
import re, sys

path, names = sys.argv[1], set(sys.argv[2:])
lines = open(path).read().split('\n')
out = []
i = 0
removed = set()
def is_start(l):
    m = re.match(r'^[A-Za-z_][^;(]*?\b([A-Za-z_0-9]+)\s*\(', l)
    if not m or l.startswith((' ', '\t', '#')):
        return None
    if re.match(r'^(if|while|for|switch|return)\b', l):
        return None
    return m.group(1)
while i < len(lines):
    l = lines[i]
    n = is_start(l)
    if n in names:
        # walk to either ';' (prototype) or '{' line then matching '}' at col 0
        j = i
        while j < len(lines) and not lines[j].rstrip().endswith(';') and '{' not in lines[j]:
            j += 1
        if lines[j].rstrip().endswith(';') and '{' not in lines[j]:
            end = j
        else:
            k = j
            while lines[k] != '}':
                k += 1
            end = k
        # strip a comment block / blank directly above
        while out and (out[-1].startswith((' *', '/*', ' */')) or out[-1].strip().startswith('*/') ) :
            # only strip if the comment block is attached (no blank line)
            # find comment start
            s = len(out) - 1
            while s >= 0 and not out[s].startswith('/*'):
                s -= 1
            if s < 0:
                break
            del out[s:]
            break
        i = end + 1
        while i < len(lines) and re.match(r'^EXPORT_SYMBOL', lines[i]):
            i += 1
        # collapse blank lines
        while i < len(lines) and lines[i] == '' and out and out[-1] == '':
            i += 1
        removed.add(n)
        continue
    out.append(l)
    i += 1
missing = names - removed
if missing:
    sys.exit('not found: ' + ' '.join(sorted(missing)))
open(path, 'w').write('\n'.join(out))
