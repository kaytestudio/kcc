! ===========================================================================
! saturn_sdk/crt0.S - Saturn C Runtime Startup
! ===========================================================================

! The boot ROM jumps to the first byte of the program, so the linker script
! puts this section before all others.
    .section .text.start,"ax",@progbits
    .align 2
    .global _start
_start:
    stc     sr,r0               ! no interrupts until the hardware is ready
    or      #0xF0,r0
    ldc     r0,sr
    mov.l   stack_addr,r15

    ! Clear BSS section
    mov.l   bss_start_addr,r1
    mov.l   bss_end_addr,r2
    mov     #0,r0
    bra     clear_bss_test
    nop
clear_bss_loop:
    mov.l   r0,@r1
    add     #4,r1
clear_bss_test:
    cmp/hs  r2,r1
    bf      clear_bss_loop

    ! Initialize Saturn hardware
    mov.l   saturn_init_addr,r0
    jsr     @r0
    nop

    ! Call global constructors
    mov.l   init_start_addr,r8
    mov.l   init_end_addr,r9
    bra     init_test
    nop
init_loop:
    mov.l   @r8+,r0
    jsr     @r0
    nop
init_test:
    cmp/hs  r9,r8
    bf      init_loop

    ! Call main function: main(0, 0)
    mov.l   main_addr,r0
    mov     #0,r4
    jsr     @r0
    mov     #0,r5

    ! If main returns, loop forever
    .global _exit
_exit:
    bra     _exit
    nop

    .align 2
stack_addr:         .long _stack_top
bss_start_addr:     .long __bss_start
bss_end_addr:       .long __bss_end
saturn_init_addr:   .long _saturn_init
init_start_addr:    .long __init_array_start
init_end_addr:      .long __init_array_end
main_addr:          .long _main

! ===========================================================================
! Interrupts
! ===========================================================================
! An interrupt can come between any two instructions, so all registers that a C
! function may change are kept. saturn_init puts the addresses in _saturn_vectors
! into the table of the CPU. Each one calls saturn_interrupt(its number).

    .section .text
    .align 2
    .altmacro
    .macro  entry number
interrupt_\number:
    mov.l   r0,@-r15
    bra     interrupt
    mov     #\number,r0
    .endm

    .set    number,0
    .rept   14
    entry   %number
    .set    number,number+1
    .endr

interrupt:
    mov.l   r1,@-r15
    mov.l   r2,@-r15
    mov.l   r3,@-r15
    mov.l   r4,@-r15
    mov.l   r5,@-r15
    mov.l   r6,@-r15
    mov.l   r7,@-r15
    sts.l   pr,@-r15
    sts.l   mach,@-r15
    sts.l   macl,@-r15
    mov.l   interrupt_addr,r1
    jsr     @r1
    mov     r0,r4
    lds.l   @r15+,macl
    lds.l   @r15+,mach
    lds.l   @r15+,pr
    mov.l   @r15+,r7
    mov.l   @r15+,r6
    mov.l   @r15+,r5
    mov.l   @r15+,r4
    mov.l   @r15+,r3
    mov.l   @r15+,r2
    mov.l   @r15+,r1
    mov.l   @r15+,r0
    rte                         ! has taken its own values off the stack
    nop                         ! when this instruction runs

    .align 2
interrupt_addr:     .long _saturn_interrupt

    .macro  address number
    .long   interrupt_\number
    .endm

    .section .rodata
    .align 2
    .global _saturn_vectors
_saturn_vectors:
    .set    number,0
    .rept   14
    address %number
    .set    number,number+1
    .endr
