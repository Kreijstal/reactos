OUTPUT_ARCH(riscv)
ENTRY(RvEntry)

SECTIONS
{
    /* The QEMU virt OpenSBI firmware occupies the first 2 MiB. */
    . = 0x80200000;
    __image_start = .;
    .text : { KEEP(*(.text.entry)) *(.text .text.*) }
    . = ALIGN(4096);
    __ro_start = .;
    .rodata : { *(.rodata .rodata.* .srodata .srodata.*) }
    . = ALIGN(4096);
    __rw_start = .;
    .data : { *(.data .data.* .sdata .sdata.*) }
    .bss (NOLOAD) : ALIGN(4096) {
        __bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(16);
        __bss_end = .;
        . += 0x4000;
        __stack_top = .;
    }
    __image_end = ALIGN(4096);
    ASSERT(__image_end - __image_start <= 0x200000, "RV64 bootstrap exceeds one page table")
}
