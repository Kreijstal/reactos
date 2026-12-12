# ARM64 NT 10 with FEX

This experimental configuration uses the fork's native ARM64 NTDLL, two FEX
front ends and an i386 WoW64 guest tree. NT 5.2 stays the default for normal
builds. CMake prepares the emulator sources automatically. These commands start in
the ReactOS source root on Linux.

Use CMake 3.31, Ninja, Python 3, GNU patch, Bison, Flex, MinGW GCC 14 for i686,
GNU MinGW binutils (including x86_64 windmc) and LLVM-MinGW with the UCRT
SDK for AArch64 and ARM64EC. Testing used LLVM-MinGW 20261202. Put the GNU
cross tools before LLVM-MinGW in PATH for the i386 guest. Keep the LLVM
tools including llvm-readobj on PATH.

```sh
cmake -S . -B ../arm64 -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE=toolchain-llvm-mingw-arm64.cmake \
    -DARCH=arm64 -DREACTOS_TARGET_NT=0xA00 -DENABLE_FEX_ARM64EC=ON \
    -DREACTOS_WOW64_GUEST=ON
cmake --build ../arm64 --target fex wow64 wow64win ntdll kernel32 ntoskrnl hal uefildr
cmake --build ../arm64/wow64-guest --target ntdll kernel32
python3 submodules/check-fex.py ../arm64 --guest ../arm64/wow64-guest/dll/ntdll/ntdll.dll \
    --guest-kernel32 ../arm64/wow64-guest/dll/win32/kernel32/kernel32.dll
```

The build uses [FEX-Emu/FEX](https://github.com/FEX-Emu/FEX/tree/9618b5adef54fb5c585d6aceb1f6a070d2faccf6)
at `9618b5adef54fb5c585d6aceb1f6a070d2faccf6`. The source resolver reuses
initialized fmt, range-v3, rpmalloc, unordered_dense, xxhash, vixl and
cpp-optparse sources. Missing dependencies are discovered under installed
source prefixes or fetched at the revisions in
[fex-sources.cmake](../submodules/fex-sources.cmake). Binary test submodules
are excluded from downloads.

CMake applies [ReactOS integration changes](../submodules/fex-mingw.patch)
in the build tree for dispatch, exceptions, memory management, Win32 runtime
support and ARM64EC code ranges. The [rpmalloc patch](../submodules/rpmalloc-windows.patch)
adjusts Windows page commitment on FEX-Emu/rpmalloc at `1d85c246`.
These patches carry forward compatibility work from the previous port
based on LiberNT/FEX `3ae9a420` and its allocator changes. Keep the
original upstream licenses with redistributed sources.

Point `FEX_SOURCE_DIR` at a pristine upstream checkout to build locally.
For an old build tree pointing at a patched fork, clear the override with
`-UFEX_SOURCE_DIR` and populate the new cache once online.
See the [cache options](libernt-ports.md#package-and-source-dependencies)
for offline builds. FEX builds
in two independent directories under FEX_BUILD_ROOT. FEX_BUILD_JOBS defaults
to two per front end. Use the same target version across the guest and host.
The wow64_guest target builds the guest payload for image packaging. A loader
or ABI change requires rebuilding the affected DLLs with matching headers.

## What has been checked

* The ARM64 kernel, HAL, UEFI loader, Kernel32, NTDLL, WoW64 DLLs, both FEX
  DLLs and i386 guest NTDLL and Kernel32 linked. The minimal FAT image mounted
  an NVMe disk, started the session manager and loaded win32k.sys and ftfd.dll
  under QEMU virt with AAVMF, one CPU, GICv3 and 1 GiB RAM. The reduced
  user-mode payload then stopped with STATUS_DLL_NOT_FOUND.
* The Python test compares named PE imports, the callbacks resolved by the
  two loaders and five required guest entry points. It checks names only.
  Host tests exercised CPU area layout and emulator work queue operations.
* ARM64 uses two kernel translation table roots. An i386 image selects a
  paired PEB and TEB and low automatic image placement. The guest thread
  context uses TLS slot 1. ARM64EC uses a separate CHPE dispatch path.
  Keep the NT 10 ARM64 binaries together because the FEX build changes native
  PEB field assignments.

## Remaining runtime checks

Complete session startup with a full system image, then launch native
ARM64, i386 and x64 test programs and check their return codes, exceptions
and child threads. Confirm SysWOW64 redirection and DLL loading in the guest.
NtCreateThread supports same-process x86 contexts. Remote threads, fixed
stacks and extended XSTATE contexts are unsupported. A real process handle
also needs query access. A suspended thread has no guest CPU state in TLS
until it starts. Full boot and Win32 application compatibility remain
unverified.

## Guest smoke test

Run this from the source root to build ARM64, x86 and x64 test programs.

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

## Test guest startup without the Win32 subsystem

The probe build also produces three native-subsystem executables that import
only NTDLL. Use the image builder's `--native-test` option on a fresh output
path. The script puts the chosen executable in the initial process slot on
the disposable FAT disk. The real smss.exe in the build tree is unchanged.

```sh
python3 modules/rostests/tests/fex/boot-image.py ../arm64 ../probe.img \
    --native-test ../probes/native-x86_64.exe
```

Boot probe.img with the same NVMe command. Repeat with native-aarch64.exe
as a control and native-i686.exe for WoW64. The pass condition is a serial
message from the program itself containing `FEX native test reached` and
the expected architecture. A stop 0x71 follows when the initial process
exits. It is expected for this test only. A stop without the marker is a
failure. These probes exercise the guest loader, instruction translation
and NTDLL calls. They do not start a desktop or exercise the Win32 APIs.


## Observed serial output

The automatically fetched FEX front ends also passed the i386 and x64 probes
on copies of the existing test disks with both FEX DLLs replaced. This checked
the new DLLs independently of a fresh full image build. Clang warned about
reserved ARM64EC registers in the upstream assembly.

All three native-subsystem probes reached their entry points on separate
QEMU NVMe disks. The x86 and x64 runs used FEX. PEB addresses may vary.

```text
FEX native test reached arm64 entry point, PEB 00007FFFFFFA0000
FEX native test reached i386 entry point, PEB 7FFC1000
FEX native test reached amd64 entry point, PEB 00007FFFFFFA0000
```
