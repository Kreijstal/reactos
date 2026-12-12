# RV64 supervisor bring-up on QEMU virt

Use Clang with the RISC-V backend, LLD, CMake, Ninja, QEMU for RISC-V and
OpenSBI. The tests have run with Clang 19, QEMU 10 and OpenSBI 1.6.
Run these commands at the repository root in a fresh build directory.

```sh
cmake -S . -B build-rv64 -G Ninja -DARCH=riscv64 -DCMAKE_BUILD_TYPE=Debug
cmake --build build-rv64 --target riscv64_boot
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

This independent bootstrap targets QEMU virt with hart IDs 0 through 7 and
one contiguous RAM bank starting at 0x80000000. It boots an ELF supervisor
payload. FreeLoader, the Windows PE ABI, the NT executive, device drivers and
user mode still require architecture support. Other build targets use their
existing toolchains.
