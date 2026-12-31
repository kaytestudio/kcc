! Starts a test program in QEMU, and checks that main leaves the registers alone that it has to
 .section .text.start,"ax"
 .global _start
_start: mov.l spv,r15
 mov.l bs,r0
 mov.l be,r1
 mov #0,r2
1: cmp/hs r1,r0
 bt 2f
 mov.l r2,@r0
 bra 1b
 add #4,r0
2: mov.l r8v,r8
 mov.l r8v,r13
 mov.l m,r3
 jsr @r3
 nop
 ! registers that belong to the caller must survive
 mov.l r8v,r1
 cmp/eq r1,r8
 bf bad
 cmp/eq r1,r13
 bf bad
 mov.l spv,r1
 cmp/eq r1,r15
 bt ok
bad: mov #99,r0
ok: mov r0,r4
 mov.l f,r3
 jsr @r3
 nop
 .align 2
spv: .long stack_top
bs: .long ___bss_start
be: .long ___bss_end
m: .long _main
f: .long _finish
r8v: .long 0x12345678
 .section .bss
 .align 4
 .space 262144
stack_top:
