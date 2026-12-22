#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Parse run_box.sh result logs into a CSV (default) or totals (--totals).

CSV columns: module,test,executed,todo,failures,skipped,rc,seconds,status
status: ok | FAIL | CRASH (rc!=0 and no failures counted) | TIMEOUT |
        BOX-CRASH | NOSUMMARY (rc 0 but no summary line)
"""
import csv, os, re, sys

SUM = re.compile(r'(\d+) tests executed \((\d+) marked as todo, (?:\d+ as flaky, )?(\d+) failures?\), (\d+) skipped')
RC = re.compile(r'#RC (\S+)(?: (\d+)s)?')


def parse(path):
    name = os.path.basename(path)[:-4]
    module, _, test = name.partition('__')
    text = open(path, encoding='latin-1').read()
    ex = todo = fail = skip = 0
    found = False
    for m in SUM.finditer(text):
        found = True
        ex += int(m[1]); todo += int(m[2]); fail += int(m[3]); skip += int(m[4])
    m = list(RC.finditer(text))
    rc, secs = (m[-1][1], m[-1][2] or '') if m else ('?', '')
    if rc in ('TIMEOUT', 'BOX-CRASH', 'NOLIST'):
        status = rc
    elif fail:
        status = 'FAIL'
    elif rc != '0':
        status = 'CRASH'
    elif not found:
        status = 'NOSUMMARY'
    else:
        status = 'ok'
    return dict(module=module, test=test, executed=ex, todo=todo, failures=fail,
                skipped=skip, rc=rc, seconds=secs, status=status)


def main():
    args = sys.argv[1:]
    totals = '--totals' in args
    args = [a for a in args if a != '--totals']
    d = args[0]
    rows = [parse(os.path.join(d, f)) for f in sorted(os.listdir(d)) if f.endswith('.log')]
    if not totals:
        w = csv.DictWriter(sys.stdout, fieldnames=list(rows[0]) if rows else ['module'])
        w.writeheader()
        w.writerows(rows)
        return
    mods = {}
    for r in rows:
        t = mods.setdefault(r['module'], dict(tests=0, executed=0, failures=0, skipped=0,
                                              ok=0, bad=0))
        t['tests'] += 1
        for k in ('executed', 'failures', 'skipped'):
            t[k] += r[k]
        t['ok' if r['status'] == 'ok' else 'bad'] += 1
    print('| module | tests | clean | not clean | executed | failures | skipped |')
    print('|---|---:|---:|---:|---:|---:|---:|')
    T = dict(tests=0, executed=0, failures=0, skipped=0, ok=0, bad=0)
    for m, t in sorted(mods.items()):
        print(f"| {m} | {t['tests']} | {t['ok']} | {t['bad']} | {t['executed']} | {t['failures']} | {t['skipped']} |")
        for k in T:
            T[k] += t[k]
    print(f"| **total** | {T['tests']} | {T['ok']} | {T['bad']} | {T['executed']} | {T['failures']} | {T['skipped']} |")
    print()
    print('Not clean:')
    for r in rows:
        if r['status'] != 'ok':
            print(f"  {r['module']}:{r['test']} {r['status']} failures={r['failures']} rc={r['rc']}")


main()
