/* ===========================================================================
 * saturn_sdk/saturn.ld - Linker Script for Sega Saturn
 * ===========================================================================
 *
 * Sega Saturn Memory Layout (0x20000000 more is the same without the cache):
 *
 * 0x00000000 - 0x0007FFFF  : Boot ROM (512KB)
 * 0x00100000 - 0x0010007F  : SMPC Registers
 * 0x00180000 - 0x0018FFFF  : Backup RAM (32KB, in every second byte)
 * 0x00200000 - 0x002FFFFF  : Work RAM Low (1MB)
 * 0x05800000 - 0x058FFFFF  : CD-ROM Block
 * 0x05A00000 - 0x05A7FFFF  : Sound RAM (512KB)
 * 0x05B00000 - 0x05B00EFF  : SCSP Registers (Sound)
 * 0x05C00000 - 0x05C7FFFF  : VDP1 VRAM (512KB)
 * 0x05C80000 - 0x05CBFFFF  : VDP1 Frame Buffer (256KB)
 * 0x05D00000 - 0x05D00017  : VDP1 Registers
 * 0x05E00000 - 0x05E7FFFF  : VDP2 VRAM (512KB)
 * 0x05F00000 - 0x05F00FFF  : VDP2 CRAM (4KB)
 * 0x05F80000 - 0x05F8011F  : VDP2 Registers
 * 0x05FE0000 - 0x05FE00CF  : SCU Registers
 * 0x06000000 - 0x060FFFFF  : Work RAM High (1MB)
 */

OUTPUT_FORMAT("elf32-sh")
OUTPUT_ARCH(sh)
ENTRY(_start)

MEMORY
{
    /* The boot ROM loads the program from the CD to 0x06004000. What is before
       belongs to it, with the table of interrupts at 0x06000000. */
    HWRAM (rwx) : ORIGIN = 0x06004000, LENGTH = 0x000FC000

    /* Slower, and out of reach for the SCU's DMA */
    LWRAM (rw)  : ORIGIN = 0x00200000, LENGTH = 0x00100000
}

/* Stack size configuration */
_stack_size = 0x10000;       /* 64KB stack */
_slave_stack_size = 0x4000;  /* 16KB stack of the second CPU */

SECTIONS
{
    /* Code section, with the startup code first */
    .text : ALIGN(4) {
        __text_start = .;
        KEEP(*(.text.start))
        *(.text)
        *(.text.*)
        . = ALIGN(4);
        __text_end = .;
        _etext = .;
    } > HWRAM

    /* Read-only data */
    .rodata : ALIGN(4) {
        *(.rodata)
        *(.rodata.*)
        . = ALIGN(4);
    } > HWRAM

    /* Constructors, which the startup code calls */
    .init_array : ALIGN(4) {
        __init_array_start = .;
        KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*)))
        KEEP(*(.init_array))
        KEEP(*(.ctors))
        __init_array_end = .;
    } > HWRAM

    /* Initialized data section */
    .data : ALIGN(4) {
        __data_start = .;
        _data_start = .;
        *(.data)
        *(.data.*)
        *(.sdata)
        *(.sdata.*)
        . = ALIGN(4);
        __data_end = .;
        _edata = .;
    } > HWRAM

    /* Uninitialized data section, which is not part of the program's file */
    .bss (NOLOAD) : ALIGN(4) {
        __bss_start = .;
        *(.bss)
        *(.bss.*)
        *(.sbss)
        *(.sbss.*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > HWRAM

    /* Discard these sections */
    /DISCARD/ : {
        *(.note.*)
        *(.comment)
        *(.eh_frame)
    }
}

/* The stacks grow down from the end of the memory */
_stack_top = ORIGIN(HWRAM) + LENGTH(HWRAM);
_slave_stack_top = _stack_top - _stack_size;
__stack_bottom = _slave_stack_top - _slave_stack_size;
ASSERT(__bss_end <= __stack_bottom, "The program is too large: no memory is left for the stacks")

/* Memory that a program can use as it wants. C puts one underscore before its
   names: this is "extern char _heap_start[];" there */
__heap_start = ORIGIN(LWRAM);
__heap_end = ORIGIN(LWRAM) + LENGTH(LWRAM);
