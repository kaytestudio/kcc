/**
 * @file host_codegen.c
 * @brief Native code generation for arm64 and x86-64, on macOS and Linux.
 *
 * The target is chosen at run time (codegen->target), so one kcc binary can
 * generate code for either CPU whichever one it runs on.
 *
 * Model: every expression leaves its value in x0 / rax, extended to 64 bits:
 * with zeros if its type is unsigned, otherwise with copies of the sign. Temporaries go on the stack in 16-byte slots, which keeps the stack
 * aligned for calls at all times. Locals live below the frame pointer.
 *
 * Anything the generator cannot translate is reported as an error; it never
 * emits a placeholder and carries on.
 */

#include "kcc.h"
#include "builtins.h"

#include <stdint.h>

#define MAX_LOOP_DEPTH 64
#define MAX_CALL_ARGS 64

/** A value type: a base type, a pointer depth, and an array length (0 = not an array). */
typedef struct {
    DataType base;
    int ptr;
    int array;
} CType;

typedef struct {
    char *name;
    CType type;
    int offset;     // distance below the frame pointer (locals only)
} Variable;

typedef struct HostState {
    Variable *locals;
    int local_count, local_cap;
    Variable *globals;
    int global_count, global_cap;
    ASTNode **functions;
    int function_count, function_cap;
    char **strings;
    int string_count, string_cap;
    char **warned;
    int warned_count, warned_cap;

    int stack_size;         // bytes of locals in use
    int max_stack_size;     // high-water mark for the current function
    CType return_type;
    int return_label;
    int break_labels[MAX_LOOP_DEPTH];
    int continue_labels[MAX_LOOP_DEPTH];
    int loop_depth;
} HostState;

static CType gen_expr(CodeGenerator *cg, ASTNode *node);
static void gen_stmt(CodeGenerator *cg, ASTNode *node);

#define IS_ARM(cg) ((cg)->target.arch == KCC_ARCH_ARM64)
#define IS_MACOS(cg) ((cg)->target.platform == KCC_PLATFORM_MACOS)

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static void *grow(void *array, int count, int *cap, size_t size) {
    if (count < *cap) return array;
    *cap = *cap ? *cap * 2 : 16;
    array = realloc(array, (size_t)*cap * size);
    if (!array) error_fatal("Out of memory in code generator");
    return array;
}

static void fail(ASTNode *node, const char *format, ...) {
    char message[512];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    error_report(ERROR_SEMANTIC, node ? node->line : 0, node ? node->column : 0, "%s", message);
}

/** Emits one instruction line, picking the text for the current CPU. */
#define EMIT(cg, arm, x86) codegen_emit(cg, "%s", IS_ARM(cg) ? "    " arm : "    " x86)

static const char *sym_prefix(CodeGenerator *cg) { return IS_MACOS(cg) ? "_" : ""; }
static const char *label_prefix(CodeGenerator *cg) { return IS_MACOS(cg) ? "L" : ".L"; }

static int new_label(CodeGenerator *cg) { return cg->label_counter++; }

static void emit_label(CodeGenerator *cg, int label) {
    codegen_emit(cg, "%s%d:", label_prefix(cg), label);
}

static void emit_jump(CodeGenerator *cg, int label) {
    codegen_emit(cg, "    %s %s%d", IS_ARM(cg) ? "b" : "jmp", label_prefix(cg), label);
}

static void emit_jump_if_zero(CodeGenerator *cg, int label) {
    if (IS_ARM(cg)) {
        // cbz reaches 1 MB; branch over an unconditional jump to reach further.
        int over = new_label(cg);
        codegen_emit(cg, "    cbnz x0, %s%d", label_prefix(cg), over);
        emit_jump(cg, label);
        emit_label(cg, over);
    } else {
        codegen_emit(cg, "    testq %%rax, %%rax");
        codegen_emit(cg, "    je %s%d", label_prefix(cg), label);
    }
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

static CType make_type(DataType base, int ptr) {
    CType type = {base, ptr, 0};
    return type;
}

static bool is_pointer(CType type) { return type.ptr > 0 && !type.array; }
static bool is_void(CType type) { return type.base == TYPE_VOID && type.ptr == 0; }

static bool is_supported(CType type) {
    return type.base == TYPE_VOID || data_type_size(type.base) > 0;
}

static bool is_char(CType type) {
    return type.ptr == 0 && data_type_size(type.base) == 1;
}

/** Plain char is signed on every x86-64 system and on Apple's arm64, but not on other arm64 ones. */
bool codegen_char_is_unsigned(KccTarget target) {
    return target.arch == KCC_ARCH_ARM64 && target.platform != KCC_PLATFORM_MACOS;
}

static bool is_unsigned(CodeGenerator *cg, CType type) {
    if (type.ptr > 0 || type.array) return true;
    switch (type.base) {
        case TYPE_CHAR:
            return codegen_char_is_unsigned(cg->target);
        case TYPE_UNSIGNED_CHAR:
        case TYPE_UNSIGNED_SHORT:
        case TYPE_UNSIGNED_INT:
        case TYPE_UNSIGNED_LONG:
            return true;
        default:
            return false;
    }
}

/** Types smaller than int become int in expressions; int holds all their values. */
static DataType promote(DataType type) {
    return data_type_size(type) < 4 ? TYPE_INT : type;
}

/** The type C converts both operands of an arithmetic operator to. */
static DataType common_type(DataType a, DataType b) {
    a = promote(a);
    b = promote(b);
    if (a == TYPE_UNSIGNED_LONG || b == TYPE_UNSIGNED_LONG) return TYPE_UNSIGNED_LONG;
    if (a == TYPE_LONG || b == TYPE_LONG) return TYPE_LONG;
    if (a == TYPE_UNSIGNED_INT || b == TYPE_UNSIGNED_INT) return TYPE_UNSIGNED_INT;
    return TYPE_INT;
}

/** Size of one value (one element, for an array). */
static int scalar_size(CType type) {
    if (type.ptr > 0) return 8;
    if (type.base == TYPE_VOID) return 1;   // GNU-style void* arithmetic
    int size = data_type_size(type.base);
    return size ? size : 4;                 // an unsupported type, already reported
}

/** How far to shift to multiply by an element size (1, 2, 4 or 8). */
static int size_shift(int size) {
    return size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
}

/** Size of what a pointer points at. */
static int pointee_size(CType type) {
    type.ptr--;
    return scalar_size(type);
}

/** An array used as a value becomes a pointer to its first element. */
static CType decay(CType type) {
    if (type.array) {
        type.array = 0;
        type.ptr++;
    }
    return type;
}

// ---------------------------------------------------------------------------
// Symbols
// ---------------------------------------------------------------------------

static Variable *find_variable(Variable *vars, int count, const char *name) {
    for (int i = count - 1; i >= 0; i--) {
        if (strcmp(vars[i].name, name) == 0) return &vars[i];
    }
    return NULL;
}

/** Finds a function's definition, or a prototype when it has none in this file. */
static ASTNode *find_function(HostState *hs, const char *name) {
    ASTNode *found = NULL;
    for (int i = 0; i < hs->function_count; i++) {
        ASTNode *func = hs->functions[i];
        if (strcmp(func->data.function_decl.name, name) != 0) continue;
        if (func->data.function_decl.body) return func;
        if (!found) found = func;
    }
    return found;
}

static Variable *add_local(CodeGenerator *cg, const char *name, CType type) {
    HostState *hs = cg->host;
    long size = (long)scalar_size(type) * (type.array ? type.array : 1);
    int align = scalar_size(type);
    long offset = (hs->stack_size + size + align - 1) / align * align;
    if (offset > INT32_MAX / 2) {
        error_fatal("Local variable '%s' is too large", name);
    }
    hs->locals = grow(hs->locals, hs->local_count, &hs->local_cap, sizeof(Variable));
    Variable *var = &hs->locals[hs->local_count++];
    var->name = strdup(name);
    var->type = type;
    var->offset = (int)offset;
    hs->stack_size = (int)offset;
    if (hs->stack_size > hs->max_stack_size) hs->max_stack_size = hs->stack_size;
    return var;
}

static void leave_scope(HostState *hs, int local_count, int stack_size) {
    while (hs->local_count > local_count) {
        free(hs->locals[--hs->local_count].name);
    }
    hs->stack_size = stack_size;
}

// ---------------------------------------------------------------------------
// Instruction helpers
// ---------------------------------------------------------------------------

/** Loads a constant into arm64 register x<reg>. */
static void arm_load_const(CodeGenerator *cg, int reg, long value) {
    uint64_t bits = (uint64_t)value;
    codegen_emit(cg, "    movz x%d, #%u", reg, (unsigned)(bits & 0xffff));
    for (int shift = 16; shift < 64; shift += 16) {
        unsigned part = (unsigned)((bits >> shift) & 0xffff);
        if (part) codegen_emit(cg, "    movk x%d, #%u, lsl #%d", reg, part, shift);
    }
}

static void emit_const(CodeGenerator *cg, long value) {
    if (IS_ARM(cg)) arm_load_const(cg, 0, value);
    else codegen_emit(cg, "    movabsq $%ld, %%rax", value);
}

static void push(CodeGenerator *cg) {
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    str x0, [sp, #-16]!");
    } else {
        codegen_emit(cg, "    subq $16, %%rsp");
        codegen_emit(cg, "    movq %%rax, (%%rsp)");
    }
}

/** Pops into x1 / rcx. */
static void pop_second(CodeGenerator *cg) {
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    ldr x1, [sp], #16");
    } else {
        codegen_emit(cg, "    movq (%%rsp), %%rcx");
        codegen_emit(cg, "    addq $16, %%rsp");
    }
}

static void emit_local_address(CodeGenerator *cg, int offset) {
    if (!IS_ARM(cg)) {
        codegen_emit(cg, "    leaq -%d(%%rbp), %%rax", offset);
    } else if (offset <= 4095) {
        codegen_emit(cg, "    sub x0, x29, #%d", offset);
    } else {
        arm_load_const(cg, 0, offset);
        codegen_emit(cg, "    sub x0, x29, x0");
    }
}

/** Puts the address of a symbol defined in this file into x0 / rax. */
static void emit_symbol_address(CodeGenerator *cg, const char *prefix, const char *name) {
    if (!IS_ARM(cg)) {
        codegen_emit(cg, "    leaq %s%s(%%rip), %%rax", prefix, name);
    } else if (IS_MACOS(cg)) {
        codegen_emit(cg, "    adrp x0, %s%s@PAGE", prefix, name);
        codegen_emit(cg, "    add x0, x0, %s%s@PAGEOFF", prefix, name);
    } else {
        codegen_emit(cg, "    adrp x0, %s%s", prefix, name);
        codegen_emit(cg, "    add x0, x0, :lo12:%s%s", prefix, name);
    }
}

/** Replaces the address in x0 / rax with the value stored there. */
static void emit_load(CodeGenerator *cg, CType type) {
    bool zero = is_unsigned(cg, type);
    switch (scalar_size(type)) {
        case 1:
            if (zero) EMIT(cg, "ldrb w0, [x0]", "movzbl (%rax), %eax");
            else EMIT(cg, "ldrsb x0, [x0]", "movsbq (%rax), %rax");
            break;
        case 2:
            if (zero) EMIT(cg, "ldrh w0, [x0]", "movzwl (%rax), %eax");
            else EMIT(cg, "ldrsh x0, [x0]", "movswq (%rax), %rax");
            break;
        case 4:
            if (zero) EMIT(cg, "ldr w0, [x0]", "movl (%rax), %eax");
            else EMIT(cg, "ldrsw x0, [x0]", "movslq (%rax), %rax");
            break;
        default: EMIT(cg, "ldr x0, [x0]", "movq (%rax), %rax"); break;
    }
}

/** Stores x0 / rax at the address in x1 / rcx. */
static void emit_store(CodeGenerator *cg, CType type) {
    switch (scalar_size(type)) {
        case 1: EMIT(cg, "strb w0, [x1]", "movb %al, (%rcx)"); break;
        case 2: EMIT(cg, "strh w0, [x1]", "movw %ax, (%rcx)"); break;
        case 4: EMIT(cg, "str w0, [x1]", "movl %eax, (%rcx)"); break;
        default: EMIT(cg, "str x0, [x1]", "movq %rax, (%rcx)"); break;
    }
}

/** Truncates x0 / rax to the type and extends it back to 64 bits. */
static void emit_narrow(CodeGenerator *cg, CType type) {
    if (is_void(type)) return;
    bool zero = is_unsigned(cg, type);
    switch (scalar_size(type)) {
        case 1:
            if (zero) EMIT(cg, "uxtb w0, w0", "movzbl %al, %eax");
            else EMIT(cg, "sxtb x0, w0", "movsbq %al, %rax");
            break;
        case 2:
            if (zero) EMIT(cg, "uxth w0, w0", "movzwl %ax, %eax");
            else EMIT(cg, "sxth x0, w0", "movswq %ax, %rax");
            break;
        case 4:
            if (zero) EMIT(cg, "mov w0, w0", "movl %eax, %eax");
            else EMIT(cg, "sxtw x0, w0", "movslq %eax, %rax");
            break;
        default: break;
    }
}

/** Multiplies x0 / rax by an element size. */
static void emit_scale(CodeGenerator *cg, int size) {
    if (size == 1) return;
    int shift = size_shift(size);
    codegen_emit(cg, IS_ARM(cg) ? "    lsl x0, x0, #%d" : "    shlq $%d, %%rax", shift);
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

/** Evaluates an expression whose value is needed (so not void). */
static CType gen_value(CodeGenerator *cg, ASTNode *node) {
    CType type = gen_expr(cg, node);
    if (is_void(type)) {
        fail(node, "A void value is used in an expression");
        return make_type(TYPE_INT, 0);
    }
    return type;
}

/** Puts the address of an lvalue into x0 / rax and returns the lvalue's type. */
static CType gen_address(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const CType fallback = make_type(TYPE_INT, 0);
    if (!node) return fallback;

    switch (node->type) {
        case AST_IDENTIFIER: {
            const char *name = node->data.identifier.name;
            Variable *var = find_variable(hs->locals, hs->local_count, name);
            if (var) {
                emit_local_address(cg, var->offset);
                return var->type;
            }
            var = find_variable(hs->globals, hs->global_count, name);
            if (var) {
                emit_symbol_address(cg, sym_prefix(cg), name);
                return var->type;
            }
            if (find_function(hs, name)) {
                fail(node, "Using function '%s' as a value is not supported", name);
            } else {
                fail(node, "Undeclared identifier '%s'", name);
            }
            return fallback;
        }

        case AST_ARRAY_ACCESS: {
            CType base = gen_value(cg, node->data.array_access.array_expr);
            if (!is_pointer(base)) {
                fail(node, "Only arrays and pointers can be indexed");
                return fallback;
            }
            push(cg);
            CType index = gen_value(cg, node->data.array_access.index_expr);
            if (is_pointer(index)) fail(node, "An array index must be an integer");
            emit_scale(cg, pointee_size(base));
            pop_second(cg);
            EMIT(cg, "add x0, x1, x0", "addq %rcx, %rax");
            base.ptr--;
            if (is_void(base)) fail(node, "Cannot index a void pointer");
            return base;
        }

        case AST_POINTER_DEREFERENCE: {
            CType type = gen_value(cg, node->data.pointer_deref.operand);
            if (!is_pointer(type)) {
                fail(node, "Only pointers can be dereferenced");
                return fallback;
            }
            type.ptr--;
            if (is_void(type)) fail(node, "Cannot dereference a void pointer");
            return type;
        }

        default:
            fail(node, "Expression is not assignable");
            return fallback;
    }
}

/**
 * Applies an operator to left (x1 / rcx) and right (x0 / rax).
 * The result is in x0 / rax.
 */
static CType gen_operator(CodeGenerator *cg, ASTNode *node, TokenType op, CType left, CType right) {
    const CType int_type = make_type(TYPE_INT, 0);
    bool left_ptr = is_pointer(left), right_ptr = is_pointer(right);
    CType result = int_type;
    bool is_shift = op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT;
    if (!left_ptr && !right_ptr) {
        // The result of a shift has the type of its left operand.
        result.base = is_shift ? promote(left.base) : common_type(left.base, right.base);
        if (result.base == TYPE_UNSIGNED_INT && !is_shift) {
            // A negative int becomes a large unsigned one.
            if (!is_unsigned(cg, left)) EMIT(cg, "mov w1, w1", "movl %ecx, %ecx");
            if (!is_unsigned(cg, right)) emit_narrow(cg, result);
        }
    }
    bool compare_unsigned = left_ptr || right_ptr || is_unsigned(cg, result);

    const char *arm_cond = NULL, *x86_cond = NULL;
    switch (op) {
        // Pointers are addresses, so they compare unsigned.
        case TOKEN_EQUAL:         arm_cond = "eq"; x86_cond = "e"; break;
        case TOKEN_NOT_EQUAL:     arm_cond = "ne"; x86_cond = "ne"; break;
        case TOKEN_LESS:          arm_cond = compare_unsigned ? "lo" : "lt"; x86_cond = compare_unsigned ? "b" : "l"; break;
        case TOKEN_LESS_EQUAL:    arm_cond = compare_unsigned ? "ls" : "le"; x86_cond = compare_unsigned ? "be" : "le"; break;
        case TOKEN_GREATER:       arm_cond = compare_unsigned ? "hi" : "gt"; x86_cond = compare_unsigned ? "a" : "g"; break;
        case TOKEN_GREATER_EQUAL: arm_cond = compare_unsigned ? "hs" : "ge"; x86_cond = compare_unsigned ? "ae" : "ge"; break;
        default: break;
    }
    if (arm_cond) {
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    cmp x1, x0");
            codegen_emit(cg, "    cset x0, %s", arm_cond);
        } else {
            codegen_emit(cg, "    cmpq %%rax, %%rcx");
            codegen_emit(cg, "    set%s %%al", x86_cond);
            codegen_emit(cg, "    movzbl %%al, %%eax");
        }
        return int_type;
    }

    if (left_ptr || right_ptr) {
        if (op == TOKEN_MINUS && left_ptr && right_ptr) {
            int size = pointee_size(left);
            if (size != pointee_size(right)) fail(node, "Subtracting pointers to different types");
            EMIT(cg, "sub x0, x1, x0", "subq %rax, %rcx");
            if (!IS_ARM(cg)) codegen_emit(cg, "    movq %%rcx, %%rax");
            if (size > 1) {
                codegen_emit(cg, IS_ARM(cg) ? "    asr x0, x0, #%d" : "    sarq $%d, %%rax",
                             size_shift(size));
            }
            return make_type(TYPE_LONG, 0);
        }
        if ((op == TOKEN_PLUS || op == TOKEN_MINUS) && left_ptr && !right_ptr) {
            emit_scale(cg, pointee_size(left));
            if (op == TOKEN_PLUS) {
                EMIT(cg, "add x0, x1, x0", "addq %rcx, %rax");
            } else {
                EMIT(cg, "sub x0, x1, x0", "subq %rax, %rcx");
                if (!IS_ARM(cg)) codegen_emit(cg, "    movq %%rcx, %%rax");
            }
            return left;
        }
        if (op == TOKEN_PLUS && right_ptr && !left_ptr) {
            int size = pointee_size(right);
            int shift = size_shift(size);
            if (IS_ARM(cg)) {
                codegen_emit(cg, "    add x0, x0, x1, lsl #%d", shift);
            } else {
                codegen_emit(cg, "    leaq (%%rax,%%rcx,%d), %%rax", size);
            }
            return right;
        }
        fail(node, "Operator %s cannot be used with a pointer", token_type_to_string(op));
        return int_type;
    }

    // Both operands are extended to 64 bits, so 64-bit arithmetic followed by
    // a truncation gives the correct result for the 32-bit types as well. Only
    // unsigned long needs its own division and right shift.
    bool is_ulong = result.base == TYPE_UNSIGNED_LONG;
    switch (op) {
        case TOKEN_PLUS:
            EMIT(cg, "add x0, x1, x0", "addq %rcx, %rax");
            break;
        case TOKEN_MINUS:
            EMIT(cg, "sub x0, x1, x0", "subq %rax, %rcx");
            if (!IS_ARM(cg)) codegen_emit(cg, "    movq %%rcx, %%rax");
            break;
        case TOKEN_MULTIPLY:
            EMIT(cg, "mul x0, x1, x0", "imulq %rcx, %rax");
            break;
        case TOKEN_DIVIDE:
        case TOKEN_MODULO:
            if (IS_ARM(cg)) {
                codegen_emit(cg, is_ulong ? "    udiv x2, x1, x0" : "    sdiv x2, x1, x0");
                codegen_emit(cg, op == TOKEN_DIVIDE ? "    mov x0, x2" : "    msub x0, x2, x0, x1");
            } else {
                codegen_emit(cg, "    xchgq %%rax, %%rcx");
                codegen_emit(cg, is_ulong ? "    xorl %%edx, %%edx" : "    cqto");
                codegen_emit(cg, is_ulong ? "    divq %%rcx" : "    idivq %%rcx");
                if (op == TOKEN_MODULO) codegen_emit(cg, "    movq %%rdx, %%rax");
            }
            break;
        case TOKEN_AMPERSAND:
            EMIT(cg, "and x0, x1, x0", "andq %rcx, %rax");
            break;
        case TOKEN_PIPE:
            EMIT(cg, "orr x0, x1, x0", "orq %rcx, %rax");
            break;
        case TOKEN_BITWISE_XOR:
            EMIT(cg, "eor x0, x1, x0", "xorq %rcx, %rax");
            break;
        case TOKEN_LEFT_SHIFT:
        case TOKEN_RIGHT_SHIFT:
            if (IS_ARM(cg)) {
                codegen_emit(cg, op == TOKEN_LEFT_SHIFT ? "    lsl x0, x1, x0" :
                             is_ulong ? "    lsr x0, x1, x0" : "    asr x0, x1, x0");
            } else {
                codegen_emit(cg, "    xchgq %%rax, %%rcx");
                codegen_emit(cg, op == TOKEN_LEFT_SHIFT ? "    shlq %%cl, %%rax" :
                             is_ulong ? "    shrq %%cl, %%rax" : "    sarq %%cl, %%rax");
            }
            break;
        default:
            fail(node, "Unsupported operator %s", token_type_to_string(op));
            break;
    }
    emit_narrow(cg, result);
    return result;
}

static CType gen_logical(CodeGenerator *cg, ASTNode *node) {
    bool is_and = node->data.binary_expr.operator == TOKEN_AND;
    int short_circuit = new_label(cg), end = new_label(cg);

    for (int i = 0; i < 2; i++) {
        gen_value(cg, i == 0 ? node->data.binary_expr.left : node->data.binary_expr.right);
        if (!is_and) {
            // For ||, stop on a non-zero operand: invert, then test for zero.
            if (IS_ARM(cg)) {
                codegen_emit(cg, "    cmp x0, #0");
                codegen_emit(cg, "    cset x0, eq");
            } else {
                codegen_emit(cg, "    testq %%rax, %%rax");
                codegen_emit(cg, "    sete %%al");
                codegen_emit(cg, "    movzbl %%al, %%eax");
            }
        }
        emit_jump_if_zero(cg, short_circuit);
    }
    emit_const(cg, is_and ? 1 : 0);
    emit_jump(cg, end);
    emit_label(cg, short_circuit);
    emit_const(cg, is_and ? 0 : 1);
    emit_label(cg, end);
    return make_type(TYPE_INT, 0);
}

/** Checks an implicit conversion; pointers and integers don't mix, except for 0. */
static void check_assignable(ASTNode *node, CType to, CType from, ASTNode *value) {
    bool zero = value && value->type == AST_NUMBER_LITERAL && value->data.number.value == 0;
    if (is_pointer(to) && !is_pointer(from) && !zero) {
        fail(node, "Cannot convert an integer to a pointer");
    } else if (!is_pointer(to) && is_pointer(from)) {
        fail(node, "Cannot convert a pointer to an integer");
    }
}

static CType gen_assignment(CodeGenerator *cg, ASTNode *node) {
    ASTNode *target = node->data.assignment.target;
    ASTNode *value = node->data.assignment.value;
    TokenType op = node->data.assignment.op;

    CType type = gen_address(cg, target);
    if (type.array) {
        fail(node, "Cannot assign to an array");
        return decay(type);
    }
    push(cg);

    if (op == TOKEN_UNKNOWN) {
        CType from = gen_value(cg, value);
        check_assignable(node, type, from, value);
        emit_narrow(cg, type);
        pop_second(cg);
        emit_store(cg, type);
        return type;
    }

    // Compound assignment, ++ and --: the address is evaluated only once.
    emit_load(cg, type);
    push(cg);
    CType right = gen_value(cg, value);
    pop_second(cg);
    if (node->data.assignment.is_postfix) {
        // Keep the old value in the slot above the address.
        if (IS_ARM(cg)) codegen_emit(cg, "    str x1, [sp, #8]");
        else codegen_emit(cg, "    movq %%rcx, 8(%%rsp)");
    }
    CType result = gen_operator(cg, node, op, type, right);
    if (is_pointer(type) != is_pointer(result)) fail(node, "Invalid compound assignment");
    emit_narrow(cg, type);
    if (node->data.assignment.is_postfix) {
        EMIT(cg, "ldr x2, [sp, #8]", "movq 8(%rsp), %rdx");
    }
    pop_second(cg);
    emit_store(cg, type);
    if (node->data.assignment.is_postfix) {
        EMIT(cg, "mov x0, x2", "movq %rdx, %rax");
    }
    return type;
}

static bool warn_once(HostState *hs, const char *name) {
    for (int i = 0; i < hs->warned_count; i++) {
        if (strcmp(hs->warned[i], name) == 0) return false;
    }
    hs->warned = grow(hs->warned, hs->warned_count, &hs->warned_cap, sizeof(char *));
    hs->warned[hs->warned_count++] = strdup(name);
    return true;
}

/**
 * Works out where argument `index` lives when it is passed on the stack.
 * Apple's arm64 ABI packs named stack arguments at their natural size; every
 * other case uses 8-byte slots. Returns the offset and advances *cursor.
 */
static int stack_arg_offset(CodeGenerator *cg, CType type, bool is_vararg, int *cursor) {
    int size = 8;
    if (IS_ARM(cg) && IS_MACOS(cg) && !is_vararg) size = scalar_size(type);
    int offset = (*cursor + size - 1) / size * size;
    *cursor = offset + size;
    return offset;
}

static CType param_type(ASTNode *param) {
    return make_type(param->data.parameter.param_type, param->pointer_depth);
}

static CType gen_call(CodeGenerator *cg, ASTNode *node) {
    static const char *x86_regs[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
    HostState *hs = cg->host;
    const char *name = node->data.call_expr.function_name;
    int count = node->data.call_expr.argument_count;
    ASTNode **args = node->data.call_expr.arguments;
    CType result = make_type(TYPE_INT, 0);

    if (count > MAX_CALL_ARGS) {
        fail(node, "Too many arguments in call to '%s'", name);
        return result;
    }
    if (find_variable(hs->locals, hs->local_count, name) ||
        find_variable(hs->globals, hs->global_count, name)) {
        fail(node, "'%s' is a variable; calls through pointers are not supported", name);
        return result;
    }

    ASTNode *func = find_function(hs, name);
    int named = count;          // arguments that are not part of "..."
    bool variadic = false;
    if (func) {
        int params = func->data.function_decl.parameter_count;
        variadic = func->is_variadic;
        result = make_type(func->data.function_decl.return_type, func->pointer_depth);
        if (!is_supported(result)) {
            fail(node, "The return type of '%s' is not supported", name);
            return make_type(TYPE_INT, 0);
        }
        // f() declares no parameter information in C, so only check when there is some.
        if (count < params || (count > params && params > 0 && !variadic)) {
            fail(node, "'%s' takes %d argument%s, not %d", name, params, params == 1 ? "" : "s", count);
            return result;
        }
        if (variadic) named = params;
    } else if (is_builtin_function(name)) {
        DataType type = get_builtin_return_type(name);
        variadic = is_builtin_variadic(name);
        if (variadic) {
            named = get_builtin_param_count(name);
            if (count < named) {
                fail(node, "Too few arguments in call to '%s'", name);
                return result;
            }
        }
        if (type == TYPE_POINTER) result = make_type(TYPE_VOID, 1);
        else if (type == TYPE_LONG_LONG) result = make_type(TYPE_LONG, 0);
        else result = make_type(type, 0);
        if (!is_supported(result)) {
            fail(node, "'%s' returns a floating-point value, which is not supported", name);
            return make_type(TYPE_INT, 0);
        }
    } else if (warn_once(hs, name)) {
        fprintf(stderr, "Warning: '%s' is not declared; assuming it returns int\n", name);
    }

    // Evaluate left to right into 16-byte temporaries.
    CType types[MAX_CALL_ARGS];
    for (int i = 0; i < count; i++) {
        types[i] = gen_value(cg, args[i]);
        if (func && i < func->data.function_decl.parameter_count) {
            CType want = param_type(func->data.function_decl.parameters[i]);
            if (!is_supported(want)) {
                fail(node, "The type of parameter %d of '%s' is not supported", i + 1, name);
            }
            check_assignable(args[i], want, types[i], args[i]);
            emit_narrow(cg, want);
            types[i] = want;
        }
        push(cg);
    }

    int max_regs = IS_ARM(cg) ? 8 : 6;
    int reg_args = count < max_regs ? count : max_regs;
    // Apple's arm64 ABI passes every variadic argument on the stack.
    if (IS_ARM(cg) && IS_MACOS(cg) && variadic && named < reg_args) reg_args = named;

    int offsets[MAX_CALL_ARGS], area = 0;
    for (int i = reg_args; i < count; i++) {
        offsets[i] = stack_arg_offset(cg, types[i], i >= named, &area);
    }
    area = (area + 15) & ~15;

#define TEMP_OFFSET(i) (area + 16 * (count - 1 - (i)))
    if (area) codegen_emit(cg, IS_ARM(cg) ? "    sub sp, sp, #%d" : "    subq $%d, %%rsp", area);
    for (int i = reg_args; i < count; i++) {
        int size = 8;
        if (IS_ARM(cg) && IS_MACOS(cg) && i < named) size = scalar_size(types[i]);
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    ldr x9, [sp, #%d]", TEMP_OFFSET(i));
            codegen_emit(cg, "    %s %s9, [sp, #%d]", size == 1 ? "strb" : size == 2 ? "strh" : "str",
                         size == 8 ? "x" : "w", offsets[i]);
        } else {
            codegen_emit(cg, "    movq %d(%%rsp), %%rax", TEMP_OFFSET(i));
            codegen_emit(cg, "    movq %%rax, %d(%%rsp)", offsets[i]);
        }
    }
    for (int i = 0; i < reg_args; i++) {
        if (IS_ARM(cg)) codegen_emit(cg, "    ldr x%d, [sp, #%d]", i, TEMP_OFFSET(i));
        else codegen_emit(cg, "    movq %d(%%rsp), %s", TEMP_OFFSET(i), x86_regs[i]);
    }
#undef TEMP_OFFSET

    if (IS_ARM(cg)) {
        codegen_emit(cg, "    bl %s%s", sym_prefix(cg), name);
    } else {
        codegen_emit(cg, "    xorl %%eax, %%eax");  // no vector registers used, for variadics
        codegen_emit(cg, "    callq %s%s%s", sym_prefix(cg), name, IS_MACOS(cg) ? "" : "@PLT");
    }
    int cleanup = area + 16 * count;
    if (cleanup) codegen_emit(cg, IS_ARM(cg) ? "    add sp, sp, #%d" : "    addq $%d, %%rsp", cleanup);

    emit_narrow(cg, result);
    return result;
}

static CType gen_expr(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const CType int_type = make_type(TYPE_INT, 0);
    if (!node) return int_type;     // the parser has already reported an error

    switch (node->type) {
        case AST_NUMBER_LITERAL:
            emit_const(cg, node->data.number.value);
            return make_type(node->data.number.type, 0);

        case AST_STRING_LITERAL: {
            char name[32];
            snprintf(name, sizeof(name), "str%d", hs->string_count);
            hs->strings = grow(hs->strings, hs->string_count, &hs->string_cap, sizeof(char *));
            hs->strings[hs->string_count++] = strdup(node->data.string.value);
            emit_symbol_address(cg, label_prefix(cg), name);
            return make_type(TYPE_CHAR, 1);
        }

        case AST_IDENTIFIER:
        case AST_ARRAY_ACCESS:
        case AST_POINTER_DEREFERENCE: {
            CType type = gen_address(cg, node);
            if (type.array) return decay(type);
            emit_load(cg, type);
            return type;
        }

        case AST_ADDRESS_OF: {
            CType type = gen_address(cg, node->data.address_of.operand);
            if (type.array) {
                fail(node, "Taking the address of a whole array is not supported; use &array[0]");
                return decay(type);
            }
            type.ptr++;
            return type;
        }

        case AST_CAST_EXPR: {
            CType type = make_type(node->data.cast_expr.target_type, node->pointer_depth);
            if (!is_supported(type)) fail(node, "Casting to this type is not supported");
            if (is_void(type)) gen_expr(cg, node->data.cast_expr.operand);
            else gen_value(cg, node->data.cast_expr.operand);
            emit_narrow(cg, type);
            return type;
        }

        case AST_ASSIGNMENT:
            return gen_assignment(cg, node);

        case AST_FUNCTION_CALL:
            return gen_call(cg, node);

        case AST_UNARY_OP: {
            CType type = gen_value(cg, node->data.unary_expr.operand);
            TokenType op = node->data.unary_expr.operator;
            if (op == TOKEN_NOT) {
                if (IS_ARM(cg)) {
                    codegen_emit(cg, "    cmp x0, #0");
                    codegen_emit(cg, "    cset x0, eq");
                } else {
                    codegen_emit(cg, "    testq %%rax, %%rax");
                    codegen_emit(cg, "    sete %%al");
                    codegen_emit(cg, "    movzbl %%al, %%eax");
                }
                return int_type;
            }
            if (is_pointer(type)) {
                fail(node, "Operator %s cannot be used with a pointer", token_type_to_string(op));
                return int_type;
            }
            if (op == TOKEN_MINUS) EMIT(cg, "neg x0, x0", "negq %rax");
            else if (op == TOKEN_BITWISE_NOT) EMIT(cg, "mvn x0, x0", "notq %rax");
            else fail(node, "Unsupported operator %s", token_type_to_string(op));
            type = make_type(promote(type.base), 0);
            emit_narrow(cg, type);
            return type;
        }

        case AST_BINARY_OP: {
            TokenType op = node->data.binary_expr.operator;
            if (op == TOKEN_AND || op == TOKEN_OR) return gen_logical(cg, node);
            CType left = gen_value(cg, node->data.binary_expr.left);
            push(cg);
            CType right = gen_value(cg, node->data.binary_expr.right);
            pop_second(cg);
            return gen_operator(cg, node, op, left, right);
        }

        case AST_TERNARY_OP: {
            int other = new_label(cg), end = new_label(cg);
            gen_value(cg, node->data.if_stmt.condition);
            emit_jump_if_zero(cg, other);
            CType a = gen_expr(cg, node->data.if_stmt.then_stmt);
            emit_jump(cg, end);
            emit_label(cg, other);
            CType b = gen_expr(cg, node->data.if_stmt.else_stmt);
            emit_label(cg, end);
            if (is_pointer(a)) return a;
            if (is_pointer(b)) return b;
            if (is_void(a) || is_void(b)) return make_type(TYPE_VOID, 0);
            // Neither branch knew the other's type, so convert the result here.
            a = make_type(common_type(a.base, b.base), 0);
            emit_narrow(cg, a);
            return a;
        }

        default:
            fail(node, "%s is not supported when generating %s code",
                 ast_node_type_to_string(node->type), IS_ARM(cg) ? "arm64" : "x86-64");
            return int_type;
    }
}

// ---------------------------------------------------------------------------
// Declarations and statements
// ---------------------------------------------------------------------------

/** Works out a variable's type, sizing `int a[] = {...}` from its initializer. */
static bool declared_type(ASTNode *node, CType *type) {
    const char *name = node->data.var_decl.name;
    ASTNode *init = node->data.var_decl.initializer;
    *type = make_type(node->data.var_decl.var_type, node->pointer_depth);

    if (node->data.var_decl.type_node || !is_supported(*type)) {
        fail(node, "The type of '%s' is not supported (use integers, or pointers to them)", name);
        return false;
    }
    if (is_void(*type)) {
        fail(node, "Variable '%s' cannot be void", name);
        return false;
    }
    if (!node->is_array) {
        if (init && init->type == AST_ARRAY_LITERAL) {
            fail(node, "'%s' is not an array", name);
            return false;
        }
        return true;
    }

    int length = 0;
    if (init && init->type == AST_ARRAY_LITERAL) {
        length = init->data.array_literal.element_count;
    } else if (init && init->type == AST_STRING_LITERAL && is_char(*type)) {
        char *bytes = strdup(init->data.string.value);
        length = codegen_decode_string(init->data.string.value, bytes) + 1;
        free(bytes);
    } else if (init) {
        fail(node, "Array '%s' needs a list or string initializer", name);
        return false;
    }
    type->array = node->array_size ? node->array_size : length;
    if (type->array <= 0) {
        fail(node, "Array '%s' has no size", name);
        return false;
    }
    // A string may drop its terminator to fit, as in char s[3] = "abc".
    int needed = init && init->type == AST_STRING_LITERAL ? length - 1 : length;
    if (needed > type->array) {
        fail(node, "Too many initializers for '%s'", name);
        return false;
    }
    return true;
}

static void gen_local(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    ASTNode *init = node->data.var_decl.initializer;
    CType type;
    if (node->is_static) {
        fail(node, "Static local variable '%s' is not supported", node->data.var_decl.name);
        return;
    }
    if (!declared_type(node, &type)) return;

    int offset = add_local(cg, node->data.var_decl.name, type)->offset;
    if (hs->local_count > 1) {
        // Reject a second declaration in the same scope.
        for (int i = hs->local_count - 2; i >= cg->scope_start; i--) {
            if (strcmp(hs->locals[i].name, node->data.var_decl.name) == 0) {
                fail(node, "'%s' is already declared in this scope", node->data.var_decl.name);
                return;
            }
        }
    }
    if (!init) return;

    if (!type.array) {
        CType from = gen_value(cg, init);
        check_assignable(node, type, from, init);
        push(cg);
        emit_local_address(cg, offset);
        // Swap so the address is in x1 / rcx and the value in x0 / rax.
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    mov x1, x0");
            codegen_emit(cg, "    ldr x0, [sp], #16");
        } else {
            codegen_emit(cg, "    movq %%rax, %%rcx");
            codegen_emit(cg, "    movq (%%rsp), %%rax");
            codegen_emit(cg, "    addq $16, %%rsp");
        }
        emit_store(cg, type);
        return;
    }

    // Arrays: store each element; the ones without an initializer are zero.
    CType element = type;
    element.array = 0;
    int size = scalar_size(element);
    char *bytes = NULL;
    int given;
    if (init->type == AST_STRING_LITERAL) {
        bytes = strdup(init->data.string.value);
        given = codegen_decode_string(init->data.string.value, bytes);
    } else {
        given = init->data.array_literal.element_count;
    }
    for (int i = 0; i < given; i++) {
        if (bytes) {
            emit_const(cg, bytes[i]);
        } else {
            CType from = gen_value(cg, init->data.array_literal.elements[i]);
            check_assignable(node, element, from, init->data.array_literal.elements[i]);
        }
        push(cg);
        emit_local_address(cg, offset - i * size);
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    mov x1, x0");
            codegen_emit(cg, "    ldr x0, [sp], #16");
        } else {
            codegen_emit(cg, "    movq %%rax, %%rcx");
            codegen_emit(cg, "    movq (%%rsp), %%rax");
            codegen_emit(cg, "    addq $16, %%rsp");
        }
        emit_store(cg, element);
    }
    free(bytes);

    if (given < type.array) {
        // Clear the rest with a byte loop: x0 / rax = start, x1 / rcx = count.
        int loop = new_label(cg);
        emit_local_address(cg, offset - given * size);
        long remaining = (long)(type.array - given) * size;
        if (IS_ARM(cg)) arm_load_const(cg, 1, remaining);
        else codegen_emit(cg, "    movq $%ld, %%rcx", remaining);
        emit_label(cg, loop);
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    strb wzr, [x0], #1");
            codegen_emit(cg, "    subs x1, x1, #1");
            codegen_emit(cg, "    b.ne %s%d", label_prefix(cg), loop);
        } else {
            codegen_emit(cg, "    movb $0, (%%rax)");
            codegen_emit(cg, "    incq %%rax");
            codegen_emit(cg, "    decq %%rcx");
            codegen_emit(cg, "    jne %s%d", label_prefix(cg), loop);
        }
    }
}

static bool enter_loop(CodeGenerator *cg, ASTNode *node, int break_label, int continue_label) {
    HostState *hs = cg->host;
    if (hs->loop_depth >= MAX_LOOP_DEPTH) {
        fail(node, "Loops are nested too deeply");
        return false;
    }
    hs->break_labels[hs->loop_depth] = break_label;
    hs->continue_labels[hs->loop_depth] = continue_label;
    hs->loop_depth++;
    return true;
}

static void gen_stmt(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    if (!node) return;

    switch (node->type) {
        case AST_COMPOUND_STATEMENT: {
            int locals = hs->local_count, stack = hs->stack_size, scope = cg->scope_start;
            cg->scope_start = locals;
            for (int i = 0; i < node->data.compound_stmt.statement_count; i++) {
                gen_stmt(cg, node->data.compound_stmt.statements[i]);
            }
            cg->scope_start = scope;
            leave_scope(hs, locals, stack);
            break;
        }

        case AST_VARIABLE_DECLARATION:
        case AST_VAR_DECL:
            gen_local(cg, node);
            break;

        case AST_EXPRESSION_STATEMENT:
            if (node->data.expression_stmt.expression) {
                gen_expr(cg, node->data.expression_stmt.expression);
            }
            break;

        case AST_RETURN_STATEMENT: {
            ASTNode *value = node->data.return_stmt.expression;
            if (value) {
                if (is_void(hs->return_type)) fail(node, "A void function cannot return a value");
                CType from = gen_value(cg, value);
                check_assignable(node, hs->return_type, from, value);
                emit_narrow(cg, hs->return_type);
            } else if (!is_void(hs->return_type)) {
                fail(node, "This function must return a value");
            }
            emit_jump(cg, hs->return_label);
            break;
        }

        case AST_IF_STATEMENT: {
            int other = new_label(cg), end = new_label(cg);
            gen_value(cg, node->data.if_stmt.condition);
            emit_jump_if_zero(cg, other);
            gen_stmt(cg, node->data.if_stmt.then_stmt);
            emit_jump(cg, end);
            emit_label(cg, other);
            gen_stmt(cg, node->data.if_stmt.else_stmt);
            emit_label(cg, end);
            break;
        }

        case AST_WHILE_STATEMENT: {
            int start = new_label(cg), end = new_label(cg);
            emit_label(cg, start);
            gen_value(cg, node->data.while_stmt.condition);
            emit_jump_if_zero(cg, end);
            if (enter_loop(cg, node, end, start)) {
                gen_stmt(cg, node->data.while_stmt.body);
                hs->loop_depth--;
            }
            emit_jump(cg, start);
            emit_label(cg, end);
            break;
        }

        case AST_FOR_STATEMENT: {
            int start = new_label(cg), next = new_label(cg), end = new_label(cg);
            int locals = hs->local_count, stack = hs->stack_size, scope = cg->scope_start;
            ASTNode *init = node->data.for_stmt.init;
            cg->scope_start = locals;
            if (init && init->type == AST_VAR_DECL) gen_local(cg, init);
            else if (init) gen_expr(cg, init);
            emit_label(cg, start);
            if (node->data.for_stmt.condition) {
                gen_value(cg, node->data.for_stmt.condition);
                emit_jump_if_zero(cg, end);
            }
            if (enter_loop(cg, node, end, next)) {
                gen_stmt(cg, node->data.for_stmt.body);
                hs->loop_depth--;
            }
            emit_label(cg, next);
            if (node->data.for_stmt.update) gen_expr(cg, node->data.for_stmt.update);
            emit_jump(cg, start);
            emit_label(cg, end);
            cg->scope_start = scope;
            leave_scope(hs, locals, stack);
            break;
        }

        case AST_BREAK_STATEMENT:
        case AST_CONTINUE_STATEMENT: {
            bool is_break = node->type == AST_BREAK_STATEMENT;
            if (hs->loop_depth == 0) {
                fail(node, "%s used outside a loop", is_break ? "break" : "continue");
                break;
            }
            emit_jump(cg, (is_break ? hs->break_labels : hs->continue_labels)[hs->loop_depth - 1]);
            break;
        }

        case AST_ASM_STATEMENT: {
            char *code = strdup(node->data.asm_stmt.code);
            if (!code) error_fatal("Out of memory in code generator");
            codegen_decode_string(node->data.asm_stmt.code, code);
            codegen_emit(cg, "    %s", code);
            free(code);
            break;
        }

        default:
            fail(node, "%s is not supported when generating %s code",
                 ast_node_type_to_string(node->type), IS_ARM(cg) ? "arm64" : "x86-64");
            break;
    }
}

static void gen_function(CodeGenerator *cg, ASTNode *node) {
    static const char *x86_regs[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
    HostState *hs = cg->host;
    const char *name = node->data.function_decl.name;
    int params = node->data.function_decl.parameter_count;

    hs->return_type = make_type(node->data.function_decl.return_type, node->pointer_depth);
    if (!is_supported(hs->return_type)) {
        fail(node, "The return type of '%s' is not supported", name);
        return;
    }
    if (node->is_variadic) {
        fail(node, "Defining a variadic function ('%s') is not supported", name);
        return;
    }
    hs->stack_size = hs->max_stack_size = 0;
    hs->loop_depth = 0;
    hs->return_label = new_label(cg);
    cg->scope_start = 0;

    // Generate the body first: the frame size is only known afterwards.
    char *body = NULL;
    size_t body_size = 0;
    FILE *output = cg->output_file;
    cg->output_file = open_memstream(&body, &body_size);
    if (!cg->output_file) error_fatal("Out of memory in code generator");

    int max_regs = IS_ARM(cg) ? 8 : 6, cursor = 0;
    for (int i = 0; i < params; i++) {
        ASTNode *param = node->data.function_decl.parameters[i];
        CType type = param_type(param);
        if (!param->data.parameter.name) {
            fail(node, "Parameter %d of '%s' has no name", i + 1, name);
            continue;
        }
        if (!is_supported(type) || is_void(type)) {
            fail(node, "The type of parameter '%s' is not supported", param->data.parameter.name);
            continue;
        }
        if (find_variable(hs->locals, hs->local_count, param->data.parameter.name)) {
            fail(node, "Parameter '%s' is declared twice", param->data.parameter.name);
            continue;
        }
        int offset = add_local(cg, param->data.parameter.name, type)->offset;
        if (i < max_regs) {
            // A parameter's slot is always within reach of an immediate offset.
            int size = scalar_size(type);
            if (IS_ARM(cg)) {
                codegen_emit(cg, "    sub x9, x29, #%d", offset);
                codegen_emit(cg, "    %s %s%d, [x9]", size == 1 ? "strb" : size == 2 ? "strh" : "str", size == 8 ? "x" : "w", i);
            } else {
                static const char *regs32[] = {"%edi", "%esi", "%edx", "%ecx", "%r8d", "%r9d"};
                static const char *regs16[] = {"%di", "%si", "%dx", "%cx", "%r8w", "%r9w"};
                static const char *regs8[] = {"%dil", "%sil", "%dl", "%cl", "%r8b", "%r9b"};
                codegen_emit(cg, "    %s %s, -%d(%%rbp)", size == 1 ? "movb" : size == 2 ? "movw" : size == 4 ? "movl" : "movq",
                             size == 1 ? regs8[i] : size == 2 ? regs16[i] : size == 4 ? regs32[i] : x86_regs[i], offset);
            }
        } else {
            // The caller's stack arguments start above the saved fp and return address.
            int from = 16 + stack_arg_offset(cg, type, false, &cursor);
            if (IS_ARM(cg)) codegen_emit(cg, "    add x0, x29, #%d", from);
            else codegen_emit(cg, "    leaq %d(%%rbp), %%rax", from);
            emit_load(cg, type);
            if (IS_ARM(cg)) codegen_emit(cg, "    sub x1, x29, #%d", offset);
            else codegen_emit(cg, "    leaq -%d(%%rbp), %%rcx", offset);
            emit_store(cg, type);
        }
    }

    ASTNode *block = node->data.function_decl.body;
    for (int i = 0; i < block->data.compound_stmt.statement_count; i++) {
        gen_stmt(cg, block->data.compound_stmt.statements[i]);
    }
    leave_scope(hs, 0, 0);
    fclose(cg->output_file);
    cg->output_file = output;

    int frame = (hs->max_stack_size + 15) & ~15;
    codegen_emit(cg, "");
    if (!node->is_static) codegen_emit(cg, ".globl %s%s", sym_prefix(cg), name);
    codegen_emit(cg, ".p2align %d", IS_ARM(cg) ? 2 : 4);
    if (!IS_MACOS(cg)) codegen_emit(cg, ".type %s, %%function", name);
    codegen_emit(cg, "%s%s:", sym_prefix(cg), name);
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    stp x29, x30, [sp, #-16]!");
        codegen_emit(cg, "    mov x29, sp");
        if (frame > 4095) {
            arm_load_const(cg, 9, frame);
            codegen_emit(cg, "    sub sp, sp, x9");
        } else if (frame) {
            codegen_emit(cg, "    sub sp, sp, #%d", frame);
        }
    } else {
        codegen_emit(cg, "    pushq %%rbp");
        codegen_emit(cg, "    movq %%rsp, %%rbp");
        if (frame) codegen_emit(cg, "    subq $%d, %%rsp", frame);
    }
    fwrite(body, 1, body_size, cg->output_file);
    free(body);

    emit_const(cg, 0);      // falling off the end of main returns 0
    emit_label(cg, hs->return_label);
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    mov sp, x29");
        codegen_emit(cg, "    ldp x29, x30, [sp], #16");
        codegen_emit(cg, "    ret");
    } else {
        codegen_emit(cg, "    movq %%rbp, %%rsp");
        codegen_emit(cg, "    popq %%rbp");
        codegen_emit(cg, "    retq");
    }
}

// ---------------------------------------------------------------------------
// Data
// ---------------------------------------------------------------------------

/** Converts a constant to an integer type. */
static long convert_const(CodeGenerator *cg, long value, DataType type) {
    int shift = 64 - 8 * data_type_size(type);
    uint64_t bits = (uint64_t)value << shift;
    return is_unsigned(cg, make_type(type, 0)) ? (long)(bits >> shift) : (long)((int64_t)bits >> shift);
}

/** Evaluates an integer constant expression for a global's initializer. */
static bool const_value(CodeGenerator *cg, ASTNode *node, long *value, DataType *type) {
    long a, b, result;
    DataType left, right;
    if (!node) return false;
    if (node->type == AST_NUMBER_LITERAL) {
        *value = node->data.number.value;
        *type = node->data.number.type;
        return true;
    }
    if (node->type == AST_CAST_EXPR && !node->pointer_depth &&
        data_type_size(node->data.cast_expr.target_type) &&
        const_value(cg, node->data.cast_expr.operand, &a, &left)) {
        *type = node->data.cast_expr.target_type;
        *value = convert_const(cg, a, *type);
        return true;
    }
    if (node->type == AST_UNARY_OP && const_value(cg, node->data.unary_expr.operand, &a, &left)) {
        *type = promote(left);
        switch (node->data.unary_expr.operator) {
            case TOKEN_MINUS:       result = (long)(0 - (uint64_t)a); break;
            case TOKEN_NOT:         result = !a; *type = TYPE_INT; break;
            case TOKEN_BITWISE_NOT: result = ~a; break;
            default: return false;
        }
        *value = convert_const(cg, result, *type);
        return true;
    }
    if (node->type != AST_BINARY_OP ||
        !const_value(cg, node->data.binary_expr.left, &a, &left) ||
        !const_value(cg, node->data.binary_expr.right, &b, &right)) {
        return false;
    }

    TokenType op = node->data.binary_expr.operator;
    if (op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT) {
        *type = promote(left);
        if (b < 0 || b >= 8 * data_type_size(*type)) return false;
        if (op == TOKEN_LEFT_SHIFT) result = (long)((uint64_t)a << b);
        else result = *type == TYPE_UNSIGNED_LONG ? (long)((uint64_t)a >> b) : a >> b;
        *value = convert_const(cg, result, *type);
        return true;
    }

    *type = common_type(left, right);
    a = convert_const(cg, a, *type);
    b = convert_const(cg, b, *type);
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch (op) {
        case TOKEN_PLUS:        result = (long)(ua + ub); break;
        case TOKEN_MINUS:       result = (long)(ua - ub); break;
        case TOKEN_MULTIPLY:    result = (long)(ua * ub); break;
        case TOKEN_AMPERSAND:   result = a & b; break;
        case TOKEN_PIPE:        result = a | b; break;
        case TOKEN_BITWISE_XOR: result = a ^ b; break;
        case TOKEN_DIVIDE:
        case TOKEN_MODULO:
            if (!b) return false;
            if (*type == TYPE_UNSIGNED_LONG) result = (long)(op == TOKEN_DIVIDE ? ua / ub : ua % ub);
            else if (b == -1) result = op == TOKEN_DIVIDE ? (long)(0 - ua) : 0;    // LONG_MIN / -1 traps
            else result = op == TOKEN_DIVIDE ? a / b : a % b;
            break;
        default: return false;
    }
    *value = convert_const(cg, result, *type);
    return true;
}

static void emit_bytes(CodeGenerator *cg, const char *bytes, int count) {
    for (int i = 0; i < count; i++) {
        codegen_emit(cg, "    .byte %d", (unsigned char)bytes[i]);
    }
}

static void emit_global_value(CodeGenerator *cg, ASTNode *node, CType type, ASTNode *init) {
    HostState *hs = cg->host;
    long value;
    DataType value_type;
    if (init->type == AST_STRING_LITERAL && type.ptr == 1 && data_type_size(type.base) == 1) {
        hs->strings = grow(hs->strings, hs->string_count, &hs->string_cap, sizeof(char *));
        hs->strings[hs->string_count] = strdup(init->data.string.value);
        codegen_emit(cg, "    .quad %sstr%d", label_prefix(cg), hs->string_count++);
    } else if (const_value(cg, init, &value, &value_type) && (!type.ptr || value == 0)) {
        static const char *directives[] = {".byte", ".short", ".long", ".quad"};
        if (!type.ptr) value = convert_const(cg, value, type.base);
        codegen_emit(cg, "    %s %ld", directives[size_shift(scalar_size(type))], value);
    } else {
        fail(node, "The initializer of global '%s' is not a constant kcc can evaluate",
             node->data.var_decl.name);
    }
}

static void gen_global(CodeGenerator *cg, ASTNode *node, CType type) {
    ASTNode *init = node->data.var_decl.initializer;
    const char *name = node->data.var_decl.name;
    int size = scalar_size(type);

    codegen_emit(cg, "");
    if (!node->is_static) codegen_emit(cg, ".globl %s%s", sym_prefix(cg), name);
    codegen_emit(cg, ".p2align 3");
    codegen_emit(cg, "%s%s:", sym_prefix(cg), name);

    int given = 0;
    if (init && init->type == AST_ARRAY_LITERAL) {
        CType element = type;
        element.array = 0;
        given = init->data.array_literal.element_count;
        for (int i = 0; i < given; i++) {
            emit_global_value(cg, node, element, init->data.array_literal.elements[i]);
        }
    } else if (init && type.array) {
        char *bytes = strdup(init->data.string.value);
        given = codegen_decode_string(init->data.string.value, bytes);
        emit_bytes(cg, bytes, given);
        free(bytes);
    } else if (init) {
        emit_global_value(cg, node, type, init);
        given = 1;
    }
    long remaining = (long)((type.array ? type.array : 1) - given) * size;
    if (remaining > 0) codegen_emit(cg, "    .zero %ld", remaining);
}

/**
 * Decodes the C escapes in a string literal's source text.
 * `out` needs room for strlen(text) + 1 bytes. Returns the decoded length.
 */
int codegen_decode_string(const char *text, char *out) {
    int length = 0;
    while (*text) {
        if (*text != '\\' || !text[1]) {
            out[length++] = *text++;
            continue;
        }
        char c = *++text;
        if (c >= '0' && c <= '7') {
            int value = 0;
            for (int i = 0; i < 3 && *text >= '0' && *text <= '7'; i++) {
                value = value * 8 + (*text++ - '0');
            }
            out[length++] = (char)value;
            continue;
        }
        if (c == 'x' && isxdigit((unsigned char)text[1])) {
            char *end;
            out[length++] = (char)strtol(text + 1, &end, 16);
            text = end;
            continue;
        }
        switch (c) {
            case 'n': c = '\n'; break;
            case 't': c = '\t'; break;
            case 'r': c = '\r'; break;
            case 'a': c = '\a'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'v': c = '\v'; break;
            default: break;     // \\ \" \' \? stand for themselves
        }
        out[length++] = c;
        text++;
    }
    out[length] = '\0';
    return length;
}

// ---------------------------------------------------------------------------
// Entry points
// ---------------------------------------------------------------------------

static void free_state(HostState *hs) {
    leave_scope(hs, 0, 0);
    for (int i = 0; i < hs->global_count; i++) free(hs->globals[i].name);
    for (int i = 0; i < hs->string_count; i++) free(hs->strings[i]);
    for (int i = 0; i < hs->warned_count; i++) free(hs->warned[i]);
    free(hs->locals);
    free(hs->globals);
    free(hs->functions);
    free(hs->strings);
    free(hs->warned);
}

bool codegen_generate(CodeGenerator *cg, ASTNode *ast) {
    if (!cg || !ast || ast->type != AST_PROGRAM) return false;

    HostState state = {0};
    HostState *hs = cg->host = &state;
    int errors_before = error_count();
    int count = ast->data.program.declaration_count;
    ASTNode **decls = ast->data.program.declarations;

    // First pass: collect every function and global, so order doesn't matter.
    for (int i = 0; i < count; i++) {
        ASTNode *decl = decls[i];
        if (decl->type == AST_FUNCTION_DECLARATION) {
            ASTNode *previous = find_function(hs, decl->data.function_decl.name);
            if (previous && previous->data.function_decl.body && decl->data.function_decl.body) {
                fail(decl, "Function '%s' is defined twice", decl->data.function_decl.name);
            }
            hs->functions = grow(hs->functions, hs->function_count, &hs->function_cap, sizeof(ASTNode *));
            hs->functions[hs->function_count++] = decl;
        } else if (decl->type == AST_VAR_DECL || decl->type == AST_VARIABLE_DECLARATION) {
            CType type;
            if (!declared_type(decl, &type)) continue;
            if (find_variable(hs->globals, hs->global_count, decl->data.var_decl.name)) {
                fail(decl, "Global '%s' is declared twice", decl->data.var_decl.name);
                continue;
            }
            hs->globals = grow(hs->globals, hs->global_count, &hs->global_cap, sizeof(Variable));
            Variable *var = &hs->globals[hs->global_count++];
            var->name = strdup(decl->data.var_decl.name);
            var->type = type;
            var->offset = 0;
        } else if (decl->type != AST_STRUCT && decl->type != AST_UNION &&
                   decl->type != AST_ENUM && decl->type != AST_TYPEDEF) {
            // Type definitions generate no code; anything else needs support.
            fail(decl, "%s is not supported when generating %s code",
                 ast_node_type_to_string(decl->type), IS_ARM(cg) ? "arm64" : "x86-64");
        }
    }

    codegen_emit(cg, "%s Generated by KCC v%s for %s-%s", IS_ARM(cg) ? "//" : "#", KCC_VERSION,
                 IS_ARM(cg) ? "arm64" : "x86_64", IS_MACOS(cg) ? "macos" :
                 cg->target.platform == KCC_PLATFORM_LINUX ? "linux" : "bare-metal");
    if (IS_MACOS(cg)) codegen_emit(cg, ".build_version macos, 11, 0");
    codegen_emit(cg, ".text");
    for (int i = 0; i < count; i++) {
        if (decls[i]->type == AST_FUNCTION_DECLARATION && decls[i]->data.function_decl.body) {
            gen_function(cg, decls[i]);
        }
    }

    codegen_emit(cg, "");
    codegen_emit(cg, ".data");
    for (int i = 0; i < count; i++) {
        if (decls[i]->type != AST_VAR_DECL && decls[i]->type != AST_VARIABLE_DECLARATION) continue;
        Variable *var = find_variable(hs->globals, hs->global_count, decls[i]->data.var_decl.name);
        if (var) gen_global(cg, decls[i], var->type);
    }

    if (hs->string_count) {
        codegen_emit(cg, "");
        codegen_emit(cg, IS_MACOS(cg) ? ".section __TEXT,__const" : ".section .rodata");
    }
    for (int i = 0; i < hs->string_count; i++) {
        char *bytes = strdup(hs->strings[i]);
        int length = codegen_decode_string(hs->strings[i], bytes);
        codegen_emit(cg, "%sstr%d:", label_prefix(cg), i);
        emit_bytes(cg, bytes, length + 1);
        free(bytes);
    }
    if (!IS_MACOS(cg)) codegen_emit(cg, ".section .note.GNU-stack,\"\",%%progbits");

    free_state(hs);
    cg->host = NULL;
    return error_count() == errors_before && !ferror(cg->output_file);
}
