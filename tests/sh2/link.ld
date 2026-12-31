/* The memory of QEMU's r2d machine, where it puts a program that is only bytes */
ENTRY(_start)
SECTIONS {
    . = 0xac800000;
    .text : { *(.text.start) *(.text*) *(.rodata*) }
    .data : { *(.data*) *(.kept*) }
    . = ALIGN(16);
    ___bss_start = .;
    .bss : { *(.bss*) *(COMMON) }
    . = ALIGN(16);
    ___bss_end = .;
}
