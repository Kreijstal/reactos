OUTPUT_ARCH(riscv)
ENTRY(PeEntry)
SECTIONS
{
    . = 0x140001000;
    .text : { *(.text .text.*) }
    ASSERT(SIZEOF(.text) <= 512, "test code exceeds PE raw section")
    . = 0x140002000;
    .data : { *(.data .data.*) }
    ASSERT(SIZEOF(.data) == 8, "expected one pointer in .data")
    . = 0x140002200;
    .bss (NOLOAD) : { *(.bss .bss.*) }
    ASSERT(SIZEOF(.bss) == 8, "expected one zero-filled word")
}
