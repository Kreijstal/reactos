#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Extract the GF104/GF114 PGRAPH register tables verbatim from Linux nouveau."""
# Regenerates the body of gr_gf100_tables.h (everything after its licence
# header) from a Linux checkout:
#   python3 gr_tables.py linux/drivers/gpu/drm/nouveau/nvkm/engine/gr
# Each table reachable from the roots below is copied verbatim, in source
# order, with "static" added. Used against Linux v6.6.
import re, sys
gr = sys.argv[1]  # .../nvkm/engine/gr
files = ['gf100.c', 'gf104.c', 'ctxgf100.c', 'ctxgf104.c']
blk = re.compile(r'^(?:static )?const struct (gf100_gr_init|gf100_gr_pack)\n(\w+)\[\] = \{\n(.*?)^\};\n', re.M | re.S)
defs, order = {}, []
for f in files:
    src = open(f'{gr}/{f}').read()
    for m in blk.finditer(src):
        kind, name, body = m.groups()
        if name in defs and defs[name][1] != body:
            sys.exit(f'conflicting {name}')
        if name not in defs:
            order.append(name)
        defs[name] = (kind, body, f)
roots = ['gf104_gr_pack_mmio', 'gf100_grctx_pack_hub', 'gf100_grctx_pack_gpc_0',
         'gf100_grctx_pack_gpc_1', 'gf100_grctx_pack_zcull', 'gf104_grctx_pack_tpc',
         'gf100_grctx_pack_icmd', 'gf100_grctx_pack_mthd']
need, todo = set(), list(roots)
while todo:
    n = todo.pop()
    if n in need:
        continue
    need.add(n)
    if defs[n][0] == 'gf100_gr_pack':
        for r in re.findall(r"\{ (\w+)(?:, (?:0x[0-9a-f]+|\d+))? \}", defs[n][1]):
            todo.append(r)
out = []
for n in order:
    if n in need:
        kind, body, f = defs[n]
        out.append(f'/* {f} */\nstatic const struct {kind}\n{n}[] = {{\n{body}}};\n')
print('\n'.join(out))
