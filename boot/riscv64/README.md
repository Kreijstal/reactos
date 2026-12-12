# RV64 supervisor bring-up on QEMU virt

Use Clang with the RISC-V backend, LLD, llvm-objcopy, CMake, Ninja, Python 3,
QEMU for RISC-V and OpenSBI. The tests have run with Clang 19, QEMU 10 and OpenSBI 1.6.
Run these commands at the repository root in a fresh build directory.

```sh
cmake -S . -B build-rv64 -G Ninja -DARCH=riscv64 -DCMAKE_BUILD_TYPE=Debug
cmake --build build-rv64 --target riscv64_boot riscv64_user_boot
ctest --test-dir build-rv64 --output-on-failure
```

If QEMU cannot locate its default firmware, add
`-DRISCV64_BIOS=/path/to/opensbi/generic/fw_dynamic.bin` when configuring.
CTest registers the VM tests when it finds `qemu-system-riscv64`.
To run the four-hart test manually with the default firmware, use

```sh
qemu-system-riscv64 -machine virt -m 512M -smp 4 -nodefaults -nographic \
  -serial stdio -bios default -kernel build-rv64/boot/riscv64/riscv64_boot.elf
```

The boot hart reads memory, hart IDs and timer frequency from the device tree,
maps the image into the high half with Sv39 and starts secondary harts through
SBI HSM. After removing the identity mapping it requests remote TLB flushes
via IPIs, checks that a low-address load faults and handles three timer ticks.
A successful run prints `RV64 PASS ram=512MiB Sv39 timer harts=4` and powers
off. The other test runs with one hart and 128 MiB.

## Native PE32+ handoff

The ELF bootstrap accepts an optional PE file through QEMU's initrd interface.
To exercise the cross-compiled entry point, add the following argument to the
manual command above.

```sh
-initrd build-rv64/boot/riscv64/native.exe
```

OpenSBI supplies the file location in the device tree. Before enabling paging,
the loader copies headers and sections to a reserved buffer, zero-fills virtual
tails and applies base relocations for the high-half address. Sv39 maps the
headers read-only, enforces section permissions and leaves unused pages
unmapped. After the identity mapping is removed and the timer is running,
the boot hart executes `fence.i` and calls the entry using the RV64 LP64 ABI.

```c
uint64_t PeEntry(const RV_BOOT_INFO *Info, uintptr_t ImageBase);
```

A zero return prints `RV64 PE entry returned success`. A nonzero return fails
the boot. Only use trusted images since this code runs in supervisor mode.
The current loader accepts native RISCV64 (0x5064) PE32+ executables up to
256 KiB with headers fitting one page and 4 KiB section alignment. It accepts
DIR64 relocations and ABSOLUTE padding. It rejects writable executable
sections and nonempty directories other than base relocations. Imports, TLS,
the NT loader block and the executive are still outside this bootstrap.

Clang 19 and LLD emit RV64 ELF in this configuration. The test linker script
places real compiled code and a pointer initializer at their preferred RVAs.
`tests/make_pe.py` wraps those bytes in a PE32+ file with a DIR64 relocation.
The test entry checks its runtime PC, the relocated pointer, the zero-filled
word it addresses and the boot information. CTest also checks malformed
headers, sections and relocations, a wrong machine, imported symbols and a
validly loaded image that returns failure because its pointer is incorrect.

The platform currently supports QEMU virt with hart IDs 0 through 7 and
one contiguous RAM bank starting at 0x80000000.

## User-mode handoff

For the U-mode test, run the manual command with `riscv64_user_boot.elf`
and the same `native.exe` initrd. The loader relocates the image to
0x40000000 and supplies a 4 KiB user stack with unmapped neighbors.
The entry receives a read-only RV_USER_INFO pointer in a0 and the image
base in a1. It compares two direct time counter reads with an intervening
supervisor query. The shared frequency gives the number of ticks per second.

This bootstrap uses a private ECALL convention. Set a7 to 0 for the counter
in a0 (clobbers t0), or 1 to exit with the status in a0. Zero means success.
CTest also checks a bad pointer and a store fault on the shared page. The
boot hart suspends interrupts during this synchronous call. Use trusted
payloads only. There is no scheduler, process teardown or NT syscall ABI.
