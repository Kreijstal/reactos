#!/bin/bash
# Cross-checks the model against Linux bnx2x: boots an Arch Linux kernel
# package's kernel with an initramfs of bnx2x, its dependencies, the firmware
# and lxinit.c as /init, attached to bnx2xemu.
#
# lxrun.sh <run> <secs> <bnx2x module options> [bnx2xemu flags]
#   T0   directory holding bnx2xemu (from build.sh); runs go in T0/<run>
#   PKG  an Arch linux kernel package (.pkg.tar.zst), KV its version,
#        VMLINUZ the kernel image (default: usr/lib/modules/KV/vmlinuz from PKG)
# Example: lxrun.sh l1 150 "int_mode=1 num_queues=1 disable_tpa=1"
T0=${T0:-/workspace/bnx2x-test}; O=$T0/$1; SECS=$2; OPTS=$3; shift 3
PKG=${PKG:-/workspace/dbcemu/kernels/linux-lts-6.12.75-1-x86_64.pkg.tar.zst}; KV=${KV:-6.12.75-1-lts}
S=$(cd "$(dirname "$0")/../.." && pwd)
L=$T0/lx
if [ ! -f $L/order ]; then
  rm -rf $L; mkdir -p $L/root/lib/modules $L/root/lib/firmware/bnx2x $L/root/proc $L/root/sys $L/root/dev $L/pkg
  python3 - $PKG $KV $L <<'PY' || exit 1
import subprocess, sys, os
pkg, kv, L = sys.argv[1:4]
files = [f for f in subprocess.run(['tar', '--zstd', '-tf', pkg], capture_output=True, text=True).stdout.split() if f.endswith('.ko.zst')]
byname = {os.path.basename(f)[:-7].replace('-', '_'): f for f in files}
order = []
def get(name):
    f = byname[name]
    subprocess.run(['tar', '--zstd', '-xf', pkg, '-C', L + '/pkg', f], check=True)
    ko = L + '/root/lib/modules/' + name + '.ko'
    subprocess.run(['zstd', '-q', '-d', '-f', L + '/pkg/' + f, '-o', ko], check=True)
    return ko
def visit(name):
    if name in order:
        return
    ko = get(name)
    deps = subprocess.run(['modinfo', '-F', 'depends', ko], capture_output=True, text=True).stdout.strip()
    for d in filter(None, deps.split(',')):
        visit(d.replace('-', '_'))
    order.append(name)
for soft in ('crc32c_generic', 'crc32c_intel'):
    if soft in byname:
        visit(soft)
visit('bnx2x')
for extra in ('8021q', 'ipv6'):
    if extra in byname:
        visit(extra)
open(L + '/order', 'w').write('\n'.join(order) + '\n')
open(L + '/root/lib/modules/order', 'w').write(''.join(n + '.ko\n' for n in order))
print('modules:', ' '.join(order))
PY
  cp $S/firmware/bnx2x-e2-7.13.21.0.fw $L/root/lib/firmware/bnx2x/
  tar --zstd -xf $PKG -C $L/pkg usr/lib/modules/$KV/vmlinuz || exit 1
fi
VMLINUZ=${VMLINUZ:-$L/pkg/usr/lib/modules/$KV/vmlinuz}
gcc -static -O2 -o $L/root/init $S/tool/vfio/lxinit.c || exit 1
echo "$OPTS" > $L/root/lib/modules/bnx2x.opts
(cd $L/root && find . | cpio -o -H newc --quiet) > $L/initrd.cpio
rm -rf $O; mkdir -p $O; SOCK=$O/emu.sock
$T0/bnx2xemu "$@" $SOCK $S/firmware/bnx2x-e2-7.13.21.0.fw > $O/emu.log 2>&1 & EPID=$!
for i in $(seq 50); do [ -S $SOCK ] && break; sleep 0.1; done
timeout $SECS qemu-system-x86_64 -enable-kvm -cpu host -m 1024 -smp 2 -display none -no-reboot \
  -object memory-backend-memfd,id=mem,size=1024M,share=on -machine pc,memory-backend=mem \
  -kernel $VMLINUZ -initrd $L/initrd.cpio \
  -append "console=ttyS0 panic=-1 loglevel=7" -nic none \
  -device "{\"driver\":\"vfio-user-pci\",\"socket\":{\"type\":\"unix\",\"path\":\"$SOCK\"}}" \
  -serial file:$O/console.log > $O/qemu.log 2>&1
echo "qemu exit $?" >> $O/qemu.log
kill $EPID 2>/dev/null; wait $EPID 2>/dev/null
echo "== emu"; grep -v "^libvfio" $O/emu.log | grep -v "stats:" | head -${EMU_LINES:-80}; grep "stats:" $O/emu.log | tail -1
echo "== console"; grep -a -E "LXINIT|bnx2x" $O/console.log | head -${COM_LINES:-80}
