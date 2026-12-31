// Inline assembly without operands. The first statement defines a function in
// the middle of main and jumps over it; both names are given because macOS
// puts an underscore in front of C names.
#include <stdio.h>

int asm_answer(void);

int main() {
#ifdef __aarch64__
    asm("b 1f\n\t.globl _asm_answer\n\t.globl asm_answer\n"
        "_asm_answer:\nasm_answer:\n\tmov w0, #42\n\tret\n1:");
#else
    asm("jmp 1f\n\t.globl _asm_answer\n\t.globl asm_answer\n"
        "_asm_answer:\nasm_answer:\n\tmovl $42, %eax\n\tretq\n1:");
#endif
    int before = 7;
    __asm__ volatile("nop");
    __asm("nop" : : : "memory", "cc");
    printf("%d %d\n", asm_answer(), before);
    return asm_answer() - 40;
}
