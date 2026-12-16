#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate mesa/aruba_crafted.h: single changes to the captured Mesa
streams that the checker refuses, chosen so that each check of
evergreen_cs.c and radeon_cs_util.c that some change can reach has one
case that a build without that check accepts.

1. Change every IB dword (bit flips, 0, ~0, +-1, ...), every buffer size
   and the CS flags, and every dword of the packets Mesa does not send
   (Snippets in test_drm.c) appended to a stream; keep the changes the
   checker refuses.
2. Keep a few of each refusal message as the corpus.
3. Build test_drm_fuzz.c once per mutant of test_drm_mutate.py and run
   the corpus; a case the mutant accepts (or crashes on) kills it.
4. Pick the fewest cases that kill every mutant any case kills.

usage: test_drm_fuzz.py WORKDIR > mesa/aruba_crafted.h  (run from this directory)"""
import collections
import os
import re
import subprocess
import sys

import test_drm_mutate

# Sanitized as test_drm.c is, so a mutant that reads out of bounds dies here too.
CFLAGS = ['-std=c11', '-O1', '-w', '-I.', '-fsanitize=address,undefined', '-fno-sanitize-recover=all']
OTHERS = ['drm/rdrm.c', 'drm/rdrm_info.c', 'drm/evergreen_cs.c', 'drm/radeon_cs_util.c']
TARGETS = ['drm/evergreen_cs.c', 'drm/radeon_cs_util.c']
PER_KEY = 3
SWEEP = {21: {1: 0x8000}, 22: {1: 0x28000}}  # snippet: {dword: register range start}
COPY_DW_REGS = {15: (12, 14)}  # snippet: dwords holding a register index


def safe_regs():
    """Registers the Cayman table lets through without a check."""
    text = open('drm/cayman_reg_safe.h').read()
    words = [int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{8})', text)]
    return words, lambda r: (r >> 7) < len(words) and not (words[r >> 7] >> ((r >> 2) & 31)) & 1


def streams():
    text = open('mesa/aruba_streams.h').read()
    ibs = {m.group(1): [int(x, 16) for x in re.findall(r'0x([0-9a-f]{8})u', m.group(2))]
           for m in re.finditer(r'static const unsigned ArubaIb_(\w+)\[\d+\] = \{(.*?)\};', text, re.S)}
    relocs = {m.group(1): [[int(v, 0) for v in r.split(',')] for r in re.findall(r'\{([^{}]+)\},', m.group(2))]
              for m in re.finditer(r'static const ARUBA_STREAM_RELOC ArubaRelocs_(\w+)\[\d+\] = \{(.*?)\};',
                                   text, re.S)}
    table = re.search(r'ArubaStreams\[\] = \{(.*?)\n\};', text, re.S).group(1)
    names = re.findall(r'ArubaIb_(\w+), ', table)
    return [(n, ibs[n], relocs[n]) for n in names]


def changes(v):
    values = {0, 0xffffffff, (v + 1) & 0xffffffff, (v - 1) & 0xffffffff,
              (v << 1) & 0xffffffff, v | 0xff, (v + 0x1000) & 0xffffffff,
              (v + 0x100000) & 0xffffffff, 0x7fffffff}
    values |= {v ^ (1 << b) for b in range(32)}
    values.discard(v)
    return sorted(values)


def candidates(all_streams, snippets):
    words, safe = safe_regs()
    limit = len(words) * 128
    regs = range(0, limit + 0x100, 4)
    for n, (stream, body) in enumerate(snippets):
        for i, v in enumerate(body):
            xs = set(changes(v))
            if i in SWEEP.get(n, {}):
                start = SWEEP[n][i]
                # safe registers outside the packet's range, a few per 64 KiB
                picked = collections.Counter()
                for r in regs:
                    if safe(r) and not start <= r < start + 0x1000 and picked[r >> 16] < 3:
                        picked[r >> 16] += 1
                        xs.add(((r - start) & 0xffffffff) >> 2)
            if i in COPY_DW_REGS.get(n, ()):
                picked = collections.Counter()
                for r in regs:
                    if not safe(r) and picked[r >> 16] < 3:
                        picked[r >> 16] += 1
                        xs.add(r >> 2)
                xs |= {limit >> 2, (limit >> 2) + 1, 0x3fffffff}
            xs.discard(v)
            for x in sorted(xs):
                yield stream, 3, n << 16 | i, x
        for x in (4096, 8192, 0x10000, 0x40000, (1 << 20) - 4096):
            yield stream, 3, n << 16 | 0xfffe, x
    for s, (name, ib, relocs) in enumerate(all_streams):
        for i, v in enumerate(ib):
            for x in changes(v):
                yield s, 0, i, x
        for i, r in enumerate(relocs):
            size = r[4]
            for x in {4096, max(4096, (size // 2) & ~4095), max(4096, size - 4096)}:
                if x != size:
                    yield s, 1, i, x
        for x in (0, 2, 0xffffffff):
            yield s, 2, 0, x


def build(work, mutated=None, text=None):
    objs = []
    for src in OTHERS + ['test_drm_fuzz.c']:
        obj = os.path.join(work, 'fuzz_' + os.path.basename(src) + '.o')
        if src == mutated:
            tmp = os.path.join(work, 'fuzz_mutant_' + os.path.basename(src))
            open(tmp, 'w').write('#line 1 "%s"\n' % src + text)
            obj += '.mut.o'
            subprocess.run(['cc', *CFLAGS, '-Idrm', '-c', tmp, '-o', obj], check=True, capture_output=True)
        elif not os.path.exists(obj):
            subprocess.run(['cc', *CFLAGS, '-c', src, '-o', obj], check=True)
        objs.append(obj)
    exe = os.path.join(work, 'fuzz_mutant' if mutated else 'fuzz')
    subprocess.run(['cc', *CFLAGS, *objs, '-lm', '-o', exe], check=True, capture_output=True)
    return exe


def verdicts(exe, cases):
    """Verdict per case; a crash or hang counts as 'C' for that case."""
    out, start = [], 0
    while start < len(cases):
        data = ''.join('%d %d %d %d\n' % c for c in cases[start:])
        try:
            p = subprocess.run([exe], input=data.encode(), capture_output=True, timeout=600)
            lines = p.stdout.decode(errors='replace').splitlines()
            ok = p.returncode == 0
        except subprocess.TimeoutExpired as e:
            lines = (e.stdout or b'').decode(errors='replace').splitlines()
            ok = False
        out += lines[:len(cases) - start]
        start += len(lines)
        if not ok and start < len(cases):
            out.append('C')
            start += 1
    return out


def main():
    work = sys.argv[1]
    os.makedirs(work, exist_ok=True)
    for name in os.listdir(work):
        if name.startswith('fuzz_') and name.endswith('.o'):
            os.unlink(os.path.join(work, name))  # objects of an older tree
    all_streams = streams()
    base = build(work)
    snippets = [(int(line.split()[0]), [int(w) for w in line.split()[1:]]) for line in
                subprocess.run([base, '--snippets'], check=True, capture_output=True).stdout.decode().splitlines()]
    plain = [(s, 3, n << 16 | 0xffff, 0) for n, (s, w) in enumerate(snippets)]
    assert verdicts(base, plain) == ['A'] * len(plain), 'a snippet is refused as written'
    cases = list(candidates(all_streams, snippets))
    v = verdicts(base, cases)
    assert 'C' not in v, 'the real checker crashed'
    # A few refusals per message, per snippet dword and per kind of change;
    # the snippets as written are kept as cases that must be accepted.
    by_key = collections.defaultdict(list)
    for c, r in zip(cases, v):
        if r.startswith('R'):
            where = (c[2] >> 16, c[2] & 0xffff) if c[1] == 3 else c[1]
            by_key[(where, r)].append(c)
    corpus = [c + (0x80,) for c in plain]
    for key in sorted(by_key, key=str):
        group = by_key[key]
        where = key[0]
        if isinstance(where, tuple) and (where[1] in SWEEP.get(where[0], {}) or
                                         where[1] in COPY_DW_REGS.get(where[0], ())):
            corpus += [c + (0,) for c in group]  # every register tried
            continue
        step = max(1, len(group) // PER_KEY)
        corpus += [c + (0,) for c in group[::step][:PER_KEY]]
    print('/* %d changes tried, %d refused, %d keys, corpus %d */' %
          (len(cases), sum(r.startswith('R') for r in v), len(by_key), len(corpus)), file=sys.stderr)

    kills, unkilled = {}, []
    for path in TARGETS:
        text = open(path).read()
        for line, what, mutant in test_drm_mutate.mutants(path, text):
            try:
                exe = build(work, path, mutant)
            except subprocess.CalledProcessError:
                continue
            mv = verdicts(exe, [c[:4] for c in corpus])
            # killed when it refuses an accepted case or accepts (or dies on) a refused one
            k = {i for i, r in enumerate(mv) if r == 'C' or (r == 'A') != bool(corpus[i][4])}
            key = '%s:%d %s' % (path, line, ' '.join(what.split())[:80])
            if k:
                kills[key] = k
            else:
                unkilled.append(key)
            print('%s %s' % ('killed' if k else 'none  ', key), file=sys.stderr, flush=True)

    chosen, left = [], dict(kills)
    while left:
        best = max(range(len(corpus)), key=lambda i: sum(i in k for k in left.values()))
        chosen.append(best)
        left = {m: k for m, k in left.items() if best not in k}
    print('/* SPDX-License-Identifier: MIT')
    print(' * Generated by test_drm_fuzz.py from mesa/aruba_streams.h; do not edit.')
    print(' * Single changes to captured Mesa streams that the checker refuses.')
    print(' * {stream, kind, index, value}: kind 0 sets IB dword index, 1 makes the')
    print(' * buffer of relocation index that many bytes, 2 sets the CS flags, 3')
    print(' * appends Snippets[index >> 16] of test_drm.c with one change.')
    print(' * Kind | 0x80: must be accepted.')
    print(' * %d of %d checker mutants are killed by one of these; the rest' % (len(kills), len(kills) + len(unkilled)))
    print(' * cannot be reached by a single change:')
    for key in unkilled:
        print(' *   %s' % key.replace('*/', '* /'))
    print(' */')
    print('#pragma once')
    print('static const ARUBA_CRAFTED ArubaCrafted[] = {')
    for i in sorted(chosen, key=lambda i: corpus[i]):
        s, kind, index, value, accept = corpus[i]
        print('    {%d, 0x%x, 0x%x, 0x%x}, /* %s */' % (s, kind | accept, index, value, all_streams[s][0]))
    print('};')


if __name__ == '__main__':
    main()
