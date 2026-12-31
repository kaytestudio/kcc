! The other side of the calls in abi.c, written by hand from the SH-2 calling
! rules that GCC uses: words in r4 to r7 and then on the stack, results in r0
! (and r1), and r2 for the address of a struct that is returned in memory.
 .text
 .align 2

! int asm_digits(int a, ..., int f): each argument is a decimal digit
 .global _asm_digits
_asm_digits:
 mov #10,r3
 mov r4,r0
 mul.l r3,r0
 sts macl,r0
 add r5,r0
 mul.l r3,r0
 sts macl,r0
 add r6,r0
 mul.l r3,r0
 sts macl,r0
 add r7,r0
 mul.l r3,r0
 sts macl,r0
 mov.l @r15,r1
 add r1,r0
 mul.l r3,r0
 sts macl,r0
 mov.l @(4,r15),r1
 rts
 add r1,r0

! int asm_struct(int a, struct twelve b, int c): b in r5 to r7, c on the stack
 .global _asm_struct
_asm_struct:
 mov r4,r0
 xor r5,r0
 xor r6,r0
 xor r7,r0
 mov.l @r15,r1
 rts
 xor r1,r0

! int asm_split(int a, int b, int c, struct twelve d): one word of d in r7
 .global _asm_split
_asm_split:
 mov r7,r0
 mov.l @r15,r1
 shll8 r1
 add r1,r0
 mov.l @(4,r15),r1
 shll16 r1
 rts
 add r1,r0

! int asm_small(struct one a, struct three b): at the end of their words
 .global _asm_small
_asm_small:
 extu.b r4,r0
 shll16 r0
 shll8 r0
 shll8 r5
 shlr8 r5
 rts
 or r5,r0

! struct eight asm_eight(int a, int b)
 .global _asm_eight
_asm_eight:
 mov r5,r0
 rts
 mov r4,r1

! struct twelve asm_twelve(int a)
 .global _asm_twelve
_asm_twelve:
 mov.l r4,@r2
 add #1,r4
 mov.l r4,@(4,r2)
 add #1,r4
 mov.l r4,@(8,r2)
 rts
 mov r2,r0

! struct bytes asm_bytes(int a): four bytes, but not aligned like a number
 .global _asm_bytes
_asm_bytes:
 mov.l r4,@r2
 rts
 mov #0,r0

! int asm_calls_c(int (*f)(int, struct twelve, struct one, ...)): calls it with
! 1, {2, 3, 4}, {5}, 6 and 7, and returns 1000 times its result, or -1 if it
! changed a register that is not its own
 .global _asm_calls_c
_asm_calls_c:
 mov.l r8,@-r15
 mov.l r13,@-r15
 mov.l r14,@-r15
 sts.l pr,@-r15
 mov r4,r3
 mov #81,r8
 mov #82,r13
 mov #83,r14
 mov #7,r0
 mov.l r0,@-r15
 mov #6,r0
 mov.l r0,@-r15
 mov #5,r0
 mov.l r0,@-r15
 mov #1,r4
 mov #2,r5
 mov #3,r6
 jsr @r3
 mov #4,r7
 add #12,r15
 mov r0,r1
 mov r8,r0
 cmp/eq #81,r0
 bf wrong
 mov r13,r0
 cmp/eq #82,r0
 bf wrong
 mov r14,r0
 cmp/eq #83,r0
 bf wrong
 mov.w thousand,r0
 mul.l r1,r0
 bra leave
 sts macl,r0
wrong:
 mov #-1,r0
leave:
 lds.l @r15+,pr
 mov.l @r15+,r14
 mov.l @r15+,r13
 rts
 mov.l @r15+,r8
thousand: .word 1000
 .align 2

! int asm_gets_twelve(struct twelve (*f)(int)): the struct goes where r2 says
 .global _asm_gets_twelve
_asm_gets_twelve:
 sts.l pr,@-r15
 add #-12,r15
 mov r15,r2
 jsr @r4
 mov #9,r4
 mov.l @r15+,r0
 mov.l @r15+,r1
 shll8 r1
 add r1,r0
 mov.l @r15+,r1
 shll16 r1
 add r1,r0
 lds.l @r15+,pr
 rts
 nop

! long long asm_wide(int a, long long b, long long c): b in r5 (high) and r6, c
! in r7 and on the stack. Returns b - c + a.
 .global _asm_wide
_asm_wide:
 mov.l @r15,r3
 clrt
 subc r3,r6
 subc r7,r5
 mov #0,r3
 clrt
 addc r4,r6
 addc r3,r5
 mov r5,r0
 rts
 mov r6,r1

! int asm_calls_wide(long long (*f)(int a, long long b, int c, long long d)):
! passes 1, 2 * 2^32 + 3, 4 and 5 * 2^32 + 6, and xors the halves of the result
 .global _asm_calls_wide
_asm_calls_wide:
 sts.l pr,@-r15
 mov r4,r0
 mov #6,r1
 mov.l r1,@-r15
 mov #5,r1
 mov.l r1,@-r15
 mov #1,r4
 mov #2,r5
 mov #3,r6
 jsr @r0
 mov #4,r7
 add #8,r15
 shll8 r0
 xor r1,r0
 lds.l @r15+,pr
 rts
 nop
