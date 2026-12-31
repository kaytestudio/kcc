/**
 * @file sh2_target.c
 * @brief SH-2 instructions for host_codegen.c, and their layout in memory.
 */

#include "kcc.h"
#include "sh2_target.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>

// ---------------------------------------------------------------------------
// Instructions
// ---------------------------------------------------------------------------

#define HELPER_PREFIX "___kcc_"

static void emit_line(CodeGenerator *cg, const char *text) { codegen_emit(cg, "    %s", text); }

static void emit_label(CodeGenerator *cg, int label) { codegen_emit(cg, ".L%d:", label); }

void sh2_const(CodeGenerator *cg, int reg, long value) {
    codegen_emit(cg, "\001const %d %d", reg, (int)(uint32_t)value);
}

void sh2_symbol(CodeGenerator *cg, int reg, const char *prefix, const char *name) {
    codegen_emit(cg, "\001addr %d %s%s", reg, prefix, name);
}

void sh2_add(CodeGenerator *cg, int reg, long value) {
    if (!value) return;
    if (value >= -128 && value <= 127) {
        codegen_emit(cg, "    add #%ld,r%d", value, reg);
    } else {
        sh2_const(cg, 3, value);
        codegen_emit(cg, "    add r3,r%d", reg);
    }
}

/** Puts the address of something `below` bytes under the frame pointer into a register. */
void sh2_frame_address(CodeGenerator *cg, int reg, int below) {
    sh2_const(cg, reg, -(long)below);
    codegen_emit(cg, "    add r14,r%d", reg);
}

void sh2_reserve_stack(CodeGenerator *cg, int size) { sh2_add(cg, 15, -(long)size); }

void sh2_stack_address(CodeGenerator *cg, int reg, int offset) {
    sh2_const(cg, reg, offset);
    codegen_emit(cg, "    add r15,r%d", reg);
}

void sh2_stack_load(CodeGenerator *cg, int reg, int offset) {
    if (offset <= 60) {
        codegen_emit(cg, "    mov.l @(%d,r15),r%d", offset, reg);
    } else {
        sh2_stack_address(cg, reg, offset);
        codegen_emit(cg, "    mov.l @r%d,r%d", reg, reg);
    }
}

void sh2_stack_store(CodeGenerator *cg, int reg, int offset) {
    if (offset <= 60) {
        codegen_emit(cg, "    mov.l r%d,@(%d,r15)", reg, offset);
    } else {
        sh2_stack_address(cg, 3, offset);
        codegen_emit(cg, "    mov.l r%d,@r3", reg);
    }
}

/** Replaces the address in r0 with the value there. */
void sh2_load(CodeGenerator *cg, int size, bool zero, bool unaligned) {
    if (size > 1 && unaligned) {
        // The CPU refuses unaligned access, so go byte by byte, the highest first
        emit_line(cg, "mov r0,r3");
        emit_line(cg, "mov.b @r3+,r0");
        for (int i = 1; i < size; i++) {
            emit_line(cg, "mov.b @r3+,r7");
            emit_line(cg, "extu.b r7,r7");
            emit_line(cg, "shll8 r0");
            emit_line(cg, "or r7,r0");
        }
        sh2_narrow(cg, size, zero);
        return;
    }
    emit_line(cg, size == 1 ? "mov.b @r0,r0" : size == 2 ? "mov.w @r0,r0" : "mov.l @r0,r0");
    if (zero) sh2_narrow(cg, size, true);       // these loads extend the sign
}

/** Stores r0 at the address in r1. */
void sh2_store(CodeGenerator *cg, int size, bool unaligned) {
    if (size > 1 && unaligned) {
        emit_line(cg, "mov r0,r3");
        codegen_emit(cg, "    add #%d,r1", size);
        for (int i = 0; i < size; i++) {
            if (i) emit_line(cg, "shlr8 r3");
            emit_line(cg, "mov.b r3,@-r1");
        }
        return;
    }
    emit_line(cg, size == 1 ? "mov.b r0,@r1" : size == 2 ? "mov.w r0,@r1" : "mov.l r0,@r1");
}

void sh2_narrow(CodeGenerator *cg, int size, bool zero) {
    if (size == 1) emit_line(cg, zero ? "extu.b r0,r0" : "exts.b r0,r0");
    if (size == 2) emit_line(cg, zero ? "extu.w r0,r0" : "exts.w r0,r0");
}

/** Copies from the address in r0 to the one in r1, and leaves that in r0 as well. Uses r3, r6 and r7. */
void sh2_copy(CodeGenerator *cg, int size, int piece) {
    int count = size / piece;
    char op = piece == 1 ? 'b' : piece == 2 ? 'w' : 'l';
    if (!count) {
        emit_line(cg, "mov r1,r0");
        return;
    }
    emit_line(cg, "mov r1,r6");
    int loop = -1, repeat = count;
    if (count > 8) {
        loop = cg->label_counter++;
        sh2_const(cg, 7, count);
        emit_label(cg, loop);
        repeat = 1;
    }
    for (int i = 0; i < repeat; i++) {
        codegen_emit(cg, "    mov.%c @r0+,r3", op);
        codegen_emit(cg, "    mov.%c r3,@r1", op);
        codegen_emit(cg, "    add #%d,r1", piece);
    }
    if (loop >= 0) {
        emit_line(cg, "dt r7");
        codegen_emit(cg, "\001if 0 %d", loop);
    }
    emit_line(cg, "mov r6,r1");
    emit_line(cg, "mov r6,r0");
}

void sh2_clear(CodeGenerator *cg, long words) {
    emit_line(cg, "mov #0,r3");
    if (words <= 8) {
        for (long i = 0; i < words; i++) codegen_emit(cg, "    mov.l r3,@(%ld,r0)", i * 4);
        return;
    }
    int loop = cg->label_counter++;
    sh2_const(cg, 7, words);
    emit_label(cg, loop);
    emit_line(cg, "mov.l r3,@r0");
    emit_line(cg, "add #4,r0");
    emit_line(cg, "dt r7");
    codegen_emit(cg, "\001if 0 %d", loop);
}

/** Shifts a register by 0 to 31 bits. There are only instructions for 1, 2, 8 and 16. */
static void shift_register(CodeGenerator *cg, int reg, TokenType op, int count, bool is_unsigned) {
    if (op == TOKEN_LEFT_SHIFT || is_unsigned) {
        static const int steps[] = {16, 8, 2, 1};
        for (int i = 0; i < 4; i++) {
            for (; count >= steps[i]; count -= steps[i]) {
                char number[4] = "";
                if (steps[i] > 1) snprintf(number, sizeof(number), "%d", steps[i]);
                codegen_emit(cg, "    shl%c%s r%d", op == TOKEN_LEFT_SHIFT ? 'l' : 'r', number, reg);
            }
        }
        return;
    }
    if (count == 31) {      // only the sign is left
        codegen_emit(cg, "    shll r%d", reg);
        codegen_emit(cg, "    subc r%d,r%d", reg, reg);
        return;
    }
    if (count >= 16) {
        codegen_emit(cg, "    shlr16 r%d", reg);
        codegen_emit(cg, "    exts.w r%d,r%d", reg, reg);
        count -= 16;
    }
    if (count <= 5) {
        while (count--) codegen_emit(cg, "    shar r%d", reg);
        return;
    }
    int loop = cg->label_counter++;
    sh2_const(cg, 3, count);
    emit_label(cg, loop);
    codegen_emit(cg, "    shar r%d", reg);
    emit_line(cg, "dt r3");
    codegen_emit(cg, "\001if 0 %d", loop);
}

void sh2_shift(CodeGenerator *cg, TokenType op, int count, bool is_unsigned) {
    shift_register(cg, 0, op, count, is_unsigned);
}

/** Multiplies a register by a size. Uses r3. */
void sh2_multiply(CodeGenerator *cg, int reg, int size) {
    if (size == 1) return;
    if (reg == 0 && size > 0 && !(size & (size - 1))) {
        int shift = 0;
        while (1 << shift < size) shift++;
        sh2_shift(cg, TOKEN_LEFT_SHIFT, shift, true);
        return;
    }
    sh2_const(cg, 3, size);
    codegen_emit(cg, "    mul.l r3,r%d", reg);
    codegen_emit(cg, "    sts macl,r%d", reg);
}

/** Divides r0 by a size it is a multiple of. An odd number has an inverse for that. */
void sh2_divide_exactly(CodeGenerator *cg, int size) {
    int shift = 0;
    for (; size > 1 && !(size & 1); size >>= 1) shift++;
    if (shift) sh2_shift(cg, TOKEN_RIGHT_SHIFT, shift, false);
    if (size <= 1) return;
    uint32_t inverse = (uint32_t)size;      // right in 3 bits, and each step doubles them
    for (int i = 0; i < 4; i++) inverse *= 2 - (uint32_t)size * inverse;
    sh2_const(cg, 3, (int32_t)inverse);
    emit_line(cg, "mul.l r3,r0");
    emit_line(cg, "sts macl,r0");
}

static void call_division(CodeGenerator *cg, TokenType op, bool is_unsigned, bool wide) {
    char name[32];
    snprintf(name, sizeof(name), "%c%s%s", is_unsigned ? 'u' : 's', op == TOKEN_DIVIDE ? "div" : "mod", wide ? "64" : "32");
    sh2_symbol(cg, 3, HELPER_PREFIX, name);
    codegen_emit(cg, "\001call");
}

bool sh2_operator(CodeGenerator *cg, TokenType op, bool is_unsigned) {
    const char *compare = NULL;
    switch (op) {
        case TOKEN_PLUS:        emit_line(cg, "add r1,r0"); return true;
        case TOKEN_MINUS:
            emit_line(cg, "sub r0,r1");
            emit_line(cg, "mov r1,r0");
            return true;
        case TOKEN_MULTIPLY:
            emit_line(cg, "mul.l r1,r0");
            emit_line(cg, "sts macl,r0");
            return true;
        case TOKEN_DIVIDE:
        case TOKEN_MODULO:      call_division(cg, op, is_unsigned, false); return true;
        case TOKEN_AMPERSAND:   emit_line(cg, "and r1,r0"); return true;
        case TOKEN_PIPE:        emit_line(cg, "or r1,r0"); return true;
        case TOKEN_BITWISE_XOR: emit_line(cg, "xor r1,r0"); return true;

        case TOKEN_LEFT_SHIFT:
        case TOKEN_RIGHT_SHIFT: {
            int loop = cg->label_counter++, done = cg->label_counter++;
            emit_line(cg, "and #31,r0");
            emit_line(cg, "tst r0,r0");
            codegen_emit(cg, "\001if 1 %d", done);
            emit_label(cg, loop);
            emit_line(cg, op == TOKEN_LEFT_SHIFT ? "shll r1" : is_unsigned ? "shlr r1" : "shar r1");
            emit_line(cg, "dt r0");
            codegen_emit(cg, "\001if 0 %d", loop);
            emit_label(cg, done);
            emit_line(cg, "mov r1,r0");
            return true;
        }

        // cmp/gt r0,r1 asks if r1 is greater than r0
        case TOKEN_EQUAL:
        case TOKEN_NOT_EQUAL:     compare = "cmp/eq r0,r1"; break;
        case TOKEN_LESS:          compare = is_unsigned ? "cmp/hi r1,r0" : "cmp/gt r1,r0"; break;
        case TOKEN_LESS_EQUAL:    compare = is_unsigned ? "cmp/hs r1,r0" : "cmp/ge r1,r0"; break;
        case TOKEN_GREATER:       compare = is_unsigned ? "cmp/hi r0,r1" : "cmp/gt r0,r1"; break;
        case TOKEN_GREATER_EQUAL: compare = is_unsigned ? "cmp/hs r0,r1" : "cmp/ge r0,r1"; break;
        default: return false;
    }
    emit_line(cg, compare);
    emit_line(cg, "movt r0");
    if (op == TOKEN_NOT_EQUAL) emit_line(cg, "xor #1,r0");
    return true;
}

// ---------------------------------------------------------------------------
// 64-bit numbers
// ---------------------------------------------------------------------------

void sh2_wide_const(CodeGenerator *cg, long value) {
    sh2_const(cg, 0, value >> 32);
    sh2_const(cg, 1, value);
}

void sh2_wide_push(CodeGenerator *cg) {
    emit_line(cg, "mov.l r1,@-r15");
    emit_line(cg, "mov.l r0,@-r15");
}

void sh2_wide_load(CodeGenerator *cg, bool unaligned) {
    if (!unaligned) {
        emit_line(cg, "mov.l @(4,r0),r1");
        emit_line(cg, "mov.l @r0,r0");
        return;
    }
    emit_line(cg, "mov r0,r2");
    emit_line(cg, "add #4,r0");
    sh2_load(cg, 4, false, true);
    emit_line(cg, "mov r0,r1");
    emit_line(cg, "mov r2,r0");
    sh2_load(cg, 4, false, true);
}

void sh2_wide_store(CodeGenerator *cg, bool unaligned) {
    if (!unaligned) {
        emit_line(cg, "mov.l r0,@r2");
        emit_line(cg, "mov.l r1,@(4,r2)");
        return;
    }
    emit_line(cg, "add #8,r2");
    for (int reg = 1; reg >= 0; reg--) {
        codegen_emit(cg, "    mov r%d,r3", reg);
        for (int i = 0; i < 4; i++) {
            if (i) emit_line(cg, "shlr8 r3");
            emit_line(cg, "mov.b r3,@-r2");
        }
    }
}

void sh2_extend(CodeGenerator *cg, int high, int low, bool zero) {
    if (zero) {
        sh2_const(cg, high, 0);
        return;
    }
    codegen_emit(cg, "    mov r%d,r%d", low, high);
    codegen_emit(cg, "    shll r%d", high);
    codegen_emit(cg, "    subc r%d,r%d", high, high);
}

/** Shifts r0 and r1 by 0 to 63 bits. */
void sh2_wide_shift(CodeGenerator *cg, TokenType op, int count, bool is_unsigned) {
    bool left = op == TOKEN_LEFT_SHIFT;
    if (!count) return;
    if (count >= 32) {
        // One half gets what was in the other
        if (left) emit_line(cg, "mov r1,r0");
        shift_register(cg, 0, op, count - 32, is_unsigned);
        if (left) {
            sh2_const(cg, 1, 0);
        } else {
            emit_line(cg, "mov r0,r1");
            sh2_extend(cg, 0, 1, is_unsigned);
        }
        return;
    }
    // r2 gets the bits that go from one half to the other
    emit_line(cg, left ? "mov r1,r2" : "mov r0,r2");
    shift_register(cg, 2, left ? TOKEN_RIGHT_SHIFT : TOKEN_LEFT_SHIFT, 32 - count, true);
    shift_register(cg, 0, op, count, is_unsigned);
    shift_register(cg, 1, op, count, true);
    emit_line(cg, left ? "or r2,r0" : "or r2,r1");
}

bool sh2_wide_operator(CodeGenerator *cg, TokenType op, bool is_unsigned) {
    const char *low = NULL, *high = NULL;
    switch (op) {
        case TOKEN_PLUS:
            emit_line(cg, "clrt");
            emit_line(cg, "addc r5,r1");
            emit_line(cg, "addc r4,r0");
            return true;
        case TOKEN_MINUS:
            emit_line(cg, "clrt");
            emit_line(cg, "subc r1,r5");
            emit_line(cg, "subc r0,r4");
            emit_line(cg, "mov r5,r1");
            emit_line(cg, "mov r4,r0");
            return true;
        case TOKEN_MULTIPLY:
            emit_line(cg, "mul.l r5,r0");
            emit_line(cg, "sts macl,r0");
            emit_line(cg, "mul.l r1,r4");
            emit_line(cg, "sts macl,r4");
            emit_line(cg, "add r4,r0");
            emit_line(cg, "dmulu.l r1,r5");
            emit_line(cg, "sts mach,r4");
            emit_line(cg, "sts macl,r1");
            emit_line(cg, "add r4,r0");
            return true;
        case TOKEN_DIVIDE:
        case TOKEN_MODULO:
            call_division(cg, op, is_unsigned, true);
            return true;
        case TOKEN_AMPERSAND:
            emit_line(cg, "and r4,r0");
            emit_line(cg, "and r5,r1");
            return true;
        case TOKEN_PIPE:
            emit_line(cg, "or r4,r0");
            emit_line(cg, "or r5,r1");
            return true;
        case TOKEN_BITWISE_XOR:
            emit_line(cg, "xor r4,r0");
            emit_line(cg, "xor r5,r1");
            return true;

        case TOKEN_LEFT_SHIFT:
        case TOKEN_RIGHT_SHIFT: {       // by the int in r0
            int loop = cg->label_counter++, done = cg->label_counter++;
            emit_line(cg, "and #63,r0");
            emit_line(cg, "tst r0,r0");
            codegen_emit(cg, "\001if 1 %d", done);
            emit_label(cg, loop);
            if (op == TOKEN_LEFT_SHIFT) {
                emit_line(cg, "shll r5");
                emit_line(cg, "rotcl r4");
            } else {
                emit_line(cg, is_unsigned ? "shlr r4" : "shar r4");
                emit_line(cg, "rotcr r5");
            }
            emit_line(cg, "dt r0");
            codegen_emit(cg, "\001if 0 %d", loop);
            emit_label(cg, done);
            emit_line(cg, "mov r5,r1");
            emit_line(cg, "mov r4,r0");
            return true;
        }

        case TOKEN_EQUAL:
        case TOKEN_NOT_EQUAL:
            emit_line(cg, "xor r4,r0");
            emit_line(cg, "xor r5,r1");
            emit_line(cg, "or r1,r0");
            emit_line(cg, "tst r0,r0");
            emit_line(cg, "movt r0");
            if (op == TOKEN_NOT_EQUAL) emit_line(cg, "xor #1,r0");
            return true;
        case TOKEN_LESS:          low = "cmp/hi r5,r1"; break;
        case TOKEN_LESS_EQUAL:    low = "cmp/hs r5,r1"; break;
        case TOKEN_GREATER:       low = "cmp/hi r1,r5"; break;
        case TOKEN_GREATER_EQUAL: low = "cmp/hs r1,r5"; break;
        default: return false;
    }
    // The low halves only count when the high ones are equal
    if (op == TOKEN_LESS || op == TOKEN_LESS_EQUAL) high = is_unsigned ? "cmp/hi r4,r0" : "cmp/gt r4,r0";
    else high = is_unsigned ? "cmp/hi r0,r4" : "cmp/gt r0,r4";
    int done = cg->label_counter++;
    emit_line(cg, low);
    emit_line(cg, "movt r1");
    emit_line(cg, "cmp/eq r0,r4");
    codegen_emit(cg, "\001if 1 %d", done);
    emit_line(cg, high);
    emit_line(cg, "movt r1");
    emit_label(cg, done);
    emit_line(cg, "mov r1,r0");
    return true;
}

void sh2_wide_case(CodeGenerator *cg, long low, long high, int label) {
    // Counted from the lowest, one unsigned comparison covers both ends
    uint64_t span = (uint64_t)high - (uint64_t)low;
    emit_line(cg, "mov r0,r4");
    emit_line(cg, "mov r1,r5");
    sh2_const(cg, 3, low);
    sh2_const(cg, 2, low >> 32);
    emit_line(cg, "clrt");
    emit_line(cg, "subc r3,r5");
    emit_line(cg, "subc r2,r4");
    sh2_const(cg, 3, (long)span);
    sh2_const(cg, 2, (long)(span >> 32));
    emit_line(cg, "clrt");
    emit_line(cg, "subc r5,r3");
    emit_line(cg, "subc r4,r2");
    codegen_emit(cg, "\001if 0 %d", label);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

/** r1 by r0. The quotient or remainder is in r0; none uses more than r1 to r7. */
static const char *const division32[] = {
    "udiv32:", "mov #0,r2", "div0u", ".rept 32", "rotcl r1", "div1 r0,r2", ".endr", "rotcl r1", "rts", "mov r1,r0",

    "umod32:", "sts.l pr,@-r15", "mov r1,r6", "bsr NAMEudiv32", "mov r0,r7",
    "mul.l r7,r0", "sts macl,r0", "sub r0,r6", "lds.l @r15+,pr", "rts", "mov r6,r0",

    "sdiv32:", "sts.l pr,@-r15", "mov r1,r6", "xor r0,r6",      // the sign of the result
    "cmp/pz r1", "bt 1f", "neg r1,r1", "1:", "cmp/pz r0", "bt 2f", "neg r0,r0", "2:",
    "bsr NAMEudiv32", "nop", "cmp/pz r6", "bt 3f", "neg r0,r0", "3:", "lds.l @r15+,pr", "rts", "nop",

    "smod32:", "sts.l pr,@-r15", "mov r1,r4", "bsr NAMEsdiv32", "mov r0,r5",
    "mul.l r5,r0", "sts macl,r0", "sub r0,r4", "lds.l @r15+,pr", "rts", "mov r4,r0", NULL};

/** r4 and r5 by r0 and r1. The quotient or remainder is in r0 and r1; none uses more than r2 to r7. */
static const char *const division64[] = {
    // Leaves the quotient in r4 and r5 and the remainder in r6 and r7
    "divide64:", "mov #0,r6", "mov #0,r7", "tst r4,r4", "bf 1f",
    "mov r5,r4", "mov #0,r5", "bra 2f", "mov #32,r2",           // the first half would only be zeros
    "1:", "mov #64,r2", "2:",
    "shll r5", "rotcl r4", "rotcl r7", "rotcl r6",
    "cmp/hi r0,r6", "bt 3f", "cmp/eq r0,r6", "bf 4f", "cmp/hs r1,r7", "bf 4f",
    "3:", "clrt", "subc r1,r7", "subc r0,r6", "add #1,r5",
    "4:", "dt r2", "bf 2b", "rts", "nop",

    "udiv64:", "sts.l pr,@-r15", "bsr NAMEdivide64", "nop", "mov r5,r1", "lds.l @r15+,pr", "rts", "mov r4,r0",

    "umod64:", "sts.l pr,@-r15", "bsr NAMEdivide64", "nop", "mov r7,r1", "lds.l @r15+,pr", "rts", "mov r6,r0",

    "sdiv64:", "sts.l pr,@-r15", "mov r4,r3", "xor r0,r3",      // the sign of the result
    "bsr .Labsolute", "nop", "bsr NAMEdivide64", "nop", "mov r5,r1", "bra .Lfinish", "mov r4,r0",

    "smod64:", "sts.l pr,@-r15", "bsr .Labsolute", "mov r4,r3",   // the sign of the first number
    "bsr NAMEdivide64", "nop", "mov r7,r1", "mov r6,r0",
    ".Lfinish:", "cmp/pz r3", "bt 1f", "clrt", "negc r1,r1", "negc r0,r0", "1:", "lds.l @r15+,pr", "rts", "nop",

    ".Labsolute:", "cmp/pz r4", "bt 1f", "clrt", "negc r5,r5", "negc r4,r4", "1:",
    "cmp/pz r0", "bt 2f", "clrt", "negc r1,r1", "negc r0,r0", "2:", "rts", "nop", NULL};

void sh2_write_helpers(CodeGenerator *cg, unsigned helpers) {
    for (int wide = 0; wide < 2; wide++) {
        if (!(helpers & (1u << wide))) continue;
        // Every file that divides has these; as a group with a name they are only linked once
        codegen_emit(cg, "");
        codegen_emit(cg, ".section .text.kcc_division%d,\"axG\",%%progbits,%sdivision%d,comdat", wide ? 64 : 32, HELPER_PREFIX, wide ? 64 : 32);
        codegen_emit(cg, ".p2align 2");
        for (const char *const *line = wide ? division64 : division32; *line; line++) {
            const char *text = *line, *name = strstr(text, "NAME");
            size_t length = strlen(text);
            bool is_label = text[length - 1] == ':';
            if (is_label && (*text == '.' || isdigit((unsigned char)*text))) {
                codegen_emit(cg, "%s", text);
            } else if (is_label) {
                codegen_emit(cg, ".globl %s%.*s", HELPER_PREFIX, (int)length - 1, text);
                codegen_emit(cg, ".hidden %s%.*s", HELPER_PREFIX, (int)length - 1, text);
                codegen_emit(cg, "%s%s", HELPER_PREFIX, text);
            } else if (name) {
                codegen_emit(cg, "    %.*s%s%s", (int)(name - text), text, HELPER_PREFIX, name + 4);
            } else {
                codegen_emit(cg, "    %s", text);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Layout
// ---------------------------------------------------------------------------

typedef enum { PLAIN, LABEL, CONSTANT, ADDRESS, JUMP, BRANCH, CALL, RETURN, ASSEMBLY } ItemKind;

typedef struct {
    ItemKind kind;
    const char *text;       // the instruction, symbol or assembly
    const char *slot;       // what runs in the delay slot, or NULL
    int reg;                // CONSTANT and ADDRESS; for BRANCH the T bit it wants
    long value;             // a constant or a label's number
    int reach;              // JUMP and BRANCH: how far this form goes, 0 to 2
    int over;               // a label for a longer branch to skip to
    bool pooled;            // it reads a constant from memory
    int pool;               // the number of that constant
    bool pool_after;        // the waiting constants go after this item
    long at;                // no less than its distance from the start
} Item;

typedef struct {
    Item *items;
    int count, cap;
} ItemList;

/** A constant in memory: a number, a symbol, or a label's address. */
typedef struct {
    ItemKind kind;
    const char *text;
    long value;
    int after;              // the item it is written behind
    long first_use;
} PoolEntry;

typedef struct {
    PoolEntry *entries;
    int count, cap;
} Pool;

static void *grow(void *array, int count, int *cap, size_t size) {
    if (count < *cap) return array;
    *cap = *cap ? *cap * 2 : 64;
    array = realloc(array, (size_t)*cap * size);
    if (!array) error_fatal("Out of memory in code generator");
    return array;
}

static Item *add_item(ItemList *list, ItemKind kind, const char *text) {
    list->items = grow(list->items, list->count, &list->cap, sizeof(Item));
    Item *item = &list->items[list->count++];
    *item = (Item){.kind = kind, .text = text, .over = -1};
    return item;
}

/** Splits the text, which it changes, into items. */
static void read_items(ItemList *list, char *text) {
    char *next, *assembly = NULL;
    for (char *line = text; *line; line = next) {
        next = line + strcspn(line, "\n");
        char *end = next;
        if (*next) next++;
        if (assembly) {
            if (strncmp(line, "\001end", 4) != 0) continue;
            line[-1] = '\0';        // the end of the line before
            add_item(list, ASSEMBLY, assembly);
            assembly = NULL;
            continue;
        }
        *end = '\0';
        if (line[0] == '.' && line[1] == 'L') {
            add_item(list, LABEL, NULL)->value = strtol(line + 2, NULL, 10);
        } else if (*line != '\001') {
            line += strspn(line, " ");
            if (*line) add_item(list, PLAIN, line);
        } else {
            char *word = line + 1, *rest = strchr(word, ' ');
            if (rest) *rest++ = '\0';
            if (strcmp(word, "asm") == 0) {
                assembly = next;
            } else if (strcmp(word, "call") == 0) {
                add_item(list, CALL, NULL);
            } else if (strcmp(word, "return") == 0) {
                add_item(list, RETURN, NULL)->slot = rest;
            } else if (strcmp(word, "jump") == 0) {
                add_item(list, JUMP, NULL)->value = strtol(rest, NULL, 10);
            } else {
                char *second;
                int number = (int)strtol(rest, &second, 10);
                second++;
                Item *item = add_item(list, *word == 'c' ? CONSTANT : *word == 'a' ? ADDRESS : BRANCH, second);
                item->reg = number;
                if (item->kind != ADDRESS) item->value = strtol(second, NULL, 10);
            }
        }
    }
}

/** True if an instruction names this register. */
static bool mentions(const char *text, int reg) {
    for (const char *at = text; (at = strchr(at, 'r')) != NULL; at++) {
        if (at > text && isalnum((unsigned char)at[-1])) continue;
        char *end;
        if (isdigit((unsigned char)at[1]) && strtol(at + 1, &end, 10) == reg) return true;
    }
    return false;
}

static bool item_mentions(const Item *item, int reg) {
    return item->kind == PLAIN ? mentions(item->text, reg) : item->reg == reg;
}

static bool is_value(const Item *item) {
    return item->kind == PLAIN || item->kind == CONSTANT || item->kind == ADDRESS;
}

static bool is_text(const Item *item, const char *text) {
    return item->kind == PLAIN && strcmp(item->text, text) == 0;
}

/** Shortens what the generator wrote one piece at a time. */
static void simplify(ItemList *list) {
    int kept = 0;
    Item *items = list->items;
    for (int i = 0; i < list->count; i++) {
        Item item = items[i];
        // Nothing gets to what follows a jump, up to the next label
        if (kept && (items[kept - 1].kind == JUMP || items[kept - 1].kind == RETURN) &&
            item.kind != LABEL && item.kind != ASSEMBLY) continue;
        // A jump to what comes next anyway
        if (item.kind == LABEL) {
            int at = kept;
            while (at && items[at - 1].kind == LABEL) at--;
            if (at && items[at - 1].kind == JUMP && items[at - 1].value == item.value) {
                memmove(&items[at - 1], &items[at], (size_t)(kept - at) * sizeof(Item));
                kept--;
            }
        }
        // The first operand can wait in r1 if nothing before the second needs that or the stack
        if (is_text(&item, "mov.l @r15+,r1")) {
            int at = kept - 1;
            while (at >= 0 && is_value(&items[at]) && !item_mentions(&items[at], 1) && !item_mentions(&items[at], 15)) at--;
            if (at >= 0 && is_text(&items[at], "mov.l r0,@-r15")) {
                items[at].text = "mov r0,r1";
                continue;
            }
        }
        // A comparison has already set the T bit that testing its result would
        if (is_text(&item, "tst r0,r0") && kept && i + 1 < list->count && items[i + 1].kind == BRANCH) {
            bool is_not = is_text(&items[kept - 1], "xor #1,r0");
            int from = kept - 1 - is_not;
            if (from >= 0 && is_text(&items[from], "movt r0")) {
                if (!is_not) items[i + 1].reg = !items[i + 1].reg;
                continue;
            }
        }
        items[kept++] = item;
    }
    list->count = kept;

    // The instruction after a jump or call runs before it, so one from before can go there
    kept = 0;
    for (int i = 0; i < list->count; i++) {
        Item item = items[i];
        if (item.kind == JUMP && kept && items[kept - 1].kind == PLAIN && !mentions(items[kept - 1].text, 3)) {
            item.slot = items[--kept].text;
        }
        if (item.kind == CALL && kept > 1 && items[kept - 1].kind == ADDRESS && items[kept - 2].kind == PLAIN &&
            !mentions(items[kept - 2].text, 3)) {
            item.slot = items[kept - 2].text;
            items[kept - 2] = items[kept - 1];
            kept--;
        }
        items[kept++] = item;
    }
    list->count = kept;
}

/** The most bytes that inline assembly could take. The assembler refuses what doesn't reach after all. */
static long assembly_size(const char *text) {
    long size = 0;
    for (const char *at = text; *at; ) {
        size_t length = strcspn(at, "\n;");
        const char *start = at + strspn(at, " \t");
        if (start < at + length) size += *start == '.' ? 16 + 4 * (long)length : 4;
        at += length;
        if (*at) at++;
    }
    return size + 4;
}

/** The constants that two instructions make, without reading memory: 128 to 255, and small ones times 256. */
static bool is_short_const(long value) {
    return (value >= -128 && value <= 255) || (value % 256 == 0 && value / 256 >= -128 && value / 256 <= 127);
}

static long item_size(const Item *item) {
    static const int jumps[] = {4, 6, 6}, branches[] = {2, 6, 8};
    switch (item->kind) {
        case PLAIN:    return 2;
        case CONSTANT: return item->pooled || (item->value >= -128 && item->value <= 127) ? 2 : 4;
        case ADDRESS:  return 2;
        case JUMP:     return jumps[item->reach];
        case BRANCH:   return branches[item->reach];
        case CALL:
        case RETURN:   return 4;
        case ASSEMBLY: return assembly_size(item->text);
        case LABEL:    return 0;
    }
    return 0;
}

/** Finds the constant an item needs among the ones not written yet, or adds it. */
static int pool_constant(Pool *pool, int first, const Item *item, long at) {
    ItemKind kind = item->kind == BRANCH ? JUMP : item->kind;
    for (int i = first; i < pool->count; i++) {
        PoolEntry *entry = &pool->entries[i];
        if (entry->kind == kind && (kind == ADDRESS ? strcmp(entry->text, item->text) == 0 : entry->value == item->value)) return i;
    }
    pool->entries = grow(pool->entries, pool->count, &pool->cap, sizeof(PoolEntry));
    pool->entries[pool->count] = (PoolEntry){kind, item->text, item->value, -1, at};
    return pool->count++;
}

#define POOL_REACH 960      // of 1020 bytes, as what counts here is only an estimate
#define JUMP_REACH 4000     // of 4094
#define BRANCH_REACH 240    // of 254

/** Chooses where the constants go and works out how far everything is from the start. */
static void place(ItemList *list, Pool *pool) {
    long at = 0;
    int first = 0;          // the first constant that is not written yet
    pool->count = 0;
    for (int i = 0; i < list->count; i++) {
        Item *item = &list->items[i];
        long size = item_size(item), waiting = pool->count - first;
        // Leave room for this item, a jump over the constants, and one more of them
        if (i && waiting && at + size + 6 + 4 * (waiting + 1) - pool->entries[first].first_use > POOL_REACH) {
            Item *before = &list->items[i - 1];
            if (!before->pool_after) {
                before->pool_after = true;
                bool jumps = before->kind == JUMP || before->kind == RETURN;
                at += (jumps ? 2 : 6) + 4 * waiting;
                for (; first < pool->count; first++) pool->entries[first].after = i - 1;
            }
        }
        item->at = at;
        item->pool_after = false;
        if (item->pooled || ((item->kind == JUMP || item->kind == BRANCH) && item->reach == 2)) {
            item->pool = pool_constant(pool, first, item, at);
        }
        at += size;
        waiting = pool->count - first;
        bool ends = item->kind == JUMP || item->kind == RETURN;
        if (waiting && (i + 1 == list->count || (ends && at - pool->entries[first].first_use > POOL_REACH / 2))) {
            item->pool_after = true;
            at += (ends ? 2 : 6) + 4 * waiting;
            for (; first < pool->count; first++) pool->entries[first].after = i;
        }
    }
}

/** Lengthens the jumps that don't reach. Returns whether there were any. */
static bool lengthen(ItemList *list, long *labels, int first_label) {
    bool changed = false;
    for (int i = 0; i < list->count; i++) {
        if (list->items[i].kind == LABEL) labels[list->items[i].value - first_label] = list->items[i].at;
    }
    for (int i = 0; i < list->count; i++) {
        Item *item = &list->items[i];
        if (item->kind != JUMP && item->kind != BRANCH) continue;
        long distance = labs(labels[item->value - first_label] - item->at);
        int reach = distance > JUMP_REACH ? 2 : item->kind == BRANCH && distance > BRANCH_REACH ? 1 : 0;
        if (reach <= item->reach) continue;
        item->reach = reach;
        changed = true;
    }
    return changed;
}

static void write_jump(FILE *out, const Item *item, int pool_label) {
    if (item->reach == 2) {
        fprintf(out, "    mov.l .L%d,r3\n    jmp @r3\n", pool_label + item->pool);
    } else {
        fprintf(out, "    bra .L%ld\n", item->value);
    }
    fprintf(out, "    %s\n", item->slot ? item->slot : "nop");
}

static void write_item(FILE *out, const Item *item, int pool_label) {
    switch (item->kind) {
        case PLAIN:
            fprintf(out, "    %s\n", item->text);
            break;
        case LABEL:
            fprintf(out, ".L%ld:\n", item->value);
            break;
        case CONSTANT:
            if (item->pooled) {
                fprintf(out, "    mov.l .L%d,r%d\n", pool_label + item->pool, item->reg);
            } else if (item->value >= -128 && item->value <= 127) {
                fprintf(out, "    mov #%ld,r%d\n", item->value, item->reg);
            } else if (item->value > 0 && item->value <= 255) {
                fprintf(out, "    mov #%ld,r%d\n    extu.b r%d,r%d\n", item->value - 256, item->reg, item->reg, item->reg);
            } else {
                fprintf(out, "    mov #%ld,r%d\n    shll8 r%d\n", item->value / 256, item->reg, item->reg);
            }
            break;
        case ADDRESS:
            fprintf(out, "    mov.l .L%d,r%d\n", pool_label + item->pool, item->reg);
            break;
        case JUMP:
            write_jump(out, item, pool_label);
            break;
        case BRANCH:
            if (!item->reach) {
                fprintf(out, "    b%c .L%ld\n", item->reg ? 't' : 'f', item->value);
                break;
            }
            fprintf(out, "    b%c .L%d\n", item->reg ? 'f' : 't', item->over);
            write_jump(out, item, pool_label);
            fprintf(out, ".L%d:\n", item->over);
            break;
        case CALL:
            fprintf(out, "    jsr @r3\n    %s\n", item->slot ? item->slot : "nop");
            break;
        case RETURN:
            fprintf(out, "    rts\n    %s\n", item->slot);
            break;
        case ASSEMBLY:
            fprintf(out, "%s\n", item->text);
            break;
    }
}

unsigned sh2_lay_out(FILE *out, const char *code, size_t length, int *next_label) {
    char *text = malloc(length + 1);
    if (!text) error_fatal("Out of memory in code generator");
    memcpy(text, code, length);
    text[length] = '\0';
    ItemList list = {0};
    read_items(&list, text);
    simplify(&list);

    long first_label = LONG_MAX, last_label = 0;
    for (int i = 0; i < list.count; i++) {
        Item *item = &list.items[i];
        item->pooled = item->kind == ADDRESS || (item->kind == CONSTANT && !is_short_const(item->value));
        if (item->kind == BRANCH) item->over = (*next_label)++;
        if (item->kind != LABEL) continue;
        if (item->value < first_label) first_label = item->value;
        if (item->value > last_label) last_label = item->value;
    }
    if (first_label > last_label) first_label = last_label = 0;
    long *labels = calloc((size_t)(last_label - first_label) + 1, sizeof(long));
    if (!labels) error_fatal("Out of memory in code generator");

    // Every change makes the code longer, which can put more out of reach
    Pool pool = {0};
    do place(&list, &pool);
    while (lengthen(&list, labels, (int)first_label));

    int pool_label = *next_label, written = 0;
    *next_label += pool.count;
    for (int i = 0; i < list.count; i++) {
        Item *item = &list.items[i];
        write_item(out, item, pool_label);
        if (!item->pool_after) continue;
        int over = -1;
        if (item->kind != JUMP && item->kind != RETURN) {
            over = (*next_label)++;
            fprintf(out, "    bra .L%d\n    nop\n", over);
        }
        fprintf(out, "    .p2align 2\n");
        for (; written < pool.count && pool.entries[written].after == i; written++) {
            PoolEntry *entry = &pool.entries[written];
            fprintf(out, ".L%d:\n", pool_label + written);
            if (entry->kind == ADDRESS) fprintf(out, "    .long %s\n", entry->text);
            else if (entry->kind == JUMP) fprintf(out, "    .long .L%ld\n", entry->value);
            else fprintf(out, "    .long %ld\n", entry->value);
        }
        if (over >= 0) fprintf(out, ".L%d:\n", over);
    }
    unsigned helpers = 0;
    for (int i = 0; i < pool.count; i++) {
        const char *name = pool.entries[i].text;
        if (pool.entries[i].kind != ADDRESS || strncmp(name, HELPER_PREFIX, strlen(HELPER_PREFIX)) != 0) continue;
        helpers |= strstr(name, "64") ? 2 : 1;
    }
    free(labels);
    free(pool.entries);
    free(list.items);
    free(text);
    return helpers;
}
