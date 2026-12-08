#!/usr/bin/env python3
# PROJECT:     ReactOS kernel profiler
# LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
# PURPOSE:     Symbolize the output of kprof.exe on the build host
# COPYRIGHT:   Copyright 2026 ReactOS contributors
"""
kprof.py buckets <kprof.txt> [options]
    Symbolize "kprof buckets" counts, and print the functions with the most
    hits.

kprof.py stacks <kprof.kps> [options]
    Symbolize "kprof stacks" samples. Prints the top functions by self and
    inclusive samples, kernel and user mode apart, and with --folded writes
    folded stacks for flamegraph.pl (--svg runs it).

Binaries are looked up by file name in --build (a ReactOS build directory,
whose binaries carry DWARF: addr2line), in --bin directories, or as given by
--map NAME=FILE[:PDB] (a PDB is read with llvm-symbolizer). The kernel and
the HAL load as ntoskrnl.exe and hal.dll whatever file they came from: use
--map ntoskrnl.exe=.../ntkrnlmp.exe --map hal.dll=.../halmp.dll for an MP
system.
"""
import argparse, bisect, collections, os, re, shutil, struct, subprocess, sys

KERNEL_BASE = 0xFFFF800000000000


class Symbolizer:
    def __init__(self, args):
        self.files = {}
        self.maps = {}
        self.cache = {}
        self.missing = set()
        for m in args.map or []:
            name, path = m.split('=', 1)
            pdb = None
            if ':' in path[2:]:
                cut = path.rindex(':')
                path, pdb = path[:cut], path[cut + 1:]
            self.maps[name.lower()] = (path, pdb)
        dirs = ([args.build] if args.build else []) + (args.bin or [])
        for d in dirs:
            for root, _, names in os.walk(d):
                if '/CMakeFiles' in root:
                    continue
                for n in names:
                    if n.lower().endswith(('.exe', '.dll', '.sys', '.drv', '.cpl', '.ocx')):
                        self.files.setdefault(n.lower(), os.path.join(root, n))
        self.addr2line = shutil.which('x86_64-w64-mingw32-addr2line') or shutil.which('addr2line')
        self.llvm = shutil.which('llvm-symbolizer')

    def binary(self, module):
        key = os.path.basename(module.replace('\\', '/')).lower()
        if key in self.maps:
            return self.maps[key]
        if key in self.files:
            return self.files[key], None
        return None, None

    @staticmethod
    def image_base(path):
        out = subprocess.run(['objdump', '-p', path], capture_output=True, text=True).stdout
        m = re.search(r'ImageBase\s+([0-9a-fA-F]+)', out)
        return int(m.group(1), 16) if m else 0

    def resolve(self, module, rvas):
        """Symbolize the RVAs of one module, into self.cache"""
        key = os.path.basename(module.replace('\\', '/')).lower()
        todo = sorted(set(r for r in rvas if (key, r) not in self.cache))
        if not todo:
            return
        path, pdb = self.binary(module)
        short = os.path.basename(module.replace('\\', '/'))
        if not path or not os.path.exists(path):
            self.missing.add(short)
            for r in todo:
                self.cache[(key, r)] = '%s+0x%x' % (short, r)
            return
        base = self.image_base(path)
        addrs = '\n'.join(hex(base + r) for r in todo) + '\n'
        names = []
        if pdb or not self.addr2line:
            cmd = [self.llvm, '--obj=' + path, '--functions=linkage', '--no-inlines']
            if pdb:
                cmd.append('--pdb=' + pdb)
            out = subprocess.run(cmd, input=addrs, capture_output=True, text=True).stdout
            for block in out.strip('\n').split('\n\n'):
                names.append(block.split('\n')[0])
        else:
            out = subprocess.run([self.addr2line, '-f', '-e', path], input=addrs,
                                 capture_output=True, text=True).stdout.split('\n')
            names = [out[2 * i] for i in range(len(todo))]
        symbols = None
        for r, n in zip(todo, names):
            if not n or n.startswith('??'):
                # No debug information (assembly): the nearest symbol before
                if symbols is None:
                    symbols = self.symbol_table(path)
                i = bisect.bisect_right(symbols[0], base + r) - 1
                if i >= 0 and base + r - symbols[0][i] < 0x10000:
                    n = '%s!%s+0x%x' % (short, symbols[1][i], base + r - symbols[0][i])
                else:
                    n = '%s+0x%x' % (short, r)
            else:
                n = '%s!%s' % (short, n)
            self.cache[(key, r)] = n

    def symbol_table(self, path):
        nm = shutil.which('x86_64-w64-mingw32-nm') or shutil.which('nm')
        out = subprocess.run([nm, '-n', path], capture_output=True, text=True).stdout if nm else ''
        addrs, names = [], []
        for line in out.split('\n'):
            parts = line.split()
            if len(parts) == 3 and parts[1] in 'tTwW':
                addrs.append(int(parts[0], 16))
                names.append(parts[2])
        return addrs, names

    def name(self, module, rva):
        key = os.path.basename(module.replace('\\', '/')).lower()
        return self.cache.get((key, rva), '%s+0x%x' % (module, rva))


def top_table(title, counter, total, n):
    print('\n%s' % title)
    print('  %8s %6s  %s' % ('samples', '%', 'function'))
    for name, count in counter.most_common(n):
        print('  %8d %5.1f%%  %s' % (count, count * 100.0 / max(total, 1), name))


# BUCKETS ---------------------------------------------------------------------

def buckets(args):
    sym = Symbolizer(args)
    modules = []
    header = ''
    for line in open(args.input, errors='replace'):
        line = line.strip()
        if line.startswith('#'):
            header = line
        elif line.startswith('module '):
            _, name, base, size, pid, total = line.split()
            modules.append([name, int(base, 16), int(size, 16), int(pid), int(total), []])
        elif line and modules:
            off, hits = line.split()
            modules[-1][5].append((int(off, 16), int(hits)))
    m = re.search(r'bucketshift (\d+)', header)
    shift = int(m.group(1)) if m else 4
    total = sum(m[4] for m in modules)
    print(header)
    print('\nModules')
    for name, base, size, pid, hits, _ in modules[:args.top]:
        print('  %8d %5.1f%%  %s%s' % (hits, hits * 100.0 / max(total, 1), name, ' (pid %d)' % pid if pid else ''))
    functions = collections.Counter()
    for name, base, size, pid, hits, offsets in modules:
        # The middle of a bucket stands for it
        rvas = [o + (1 << shift) // 2 if shift > 0 else o for o, _ in offsets]
        sym.resolve(name, rvas)
        for (o, h), r in zip(offsets, rvas):
            functions[sym.name(name, r)] += h
    top_table('Functions (by bucket, %d bytes each)' % (1 << shift), functions, total, args.top)
    if sym.missing:
        print('\nNo binary for: %s' % ', '.join(sorted(sym.missing)), file=sys.stderr)


# STACKS ----------------------------------------------------------------------

def read_samples(path):
    data = open(path, 'rb').read()
    magic, version, interval, cpus = struct.unpack_from('<IIII', data, 0)
    if magic != 0x5346524B:
        sys.exit('%s is not a kprof stacks file' % path)
    images, samples = [], []
    pos = 32
    while pos + 4 <= len(data):
        size, rtype = struct.unpack_from('<HH', data, pos)
        if size < 8:
            break
        if rtype == 1:
            cpu, irql, flags, _, kf, uf, pid, tid, _, time = struct.unpack_from('<BBBBHHIIIQ', data, pos + 4)
            name = data[pos + 32:pos + 48].split(b'\0')[0].decode('latin-1')
            frames = struct.unpack_from('<%dQ' % (kf + uf), data, pos + 48)
            samples.append((cpu, irql, flags, pid, tid, time, name, frames[:kf], frames[kf:]))
        elif rtype == 2:
            pid, base, isize, time, nlen = struct.unpack_from('<IQQQH', data, pos + 4)
            name = data[pos + 40:pos + 40 + nlen].decode('utf-16-le', 'replace')
            images.append((pid, base, isize, time, name))
        pos += size
    return interval, cpus, images, samples


class ImageMap:
    """Which image an address is in, per process (0: kernel), at a time"""

    def __init__(self, images):
        by_pid = collections.defaultdict(list)
        for pid, base, size, time, name in images:
            by_pid[pid].append((base, base + size, time, name))
        self.lists = {}
        for pid, lst in by_pid.items():
            lst.sort()
            self.lists[pid] = ([b for b, _, _, _ in lst], lst)
        self.cache = {}

    def find(self, pid, addr, time):
        pid = 0 if addr >= KERNEL_BASE else pid
        key = (pid, addr)
        if key in self.cache:
            return self.cache[key]
        best = None
        if pid in self.lists:
            bases, lst = self.lists[pid]
            i = bisect.bisect_right(bases, addr) - 1
            # Images mapped at the same place one after the other: the
            # latest one mapped before the sample
            while i >= 0 and i >= len(bases) - len(lst) and bases[i] > addr - (1 << 32):
                base, end, t, name = lst[i]
                if base <= addr < end and (best is None or (t <= time and (best[2] > time or t >= best[2]))):
                    best = lst[i]
                i -= 1
                if best and base < best[0]:
                    break
        self.cache[key] = best
        return best


def irql_tag(irql, flags):
    """What ran: an interrupt service routine, a DPC, or the idle loop. Kernel
    code at DISPATCH_LEVEL (holding a spin lock) is the thread's own work."""
    if flags & 4:
        return '[idle]'
    if irql > 2:
        return '[interrupt irql %d]' % irql
    if flags & 2:
        return '[dpc]'
    return None


def stacks(args):
    interval, cpus, images, samples = read_samples(args.input)
    sym = Symbolizer(args)
    imap = ImageMap(images)

    # Map every frame to (module, rva); return addresses are looked up one
    # byte back so that they land in the call instruction.
    wanted = collections.defaultdict(set)
    resolved = []
    for cpu, irql, flags, pid, tid, time, pname, kframes, uframes in samples:
        out = []
        for frames, kernel in ((kframes, True), (uframes, False)):
            row = []
            for i, a in enumerate(frames):
                look = a if i == 0 else a - 1
                img = imap.find(pid, look, time)
                if img:
                    rva = look - img[0]
                    wanted[img[3]].add(rva)
                    row.append((img[3], rva))
                else:
                    row.append((None, look))
            out.append(row)
        resolved.append(out)

    for module, rvas in wanted.items():
        sym.resolve(module, rvas)

    def fname(f):
        return sym.name(f[0], f[1]) if f[0] else '0x%x' % f[1]

    total = len(samples)
    kself, kincl, uself, uincl, kmods = (collections.Counter() for _ in range(5))
    procs, modes, folded = collections.Counter(), collections.Counter(), collections.Counter()
    for (cpu, irql, flags, pid, tid, time, pname, kf, uf), (krow, urow) in zip(samples, resolved):
        if args.process and pname.lower() != args.process.lower():
            continue
        knames = [fname(f) for f in krow]
        unames = [fname(f) for f in urow]
        user_mode = bool(flags & 1)
        tag = irql_tag(irql, flags)
        procs[pname or '?'] += 1
        modes['idle' if flags & 4 else 'user' if user_mode else tag[1:-1] if tag else 'kernel'] += 1
        if knames:
            kself[knames[0]] += 1
            kmods[knames[0].split('!')[0].split('+')[0]] += 1
            for n in set(knames):
                kincl[n] += 1
        if unames:
            if user_mode:
                uself[unames[0]] += 1
            for n in set(unames):
                uincl[n] += 1
        # root first: process, user stack, then what runs on top of it
        stack = ['%s' % (pname or '?')] + list(reversed(unames))
        if not user_mode:
            stack.append(tag or '[kernel]')
            stack += list(reversed(knames))
        folded[';'.join(s.replace(';', ':').replace(' ', '_') for s in stack)] += 1

    shown = sum(procs.values())
    print('%d samples every %.4f ms on %d processors (%.1f s of CPU time)' %
          (shown, interval / 10000.0, cpus, shown * interval / 1e7))
    print('\nProcesses')
    for p, c in procs.most_common(args.top):
        print('  %8d %5.1f%%  %s' % (c, c * 100.0 / max(shown, 1), p))
    print('\nModes')
    for p, c in modes.most_common():
        print('  %8d %5.1f%%  %s' % (c, c * 100.0 / max(shown, 1), p))
    top_table('Kernel modules, self', kmods, shown, args.top)
    top_table('Kernel functions, self', kself, shown, args.top)
    top_table('Kernel functions, inclusive', kincl, shown, args.top)
    top_table('User functions, self (samples in user mode)', uself, shown, args.top)
    top_table('User functions, inclusive (user and kernel samples)', uincl, shown, args.top)

    if args.folded or args.svg:
        path = args.folded or os.path.splitext(args.svg)[0] + '.folded'
        with open(path, 'w') as f:
            for stack, count in sorted(folded.items()):
                f.write('%s %d\n' % (stack, count))
        print('\nwrote %s' % path)
        if args.svg:
            fg = args.flamegraph or shutil.which('flamegraph.pl')
            if not fg:
                sys.exit('flamegraph.pl not found (--flamegraph)')
            with open(args.svg, 'w') as f:
                subprocess.run(['perl', fg, '--title', args.title or os.path.basename(args.input),
                                '--countname', 'samples', path], stdout=f, check=True)
            print('wrote %s' % args.svg)
    if sym.missing:
        print('\nNo binary for: %s' % ', '.join(sorted(sym.missing)), file=sys.stderr)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('mode', choices=['buckets', 'stacks'])
    p.add_argument('input')
    p.add_argument('--build', help='ReactOS build directory')
    p.add_argument('--bin', action='append', help='more directories with binaries')
    p.add_argument('--map', action='append', help='NAME=FILE[:PDB]')
    p.add_argument('--top', type=int, default=30)
    p.add_argument('--process', help='stacks: only samples of this image name')
    p.add_argument('--folded', help='stacks: write folded stacks here')
    p.add_argument('--svg', help='stacks: write a flame graph here')
    p.add_argument('--flamegraph', help='path of flamegraph.pl')
    p.add_argument('--title')
    args = p.parse_args()
    buckets(args) if args.mode == 'buckets' else stacks(args)


if __name__ == '__main__':
    main()
