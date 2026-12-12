# Checked Special Pool instrumentation

Enable `-DENABLE_KERNEL_ASAN=ON` for a checked i386 or amd64 build with
GCC or GNU-style Clang. Build the kernel targets normally. Release builds
and unsupported toolchains reject this option. Normal builds leave Special
Pool configuration unchanged.

The selected kernel compiles the I/O, object and process managers with
outlined address checks. The runtime keeps one aligned 32-bit bounds record
per data/guard page pair in ARM3 Special Pool. The table consumes 48 KiB of
resident kernel memory. It never allocates, walks external memory or acquires
a lock on the compiler callback path. Normal Special Pool limits still apply.

The default tracked tag is the IRP tag (`TAG_IRP`). A debugger can select
another nonzero tag before `MiInitializeSpecialPool`. Use a separate test VM.
Verify that Special Pool initializes in the boot log and that the desired
tag is active. The callbacks are internal to each instrumented kernel image.

The stop code is `0x1F2`. Arguments record the first rejected byte, access
length, caller and check flags. The flags use `0xfa` for outside the current
allocation and `0xfd` for a released slot, with bit 8 set on stores.

This initial implementation covers accesses starting in a tracked Special Pool
slot. It excludes ordinary pool fallback, stack and global objects, assembly,
unmodified drivers and allocator internals. External memory routines and
uninstrumented code can access a buffer without a callback. Reusing the slot
replaces its previous bounds. No kernel ABI change is required.
