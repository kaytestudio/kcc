#ifndef SH2_TARGET_H
#define SH2_TARGET_H

#include "types.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

/*
 * Instructions for the SH-2, the Sega Saturn's CPU, which host_codegen.c uses.
 *
 * A value is in r0 and a second operand in r1. r2 is only used to keep the old
 * value of x++, r3 is for anything short, and r4 to r7 are for arguments and
 * copying. r14 is the frame pointer. Every temporary takes 4 bytes of stack.
 *
 * These write instructions, and notes for sh2_lay_out that start with \001:
 *   \001const R V      puts a constant in register R
 *   \001addr R S       puts the address of symbol S in register R
 *   \001jump L         goes to label L
 *   \001if T L         goes to label L if the T bit is T
 *   \001call           calls the function at the address in r3
 *   \001return TEXT    returns, running one more instruction on the way
 *   \001asm            inline assembly follows, up to \001end
 */

void sh2_const(CodeGenerator *cg, int reg, long value);
void sh2_symbol(CodeGenerator *cg, int reg, const char *prefix, const char *name);
void sh2_add(CodeGenerator *cg, int reg, long value);       // uses r3, so not for r3
void sh2_frame_address(CodeGenerator *cg, int reg, int below);

void sh2_reserve_stack(CodeGenerator *cg, int size);        // gives it back if negative
void sh2_stack_address(CodeGenerator *cg, int reg, int offset);
void sh2_stack_load(CodeGenerator *cg, int reg, int offset);
void sh2_stack_store(CodeGenerator *cg, int reg, int offset);

void sh2_load(CodeGenerator *cg, int size, bool zero, bool unaligned);
void sh2_store(CodeGenerator *cg, int size, bool unaligned);
void sh2_narrow(CodeGenerator *cg, int size, bool zero);
void sh2_copy(CodeGenerator *cg, int size, int piece);
void sh2_clear(CodeGenerator *cg, long words);              // from the address in r0

/** Applies an operator to r1 and r0. Returns false for one there is no code for. */
bool sh2_operator(CodeGenerator *cg, TokenType op, bool is_unsigned);
void sh2_shift(CodeGenerator *cg, TokenType op, int count, bool is_unsigned);   // r0 by a constant
void sh2_multiply(CodeGenerator *cg, int reg, int size);
void sh2_divide_exactly(CodeGenerator *cg, int size);       // when there is no remainder

/**
 * Writes a function's code with the notes turned into instructions. Branches
 * and constants only reach a short way on this CPU, so what each becomes
 * depends on how far apart things are.
 */
void sh2_lay_out(FILE *out, const char *code, size_t length, int *next_label);

#endif
