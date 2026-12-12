# ARM64 NT 10 with FEX

This experimental configuration uses the fork's native ARM64 NTDLL, two FEX
front ends and an i386 WoW64 guest tree. NT 5.2 stays the default for normal
builds. Prepare a separate checkout for the emulator. These commands start in
the ReactOS source root on Linux.

Use CMake 3.31, Ninja, Python 3, Git, Bison, Flex, MinGW GCC 14 for i686,
GNU MinGW binutils (including x86_64 windmc) and LLVM-MinGW with the UCRT
SDK for AArch64 and ARM64EC. Testing used LLVM-MinGW 20261202. Put the GNU
cross tools before LLVM-MinGW in PATH for the i386 guest. Keep the LLVM
tools including llvm-readobj on PATH.

```sh
root=$PWD
git clone --branch main-ros https://github.com/LiberNT/FEX.git ../FEX
git -C ../FEX checkout --detach 3ae9a420ce0439c006ff274f7041eb07779d705a
git -C ../FEX submodule update --init --depth 1 \
    External/fmt External/range-v3 External/rpmalloc External/unordered_dense \
    External/xxhash External/vixl Source/Common/cpp-optparse
git -C ../FEX apply "$root/submodules/fex-mingw.patch"
cmake -S . -B ../arm64 -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=toolchain-llvm-mingw-arm64.cmake \
    -DARCH=arm64 -DREACTOS_TARGET_NT=0xA00 -DENABLE_FEX_ARM64EC=ON \
    -DFEX_SOURCE_DIR="$root/../FEX" -DREACTOS_WOW64_GUEST=ON
cmake --build ../arm64 --target fex wow64 wow64win ntdll kernel32 ntoskrnl hal uefildr
cmake --build ../arm64/wow64-guest --target ntdll kernel32
python3 submodules/check-fex.py ../arm64 --guest ../arm64/wow64-guest/dll/ntdll/ntdll.dll \
    --guest-kernel32 ../arm64/wow64-guest/dll/win32/kernel32/kernel32.dll
```

The patch selects FEX's native ReactOS dispatch path and adjusts a MinGW
exception specification. Apply it once to the pinned FEX checkout. FEX builds
in two independent directories under FEX_BUILD_ROOT. FEX_BUILD_JOBS defaults
to two per front end. Use the same target version across the guest and host.
The wow64_guest target builds the guest payload for image packaging. A loader
or ABI change requires rebuilding the affected DLLs with matching headers.

## What has been checked

* The ARM64 kernel, HAL, UEFI loader, Kernel32, NTDLL, WoW64 DLLs, both FEX
  DLLs and i386 guest NTDLL and Kernel32 linked. A minimal FAT image reached
  kernel interrupt controller and ARM3 memory initialization under QEMU virt
  with AAVMF, one CPU, GICv3 and 1 GiB RAM.
* The Python test compares named PE imports, the callbacks resolved by the
  two loaders and five required guest entry points. It checks names only.
  Host tests exercised CPU area layout and emulator work queue operations.
* ARM64 uses two kernel translation table roots. An i386 image selects a
  paired PEB and TEB and low automatic image placement. The guest thread
  context uses TLS slot 1. ARM64EC uses a separate CHPE dispatch path.
  Keep the NT 10 ARM64 binaries together because the FEX build changes native
  PEB field assignments.

## Remaining runtime checks

Boot through kernel initialization and session startup, then launch native
ARM64, i386 and x64 test programs and check their return codes, exceptions
and child threads. Confirm SysWOW64 redirection and DLL loading in the guest.
NtCreateThread supports same-process x86 contexts. Remote threads, fixed
stacks and extended XSTATE contexts are unsupported. A real process handle
also needs query access. A suspended thread has no guest CPU state in TLS
until it starts. A
complete image boot, emulated application execution and general compatibility
with Windows ARM64EC applications have not been established.

## Guest smoke test

Run this from the source root to produce ARM64, x86 and x64 test programs
using only the Kernel32 import library.

```sh
sh modules/rostests/tests/fex/build.sh ../probes
```

Copy the three files to a test guest. Run fex-aarch64.exe first as the
native control, then fex-i686.exe and fex-x86_64.exe. Check the process exit
code after each run. Zero means the program verified IDs, ANSI conversion,
atomic operations, guest thread creation and the child thread's return value.
Exit codes 10 to 16 identify the failing step in guest.c. A loader failure
can occur before the entry point, so collect the serial log alongside the
exit code. All three probes cross-compiled. Guest execution is pending.

## Minimal kernel boot in QEMU

The test image contains selected boot drivers, hives, NLS data, session
manager and emulator DLLs. It omits most system services and user-mode
components. Use mtools, AAVMF firmware and QEMU with a fresh image path.
The build script uses the Debug livecd manifest from the Ninja tree above.

```sh
python3 modules/rostests/tests/fex/boot-image.py ../arm64 ../arm-test.img --build-files
qemu-system-aarch64 -machine virt,gic-version=3 -cpu max -smp 1 -m 1024 \
    -bios /usr/share/AAVMF/AAVMF_CODE.fd -device ramfb -display none -nic none \
    -drive file=../arm-test.img,format=raw,if=none,id=os,snapshot=on \
    -device nvme,drive=os,serial=reactos -serial stdio
```

Check serial output for the NT banner, controller startup, BOOT DRIVERS
LOADED and the drive letter assignment. Reaching these messages alone does
not demonstrate user-mode execution. On this QEMU machine, legacy VirtIO
PCI failed to find the storage adapter. Modern VirtIO found it but failed
interrupt setup. The NVMe configuration progressed further.
