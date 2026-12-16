#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Mutation test of test_drm.c: disable one check at a time and require
the test to fail. A check is the condition of an `if`, which is made
never true; in rdrm_info.c each answered value is also changed.
usage: test_drm_mutate.py WORKDIR [file...]   (run from this directory)"""
import os
import re
import subprocess
import sys

CFLAGS = ['-std=c11', '-O1', '-g', '-w', '-I.', '-fsanitize=address,undefined',
          '-fno-sanitize-recover=undefined']
SOURCES = ['drm/rdrm.c', 'drm/rdrm_info.c', 'drm/evergreen_cs.c', 'drm/radeon_cs_util.c']
TARGETS = ['drm/rdrm.c', 'drm/rdrm_info.c', 'aruba_cp.c', 'drm/evergreen_cs.c',
           'drm/radeon_cs_util.c']


def conditions(text):
    """(start, end) of every `if (...)` condition, parentheses included."""
    for m in re.finditer(r'\bif\s*\(', text):
        depth, i = 0, m.end() - 1
        while True:
            depth += {'(': 1, ')': -1}.get(text[i], 0)
            i += 1
            if not depth:
                break
        yield m.end() - 1, i


def comment_spans(text):
    return [(m.start(), m.end()) for m in re.finditer(r'/\*.*?\*/|//[^\n]*', text, re.S)]


def mutants(path, text):
    spans = comment_spans(text)
    skip = lambda p: any(a <= p < b for a, b in spans)
    if os.environ.get('MUTATE_CONTROL'):  # the harness must let a no-op through
        yield 0, 'control', text + '\n'
        return
    for a, b in conditions(text):
        if not skip(a):
            yield text.count('\n', 0, a) + 1, text[a:b], text[:a] + '(0)' + text[b:]
    if path.endswith('rdrm_info.c'):
        for m in re.finditer(r'(Value = |return )([^;\n]+);', text):
            if not skip(m.start()):
                yield (text.count('\n', 0, m.start()) + 1, m.group(0),
                       text[:m.start(2)] + '(%s) ^ 1' % m.group(2) + text[m.end(2):])


def build(work, mutated, text):
    objs = []
    for src in SOURCES:
        obj = os.path.join(work, os.path.basename(src) + '.o')
        if src == mutated:
            tmp = os.path.join(work, 'mutant_' + os.path.basename(src))
            open(tmp, 'w').write('#line 1 "%s"\n' % src + text)
            subprocess.run(['cc', *CFLAGS, '-I' + os.path.dirname(os.path.abspath(src)), '-c', tmp,
                            '-o', obj + '.mut.o'], check=True, capture_output=True)
            obj += '.mut.o'
        objs.append(obj)
    main_src = 'test_drm.c'
    main_obj = os.path.join(work, 'test_drm.c.o')
    if mutated == 'aruba_cp.c':
        tmp = os.path.join(work, 'mutant_test_drm.c')
        src = open(main_src).read().replace('#include "aruba_cp.c"',
                                            '#include "%s"' % os.path.join(work, 'mutant_aruba_cp.c'))
        open(os.path.join(work, 'mutant_aruba_cp.c'), 'w').write(text)
        open(tmp, 'w').write(src)
        subprocess.run(['cc', *CFLAGS, '-I' + os.getcwd(), '-c', tmp, '-o', main_obj + '.mut.o'],
                       check=True, capture_output=True)
        main_obj += '.mut.o'
    exe = os.path.join(work, 'mutant')
    subprocess.run(['cc', *CFLAGS, main_obj, *objs, '-lm', '-o', exe], check=True, capture_output=True)
    return exe


def main():
    work = sys.argv[1]
    targets = sys.argv[2:] or TARGETS
    os.makedirs(work, exist_ok=True)
    for src in SOURCES + ['test_drm.c']:
        subprocess.run(['cc', *CFLAGS, '-c', src, '-o', os.path.join(work, os.path.basename(src) + '.o')],
                       check=True)
    for path in targets:
        text = open(path).read()
        killed, survived, broken = 0, [], 0
        for line, what, mutant in mutants(path, text):
            try:
                exe = build(work, path, mutant)
            except subprocess.CalledProcessError as e:
                if not broken:
                    print('  first build failure %s:%d: %s' % (path, line, e.stderr.decode()[-300:]))
                broken += 1  # does not compile: not a check
                continue
            try:
                r = subprocess.run([exe], capture_output=True, timeout=60).returncode
            except subprocess.TimeoutExpired:
                r = -1
            if r:
                killed += 1
            else:
                survived.append((line, ' '.join(what.split())))
        print('%s: %d killed, %d survived, %d did not build' % (path, killed, len(survived), broken),
              flush=True)
        for line, what in survived:
            print('  survived %s:%d %s' % (path, line, what[:110]), flush=True)


if __name__ == '__main__':
    main()
