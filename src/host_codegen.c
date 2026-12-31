/**
 * @file host_codegen.c
 * @brief Native code generation for arm64 and x86-64, on macOS and Linux, and for the SH-2.
 *
 * The target is chosen at run time (codegen->target), so one kcc binary can
 * generate code for either CPU whichever one it runs on.
 *
 * Model: every expression leaves its value in x0 / rax, extended to 64 bits:
 * with zeros if its type is unsigned, otherwise with copies of the sign. Temporaries go on the stack in 16-byte slots, which keeps the stack
 * aligned for calls at all times. Locals live below the frame pointer.
 * An expression whose value is a struct or union leaves its address instead.
 *
 * The SH-2 is a 32-bit CPU, so there the same is done with r0 and 4-byte slots;
 * sh2_target.c has its instructions. A 64-bit integer (is_wide) takes r0 and r1,
 * and two slots. There is no floating point yet.
 *
 * On arm64, arm_tidy.c then shortens each function; lines starting with \001
 * tell it what the instructions alone don't.
 *
 * Anything the generator cannot translate is reported as an error; it never
 * emits a placeholder and carries on.
 */

#include "kcc.h"
#include "arm_tidy.h"
#include "builtins.h"
#include "sh2_target.h"

#include <stdint.h>

#define MAX_LOOP_DEPTH 64
#define MAX_CALL_ARGS 64

/** A value type: a base type, a pointer depth, and an array length (0 = not an array, -1 = no size). */
typedef struct {
    DataType base;
    int ptr;
    int array;
    RecordType *record;     // for structs and unions, arrays behind a pointer, and functions
    bool unaligned;         // may not be on its natural boundary, as in a packed struct
} CType;

typedef struct {
    char *name;
    CType type;
    int offset;     // distance below the frame pointer (locals only)

    // Globals only; they can be declared more than once
    // A static local is kept as a global, and its name in the function refers to that
    int static_index;       // one more than its place in the globals, or 0
    ASTNode *definition;    // the declaration that defines it, or NULL if another file does
    bool is_static, is_weak, is_used;
    int align;
    const char *section;

    const char *register_name;      // where asm wants it, for a local
} Variable;

/** The values a switch can jump to, collected while generating its body. */
typedef struct SwitchState {
    struct { long low, high; int label; } *cases;
    int case_count, case_cap;
    int default_label;      // -1 when there is none
    CType type;             // of the value being tested
} SwitchState;

/** What an SH-2 function keeps between its frame pointer and its arguments: pr and the old r14. */
#define SH2_FRAME_LINKS 8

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

    bool in_function;
    int stack_size;         // bytes of locals in use
    int max_stack_size;     // high-water mark for the current function
    CType return_type;
    int return_label;
    int return_slot;        // where the address for a large returned struct is kept
    int break_labels[MAX_LOOP_DEPTH];
    int continue_labels[MAX_LOOP_DEPTH];
    int loop_depth;
    SwitchState *current_switch;
    struct { char *name; int label; bool defined; ASTNode *used_by; } *labels;
    int label_count, label_cap;
    const char *function_name;
    RecordType *types;          // made while generating, as for &array
    FILE *static_data;      // the static locals, written as they are declared
    int static_count;
    unsigned sh2_helpers;       // the ones that sh2_write_helpers has to write

    // In a function that takes "..."
    bool is_variadic;
    int saved_registers;    // where its argument registers are kept
    int named_registers;    // how many of them the named parameters use
    int named_vectors;      // and how many vector registers
    int named_stack;        // bytes of named arguments on the caller's stack
} HostState;

static CType gen_expr(CodeGenerator *cg, ASTNode *node);
static void gen_stmt(CodeGenerator *cg, ASTNode *node);
static void gen_global(CodeGenerator *cg, ASTNode *node, Variable *var);
static void emit_section(CodeGenerator *cg, ASTNode *node, const char *section, bool is_code);

#define IS_ARM(cg) ((cg)->target.arch == KCC_ARCH_ARM64)
#define IS_SH2(cg) ((cg)->target.arch == KCC_ARCH_SH2)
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

static const char *cpu_name(CodeGenerator *cg) { return IS_ARM(cg) ? "arm64" : IS_SH2(cg) ? "sh2" : "x86_64"; }

/** Emits one instruction line, picking the text for the current CPU. */
#define EMIT(cg, arm, x86) codegen_emit(cg, "%s", IS_ARM(cg) ? "    " arm : "    " x86)

static const char *sym_prefix(CodeGenerator *cg) { return IS_MACOS(cg) || IS_SH2(cg) ? "_" : ""; }
static const char *label_prefix(CodeGenerator *cg) { return IS_MACOS(cg) ? "L" : ".L"; }

static int new_label(CodeGenerator *cg) { return cg->label_counter++; }

static void emit_label(CodeGenerator *cg, int label) {
    codegen_emit(cg, "%s%d:", label_prefix(cg), label);
}

static void emit_jump(CodeGenerator *cg, int label) {
    if (IS_SH2(cg)) {
        codegen_emit(cg, "\001jump %d", label);
        return;
    }
    codegen_emit(cg, "    %s %s%d", IS_ARM(cg) ? "b" : "jmp", label_prefix(cg), label);
}

static void emit_jump_if_zero(CodeGenerator *cg, int label) {
    if (IS_ARM(cg)) {
        // cbz reaches 1 MB; branch over an unconditional jump to reach further.
        int over = new_label(cg);
        codegen_emit(cg, "    cbnz x0, %s%d", label_prefix(cg), over);
        emit_jump(cg, label);
        emit_label(cg, over);
    } else if (IS_SH2(cg)) {
        codegen_emit(cg, "    tst r0,r0");
        codegen_emit(cg, "\001if 1 %d", label);
    } else {
        codegen_emit(cg, "    testq %%rax, %%rax");
        codegen_emit(cg, "    je %s%d", label_prefix(cg), label);
    }
}

// ---------------------------------------------------------------------------
// Types
// ---------------------------------------------------------------------------

static CType make_type(DataType base, int ptr) {
    CType type = {base, ptr, 0, NULL, false};
    return type;
}

/** The type of a variable, parameter, cast or function result. */
static CType node_type(ASTNode *node, DataType base) {
    CType type = {base, node->pointer_depth, 0, node->record, false};
    return type;
}

static bool is_kind(CType type, RecordKind kind) {
    return type.record && type.record->kind == kind && type.ptr == 0 && !type.array;
}

static bool is_record(CType type) { return is_kind(type, RECORD_STRUCT); }
static bool is_function(CType type) { return is_kind(type, RECORD_FUNCTION); }

static TypeSpec to_spec(CType type) {
    return (TypeSpec){type.base, type.ptr, type.array, type.record};
}

static CType from_spec(TypeSpec spec) {
    return (CType){spec.base, spec.depth, spec.array, spec.record, false};
}

/** Looks inside the type of an array that was behind a pointer or in another array. */
static CType open_array(CType type) {
    if (!is_kind(type, RECORD_ARRAY)) return type;
    CType inner = from_spec(type.record->inner);
    inner.unaligned = type.unaligned;
    return inner;
}

/** What a pointer points at. */
static CType pointed_type(CType type) {
    type.ptr--;
    return open_array(type);
}

/** What an array holds. */
static CType element_type(CType type) {
    type.array = 0;
    return open_array(type);
}

static bool is_pointer(CType type) { return type.ptr > 0 && !type.array; }
static bool is_void(CType type) { return type.base == TYPE_VOID && type.ptr == 0; }

/** float or double. Their values are kept as bits in x0 / rax, and only move to a vector register for arithmetic. */
static bool is_floating(CType type) {
    return !type.ptr && !type.array && !type.record && (type.base == TYPE_FLOAT || type.base == TYPE_DOUBLE);
}

/** A 64-bit integer on a 32-bit CPU, which takes two registers. */
static bool is_wide(CType type) {
    return !type.ptr && !type.array && !type.record &&
           (type.base == TYPE_LONG_LONG || type.base == TYPE_UNSIGNED_LONG_LONG);
}

static bool is_supported(CType type) {
    if (pointer_size() < 8 && !type.ptr && (type.base == TYPE_FLOAT || type.base == TYPE_DOUBLE)) return false;
    return type.base == TYPE_VOID || type.record || data_type_size(type.base) > 0;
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
        case TYPE_BOOL:
        case TYPE_UNSIGNED_CHAR:
        case TYPE_UNSIGNED_SHORT:
        case TYPE_UNSIGNED_INT:
        case TYPE_UNSIGNED_LONG:
        case TYPE_UNSIGNED_LONG_LONG:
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
    if (a == TYPE_DOUBLE || b == TYPE_DOUBLE) return TYPE_DOUBLE;
    if (a == TYPE_FLOAT || b == TYPE_FLOAT) return TYPE_FLOAT;
    if (a == TYPE_UNSIGNED_LONG_LONG || b == TYPE_UNSIGNED_LONG_LONG) return TYPE_UNSIGNED_LONG_LONG;
    if (a == TYPE_LONG_LONG || b == TYPE_LONG_LONG) return TYPE_LONG_LONG;
    if (a == TYPE_UNSIGNED_LONG || b == TYPE_UNSIGNED_LONG) return TYPE_UNSIGNED_LONG;
    if (a == TYPE_LONG || b == TYPE_LONG) {
        // A long that is no larger than an int can't hold every unsigned one
        bool other = a == TYPE_UNSIGNED_INT || b == TYPE_UNSIGNED_INT;
        return other && data_type_size(TYPE_LONG) == 4 ? TYPE_UNSIGNED_LONG : TYPE_LONG;
    }
    if (a == TYPE_UNSIGNED_INT || b == TYPE_UNSIGNED_INT) return TYPE_UNSIGNED_INT;
    return TYPE_INT;
}

/** Size of one value (one element, for an array). */
static int scalar_size(CType type) {
    if (type.ptr > 0) return pointer_size();
    if (type.base == TYPE_VOID) return 1;   // GNU-style void* arithmetic
    if (type.record) return (int)type.record->size;
    int size = data_type_size(type.base);
    return size ? size : 4;                 // an unsupported type, already reported
}

static int type_align(CType type) {
    if (type.ptr == 0 && type.record) return type.record->align;
    int size = scalar_size(type);
    return size > pointer_size() ? pointer_size() : size;
}

static long object_size(CType type) {
    long size = scalar_size(type);
    return type.array > 0 ? size * type.array : type.array < 0 ? 0 : size;
}

/** The shift that multiplies by a size, or -1 if it is not a power of two. */
static int size_shift(int size) {
    for (int shift = 0; shift < 31; shift++) {
        if (size == 1 << shift) return shift;
    }
    return -1;
}

/** Size of what a pointer points at. */
static int pointee_size(CType type) {
    type.ptr--;
    return scalar_size(type);
}

static void emit_narrow(CodeGenerator *cg, CType type);

/** An array used as a value becomes a pointer to its first element, and a function one to itself. */
static CType decay(CType type) {
    if (type.array) {
        type.array = 0;
        type.ptr++;
    } else if (is_function(type)) {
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

static Variable *add_local(CodeGenerator *cg, const char *name, CType type, int align) {
    HostState *hs = cg->host;
    long size = object_size(type);
    if (align < type_align(type)) align = type_align(type);
    if (type.array || is_record(type)) {
        // Lets a whole object be cleared and passed in registers 8 bytes at a time
        int word = pointer_size();
        if (align < word) align = word;
        size = (size + word - 1) / word * word;
    }
    if (IS_SH2(cg)) {       // whose stack is only aligned to 4
        if (type_align(type) > 4) error_report(ERROR_SEMANTIC, 0, 0, "Local variable '%s' cannot be aligned to more than 4 bytes", name);
        if (align > 4) align = 4;
    }
    if (align > 16) {
        error_report(ERROR_SEMANTIC, 0, 0, "Local variable '%s' cannot be aligned to more than 16 bytes", name);
        align = 16;
    }
    long offset = (hs->stack_size + size + align - 1) / align * align;
    if (offset > INT32_MAX / 2) {
        error_fatal("Local variable '%s' is too large", name);
    }
    hs->locals = grow(hs->locals, hs->local_count, &hs->local_cap, sizeof(Variable));
    Variable *var = &hs->locals[hs->local_count++];
    *var = (Variable){0};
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
    else if (IS_SH2(cg)) sh2_const(cg, 0, value);
    else codegen_emit(cg, "    movabsq $%ld, %%rax", value);
}

static void push(CodeGenerator *cg) {
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    str x0, [sp, #-16]!");
    } else if (IS_SH2(cg)) {
        codegen_emit(cg, "    mov.l r0,@-r15");
    } else {
        codegen_emit(cg, "    subq $16, %%rsp");
        codegen_emit(cg, "    movq %%rax, (%%rsp)");
    }
}

/** Pops into x1 / rcx. */
static void pop_second(CodeGenerator *cg) {
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    ldr x1, [sp], #16");
    } else if (IS_SH2(cg)) {
        codegen_emit(cg, "    mov.l @r15+,r1");
    } else {
        codegen_emit(cg, "    movq (%%rsp), %%rcx");
        codegen_emit(cg, "    addq $16, %%rsp");
    }
}

/** Loads a constant of the given type. */
static void emit_typed_const(CodeGenerator *cg, long value, CType type) {
    if (is_wide(type)) sh2_wide_const(cg, value);
    else emit_const(cg, value);
}

static void push_value(CodeGenerator *cg, CType type) {
    if (is_wide(type)) sh2_wide_push(cg);
    else push(cg);
}

/** Pops the address that emit_store wants for a value of the given type. */
static void pop_target(CodeGenerator *cg, CType type) {
    if (is_wide(type)) codegen_emit(cg, "    mov.l @r15+,r2");
    else pop_second(cg);
}

/** Puts a local's address into arm64 register x<arm> or an x86-64 register. On the SH-2 it is r0, r1 or else r3. */
static void emit_local_address_in(CodeGenerator *cg, int offset, int arm, const char *x86) {
    if (IS_SH2(cg)) {
        sh2_frame_address(cg, arm > 1 ? 3 : arm, offset);
    } else if (!IS_ARM(cg)) {
        codegen_emit(cg, "    leaq -%d(%%rbp), %s", offset, x86);
    } else if (offset <= 4095) {
        codegen_emit(cg, "    sub x%d, x29, #%d", arm, offset);
    } else {
        arm_load_const(cg, arm, offset);
        codegen_emit(cg, "    sub x%d, x29, x%d", arm, arm);
    }
}

/** Puts a local's address where emit_store, or emit_copy, wants it. */
static void emit_local_target(CodeGenerator *cg, int offset, CType type) {
    if (is_wide(type)) sh2_frame_address(cg, 2, offset);
    else emit_local_address_in(cg, offset, 1, "%rcx");
}

static void emit_local_address(CodeGenerator *cg, int offset) {
    emit_local_address_in(cg, offset, 0, "%rax");
}

/** Puts an address relative to the stack pointer into a register. Uses x9. */
static void emit_stack_address(CodeGenerator *cg, int offset, int arm, const char *x86) {
    if (!IS_ARM(cg)) {
        codegen_emit(cg, "    leaq %d(%%rsp), %s", offset, x86);
    } else if (offset <= 4095) {
        codegen_emit(cg, "    add x%d, sp, #%d", arm, offset);
    } else {
        arm_load_const(cg, 9, offset);
        codegen_emit(cg, "    add x%d, sp, x9", arm);
    }
}

/** Moves the stack pointer down by whole slots, or up if negative. Uses x9. */
static void emit_reserve_stack(CodeGenerator *cg, int size) {
    if (!size) return;
    if (IS_SH2(cg)) {
        sh2_reserve_stack(cg, size);
        return;
    }
    const char *op = IS_ARM(cg) ? (size > 0 ? "sub" : "add") : (size > 0 ? "subq" : "addq");
    if (size < 0) size = -size;
    if (!IS_ARM(cg)) {
        codegen_emit(cg, "    %s $%d, %%rsp", op, size);
    } else if (size <= 4095) {
        codegen_emit(cg, "    %s sp, sp, #%d", op, size);
    } else {
        arm_load_const(cg, 9, size);
        codegen_emit(cg, "    %s sp, sp, x9", op);
    }
}

/** Adds a constant to the address in x0 / rax. */
static void emit_add_offset(CodeGenerator *cg, long offset) {
    if (!offset) return;
    if (IS_SH2(cg)) {
        sh2_add(cg, 0, offset);
    } else if (!IS_ARM(cg)) {
        codegen_emit(cg, "    addq $%ld, %%rax", offset);
    } else if (offset <= 4095) {
        codegen_emit(cg, "    add x0, x0, #%ld", offset);
    } else {
        arm_load_const(cg, 9, offset);
        codegen_emit(cg, "    add x0, x0, x9");
    }
}

/**
 * Copies a struct from the address in x0 / rax to the one in x1 / rcx, and
 * leaves the destination in x0 / rax. Moves pieces no larger than the type's
 * alignment, or single bytes if either side is unaligned.
 * Uses x9 to x12, or rdx, rsi, rdi and r8.
 */
static void emit_copy(CodeGenerator *cg, CType type) {
    int size = scalar_size(type), word = pointer_size();
    int piece = type.unaligned ? 1 : type_align(type) > word ? word : type_align(type);
    if (IS_SH2(cg)) {
        sh2_copy(cg, size, piece);
        return;
    }
    int count = size / piece;
    const char *arm_op = piece == 1 ? "b" : piece == 2 ? "h" : "", *arm_reg = piece == 8 ? "x9" : "w9";
    const char *x86_op = piece == 1 ? "movb" : piece == 2 ? "movw" : piece == 4 ? "movl" : "movq";
    const char *x86_reg = piece == 1 ? "%dl" : piece == 2 ? "%dx" : piece == 4 ? "%edx" : "%rdx";
    if (count <= 16) {
        for (int at = 0; at < size; at += piece) {
            if (IS_ARM(cg)) {
                codegen_emit(cg, "    ldr%s %s, [x0, #%d]", arm_op, arm_reg, at);
                codegen_emit(cg, "    str%s %s, [x1, #%d]", arm_op, arm_reg, at);
            } else {
                codegen_emit(cg, "    %s %d(%%rax), %s", x86_op, at, x86_reg);
                codegen_emit(cg, "    %s %s, %d(%%rcx)", x86_op, x86_reg, at);
            }
        }
    } else {
        int loop = new_label(cg);
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    mov x11, x0");
            codegen_emit(cg, "    mov x12, x1");
            arm_load_const(cg, 10, count);
            emit_label(cg, loop);
            codegen_emit(cg, "    ldr%s %s, [x11], #%d", arm_op, arm_reg, piece);
            codegen_emit(cg, "    str%s %s, [x12], #%d", arm_op, arm_reg, piece);
            codegen_emit(cg, "    subs x10, x10, #1");
            codegen_emit(cg, "    b.ne %s%d", label_prefix(cg), loop);
        } else {
            codegen_emit(cg, "    movq %%rax, %%rsi");
            codegen_emit(cg, "    movq %%rcx, %%rdi");
            codegen_emit(cg, "    movl $%d, %%r8d", count);
            emit_label(cg, loop);
            codegen_emit(cg, "    %s (%%rsi), %s", x86_op, x86_reg);
            codegen_emit(cg, "    %s %s, (%%rdi)", x86_op, x86_reg);
            codegen_emit(cg, "    addq $%d, %%rsi", piece);
            codegen_emit(cg, "    addq $%d, %%rdi", piece);
            codegen_emit(cg, "    decl %%r8d");
            codegen_emit(cg, "    jne %s%d", label_prefix(cg), loop);
        }
    }
    EMIT(cg, "mov x0, x1", "movq %rcx, %rax");
}

/** Clears a local array or struct; these are aligned to 8 bytes (4 on the SH-2) and padded to match. */
static void emit_clear_local(CodeGenerator *cg, int offset, long size) {
    if (IS_SH2(cg)) {
        emit_local_address(cg, offset);
        sh2_clear(cg, (size + 3) / 4);
        return;
    }
    long count = (size + 7) / 8;
    if (count <= 8) {
        emit_local_address(cg, offset);
        for (long i = 0; i < count; i++) {
            codegen_emit(cg, IS_ARM(cg) ? "    str xzr, [x0, #%ld]" : "    movq $0, %ld(%%rax)", i * 8);
        }
        return;
    }
    int loop = new_label(cg);
    emit_local_address(cg, offset);
    if (IS_ARM(cg)) {
        arm_load_const(cg, 1, count);
        emit_label(cg, loop);
        codegen_emit(cg, "    str xzr, [x0], #8");
        codegen_emit(cg, "    subs x1, x1, #1");
        codegen_emit(cg, "    b.ne %s%d", label_prefix(cg), loop);
    } else {
        codegen_emit(cg, "    movq $%ld, %%rcx", count);
        emit_label(cg, loop);
        codegen_emit(cg, "    movq $0, (%%rax)");
        codegen_emit(cg, "    addq $8, %%rax");
        codegen_emit(cg, "    decq %%rcx");
        codegen_emit(cg, "    jne %s%d", label_prefix(cg), loop);
    }
}

/** Puts the address of a symbol defined in this file into x0 / rax. */
static void emit_symbol_address(CodeGenerator *cg, const char *prefix, const char *name) {
    if (IS_SH2(cg)) {
        sh2_symbol(cg, 0, prefix, name);
        return;
    }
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
    if (IS_SH2(cg)) {
        if (is_wide(type)) sh2_wide_load(cg, type.unaligned);
        else sh2_load(cg, scalar_size(type), zero, type.unaligned);
        return;
    }
    if (type.unaligned && IS_ARM(cg) && scalar_size(type) > 1) {
        // arm64 can be set to refuse unaligned access, so go byte by byte
        int size = scalar_size(type);
        codegen_emit(cg, "    ldrb w9, [x0]");
        for (int i = 1; i < size; i++) {
            codegen_emit(cg, "    ldrb w10, [x0, #%d]", i);
            codegen_emit(cg, "    orr x9, x9, x10, lsl #%d", i * 8);
        }
        codegen_emit(cg, "    mov x0, x9");
        emit_narrow(cg, type);
        return;
    }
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

/** Stores x0 / rax at the address in x1 / rcx (for a 64-bit integer on the SH-2, in r2). */
static void emit_store(CodeGenerator *cg, CType type) {
    if (IS_SH2(cg)) {
        if (is_wide(type)) sh2_wide_store(cg, type.unaligned);
        else sh2_store(cg, scalar_size(type), type.unaligned);
        return;
    }
    if (type.unaligned && IS_ARM(cg) && scalar_size(type) > 1) {
        codegen_emit(cg, "    strb w0, [x1]");
        for (int i = 1; i < scalar_size(type); i++) {
            codegen_emit(cg, "    lsr x9, x0, #%d", i * 8);
            codegen_emit(cg, "    strb w9, [x1, #%d]", i);
        }
        return;
    }
    switch (scalar_size(type)) {
        case 1: EMIT(cg, "strb w0, [x1]", "movb %al, (%rcx)"); break;
        case 2: EMIT(cg, "strh w0, [x1]", "movw %ax, (%rcx)"); break;
        case 4: EMIT(cg, "str w0, [x1]", "movl %eax, (%rcx)"); break;
        default: EMIT(cg, "str x0, [x1]", "movq %rax, (%rcx)"); break;
    }
}

/** Truncates x0 / rax to the type and extends it back to 64 bits. */
static void emit_narrow(CodeGenerator *cg, CType type) {
    if (is_void(type) || is_record(type)) return;
    bool zero = is_unsigned(cg, type);
    if (IS_SH2(cg)) {
        sh2_narrow(cg, scalar_size(type), zero);
        return;
    }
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

/** Moves bits between x0 / rax or x1 / rcx (`second`) and the vector register with the same number. */
static void emit_move_bits(CodeGenerator *cg, bool second, DataType type, bool to_vector) {
    bool wide = type == TYPE_DOUBLE;
    char general[8], vector[8];
    if (IS_ARM(cg)) {
        snprintf(general, sizeof(general), "%c%d", wide ? 'x' : 'w', second);
        snprintf(vector, sizeof(vector), "%c%d", wide ? 'd' : 's', second);
        codegen_emit(cg, "    fmov %s, %s", to_vector ? vector : general, to_vector ? general : vector);
    } else {
        snprintf(general, sizeof(general), "%%%c%s", wide ? 'r' : 'e', second ? "cx" : "ax");
        snprintf(vector, sizeof(vector), "%%xmm%d", second);
        codegen_emit(cg, "    mov%c %s, %s", wide ? 'q' : 'd', to_vector ? general : vector, to_vector ? vector : general);
    }
}

/** Converts the number in x0 / rax, or x1 / rcx if `second`, into d0 / s0 / xmm0 or register 1. Uses rdx. */
static void emit_to_vector(CodeGenerator *cg, bool second, CType from, DataType to) {
    int reg = second;
    bool wide = to == TYPE_DOUBLE;
    if (is_floating(from)) {
        emit_move_bits(cg, second, from.base, true);
        if (from.base == to) return;
        if (IS_ARM(cg)) codegen_emit(cg, wide ? "    fcvt d%d, s%d" : "    fcvt s%d, d%d", reg, reg);
        else codegen_emit(cg, "    %s %%xmm%d, %%xmm%d", wide ? "cvtss2sd" : "cvtsd2ss", reg, reg);
        return;
    }
    // Smaller types were extended to 64 bits, so only unsigned long needs more
    bool is_ulong = from.base == TYPE_UNSIGNED_LONG;
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    %s %c%d, x%d", is_ulong ? "ucvtf" : "scvtf", wide ? 'd' : 's', reg, reg);
        return;
    }
    const char *general = second ? "%rcx" : "%rax", *convert = wide ? "cvtsi2sdq" : "cvtsi2ssq";
    int large = new_label(cg), done = new_label(cg);
    if (is_ulong) {
        codegen_emit(cg, "    testq %s, %s", general, general);
        codegen_emit(cg, "    js %s%d", label_prefix(cg), large);
    }
    codegen_emit(cg, "    %s %s, %%xmm%d", convert, general, reg);
    if (!is_ulong) return;
    emit_jump(cg, done);
    // Halve it, keeping the last bit so that it still rounds the same way
    emit_label(cg, large);
    codegen_emit(cg, "    movq %s, %%rdx", general);
    codegen_emit(cg, "    shrq $1, %%rdx");
    codegen_emit(cg, "    andl $1, %s", second ? "%ecx" : "%eax");
    codegen_emit(cg, "    orq %s, %%rdx", general);
    codegen_emit(cg, "    %s %%rdx, %%xmm%d", convert, reg);
    codegen_emit(cg, "    %s %%xmm%d, %%xmm%d", wide ? "addsd" : "addss", reg, reg);
    emit_label(cg, done);
}

/** Makes x0 / rax 0 only if the value in it is. */
static void emit_condition(CodeGenerator *cg, CType type) {
    if (is_wide(type)) codegen_emit(cg, "    or r1,r0");
    // Without its sign bit, only a zero has no bits left
    if (!is_floating(type) || IS_SH2(cg)) return;
    if (type.base == TYPE_DOUBLE) EMIT(cg, "lsl x0, x0, #1", "shlq $1, %rax");
    else EMIT(cg, "lsl w0, w0, #1", "shll $1, %eax");
}

static bool is_bool(CType type) { return !type.ptr && !type.array && !type.record && type.base == TYPE_BOOL; }

/** Converts the number in x0 / rax from one type to another. Uses x86-64's rdx. */
static void emit_convert(CodeGenerator *cg, CType from, CType to) {
    if (IS_SH2(cg) && (is_floating(to) || is_floating(from))) return;       // already reported
    if (is_bool(to)) {
        if (is_bool(from) || is_record(from) || is_void(from)) return;
        emit_condition(cg, from);
        if (IS_SH2(cg)) {
            codegen_emit(cg, "    tst r0,r0");
            codegen_emit(cg, "    movt r0");
            codegen_emit(cg, "    xor #1,r0");
        } else if (IS_ARM(cg)) {
            codegen_emit(cg, "    cmp x0, #0");
            codegen_emit(cg, "    cset w0, ne");
        } else {
            codegen_emit(cg, "    testq %%rax, %%rax");
            codegen_emit(cg, "    setne %%al");
            codegen_emit(cg, "    movzbl %%al, %%eax");
        }
        return;
    }
    if (is_wide(to)) {
        if (is_wide(from) || is_record(from) || is_void(from)) return;
        codegen_emit(cg, "    mov r0,r1");
        sh2_extend(cg, 0, 1, is_unsigned(cg, from));
        return;
    }
    if (is_wide(from)) codegen_emit(cg, "    mov r1,r0");
    if (is_floating(to)) {
        if (is_floating(from) && from.base == to.base) return;
        if (is_pointer(from) || is_record(from) || is_void(from)) return;       // already reported
        emit_to_vector(cg, false, from, to.base);
        emit_move_bits(cg, false, to.base, false);
        return;
    }
    if (!is_floating(from)) {
        emit_narrow(cg, to);
        return;
    }
    if (is_void(to) || is_pointer(to) || is_record(to)) return;
    if (IS_ARM(cg)) {
        emit_move_bits(cg, false, from.base, true);
        codegen_emit(cg, "    %s %c0, %c0", is_unsigned(cg, to) && scalar_size(to) >= 4 ? "fcvtzu" : "fcvtzs",
                     scalar_size(to) == 8 ? 'x' : 'w', from.base == TYPE_DOUBLE ? 'd' : 's');
        emit_narrow(cg, to);
        return;
    }
    emit_to_vector(cg, false, from, TYPE_DOUBLE);       // which is exact
    if (to.base != TYPE_UNSIGNED_LONG) {
        codegen_emit(cg, "    cvttsd2siq %%xmm0, %%rax");
        emit_narrow(cg, to);
        return;
    }
    // The instruction is signed, so take 2^63 away from what doesn't fit
    int large = new_label(cg), done = new_label(cg);
    codegen_emit(cg, "    movabsq $0x43e0000000000000, %%rdx");
    codegen_emit(cg, "    movq %%rdx, %%xmm1");
    codegen_emit(cg, "    ucomisd %%xmm1, %%xmm0");
    codegen_emit(cg, "    jae %s%d", label_prefix(cg), large);
    codegen_emit(cg, "    cvttsd2siq %%xmm0, %%rax");
    emit_jump(cg, done);
    emit_label(cg, large);
    codegen_emit(cg, "    subsd %%xmm1, %%xmm0");
    codegen_emit(cg, "    cvttsd2siq %%xmm0, %%rax");
    codegen_emit(cg, "    btcq $63, %%rax");
    emit_label(cg, done);
}

/** Loads a floating-point constant. */
static void emit_floating_const(CodeGenerator *cg, double value, DataType type) {
    uint64_t bits = 0;
    uint32_t half = 0;
    float small = (float)value;
    memcpy(&bits, &value, sizeof(bits));
    memcpy(&half, &small, sizeof(half));
    emit_const(cg, type == TYPE_FLOAT ? (long)half : (long)bits);
}

/** Multiplies x0 / rax by an element size. Uses x9. */
static void emit_scale(CodeGenerator *cg, int size) {
    if (IS_SH2(cg)) {
        sh2_multiply(cg, 0, size);
        return;
    }
    int shift = size_shift(size);
    if (shift == 0) return;
    if (shift > 0) {
        codegen_emit(cg, IS_ARM(cg) ? "    lsl x0, x0, #%d" : "    shlq $%d, %%rax", shift);
    } else if (IS_ARM(cg)) {
        arm_load_const(cg, 9, size);
        codegen_emit(cg, "    mul x0, x0, x9");
    } else {
        codegen_emit(cg, "    imulq $%d, %%rax, %%rax", size);
    }
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------

/** Evaluates an expression whose value is needed (so not void). It can be a struct. */
static CType gen_object(CodeGenerator *cg, ASTNode *node) {
    CType type = gen_expr(cg, node);
    if (is_void(type)) {
        fail(node, "A void value is used in an expression");
        return make_type(TYPE_INT, 0);
    }
    return type;
}

/** Evaluates an expression that must be a number or a pointer. */
static CType gen_value(CodeGenerator *cg, ASTNode *node) {
    CType type = gen_object(cg, node);
    if (is_record(type)) {
        fail(node, "A struct or union cannot be used here");
        return make_type(TYPE_INT, 0);
    }
    return type;
}

/** The size a pointer moves by, which has to be known. */
static int step_size(ASTNode *node, CType pointer) {
    int size = pointee_size(pointer);
    if (size > 0) return size;
    pointer.ptr--;
    fail(node, is_function(pointer) ? "A pointer to a function cannot be moved" :
                                      "The type this points to is not complete");
    return 1;
}

/** Finds a member, also inside anonymous structs and unions, and its total offset. */
static RecordField *find_field(RecordType *record, const char *name, long *offset) {
    for (int i = 0; i < record->field_count; i++) {
        RecordField *field = &record->fields[i];
        if (field->name && strcmp(field->name, name) == 0) {
            *offset += field->offset;
            return field;
        }
        if (!field->name) {
            long inner = *offset + field->offset;
            RecordField *found = find_field(field->record, name, &inner);
            if (found) {
                *offset = inner;
                return found;
            }
        }
    }
    return NULL;
}

static CType field_type(RecordField *field) {
    CType type = {field->base, field->depth, field->array, field->record, false};
    return type;
}

static CType gen_compound_literal(CodeGenerator *cg, ASTNode *node);
static bool const_value(CodeGenerator *cg, bool char_unsigned, ASTNode *node, long *value, DataType *type);

/** Puts the address of a global or a function into x0 / rax, wherever it is defined. */
static void emit_address_of(CodeGenerator *cg, const char *name, bool is_here, bool is_weak) {
    const char *prefix = sym_prefix(cg);
    // One from another file can be in a shared library, or missing if it is weak.
    // Then only the linker's table of addresses reaches it.
    bool bare = cg->target.platform == KCC_PLATFORM_NONE;
    if (is_here || (bare && !is_weak) || IS_SH2(cg)) {
        emit_symbol_address(cg, prefix, name);
    } else if (!IS_ARM(cg)) {
        codegen_emit(cg, "    movq %s%s@GOTPCREL(%%rip), %%rax", prefix, name);
    } else if (IS_MACOS(cg)) {
        codegen_emit(cg, "    adrp x0, %s%s@GOTPAGE", prefix, name);
        codegen_emit(cg, "    ldr x0, [x0, %s%s@GOTPAGEOFF]", prefix, name);
    } else {
        codegen_emit(cg, "    adrp x0, :got:%s%s", prefix, name);
        codegen_emit(cg, "    ldr x0, [x0, :got_lo12:%s%s]", prefix, name);
    }
}

static void emit_global_address(CodeGenerator *cg, Variable *var) {
    var->is_used = true;
    emit_address_of(cg, var->name, var->definition != NULL, var->is_weak);
    if (IS_ARM(cg)) codegen_emit(cg, "\001align %d", var->type.unaligned ? 1 : type_align(var->type));
}

static CType function_type(ASTNode *func) {
    return (CType){TYPE_FUNCTION_POINTER, 0, 0, func->signature, false};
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
            if (var && var->static_index) {
                var = &hs->globals[var->static_index - 1];
                emit_global_address(cg, var);
                return var->type;
            }
            if (var) {
                emit_local_address(cg, var->offset);
                return var->type;
            }
            var = find_variable(hs->globals, hs->global_count, name);
            if (var) {
                emit_global_address(cg, var);
                return var->type;
            }
            ASTNode *func = find_function(hs, name);
            if (!func) {
                fail(node, "Undeclared identifier '%s'", name);
                return fallback;
            }
            func->is_used = true;
            // One that is only inline gets its code from another file
            bool is_here = func->data.function_decl.body && (func->is_static || !func->is_inline);
            emit_address_of(cg, name, is_here, func->is_weak);
            return function_type(func);
        }

        case AST_ARRAY_ACCESS: {
            CType base = gen_value(cg, node->data.array_access.array_expr);
            if (!is_pointer(base)) {
                fail(node, "Only arrays and pointers can be indexed");
                return fallback;
            }
            push(cg);
            CType index = gen_value(cg, node->data.array_access.index_expr);
            if (is_pointer(index) || is_floating(index)) fail(node, "An array index must be an integer");
            emit_convert(cg, index, make_type(is_wide(index) ? TYPE_LONG : index.base, index.ptr));
            emit_scale(cg, step_size(node, base));
            pop_second(cg);
            if (IS_SH2(cg)) sh2_operator(cg, TOKEN_PLUS, true);
            else EMIT(cg, "add x0, x1, x0", "addq %rcx, %rax");
            base = pointed_type(base);
            if (is_void(base)) fail(node, "Cannot index a void pointer");
            return base;
        }

        case AST_POINTER_DEREFERENCE: {
            CType type = gen_value(cg, node->data.pointer_deref.operand);
            if (!is_pointer(type)) {
                fail(node, "Only pointers can be dereferenced");
                return fallback;
            }
            type = pointed_type(type);
            if (is_void(type)) fail(node, "Cannot dereference a void pointer");
            return type;
        }

        case AST_MEMBER_ACCESS: {
            const char *name = node->data.binary_expr.right->data.identifier.name;
            CType type;
            if (node->data.binary_expr.operator == TOKEN_ARROW) {
                type = gen_object(cg, node->data.binary_expr.left);
                if (is_pointer(type)) type.ptr--;
                else type.record = NULL;
            } else {
                type = gen_address(cg, node->data.binary_expr.left);
            }
            if (!is_record(type)) {
                fail(node, "'%s' needs a %s a struct or union before it",
                     node->data.binary_expr.operator == TOKEN_ARROW ? "->" : ".",
                     node->data.binary_expr.operator == TOKEN_ARROW ? "pointer to" : "value of");
                return fallback;
            }
            if (!type.record->complete) {
                fail(node, "'%s' is declared but its members are not", type.record->tag);
                return fallback;
            }
            long offset = 0;
            RecordField *field = find_field(type.record, name, &offset);
            if (!field) {
                fail(node, "There is no member called '%s'", name);
                return fallback;
            }
            emit_add_offset(cg, offset);
            CType member = field_type(field), element = member;
            element.array = 0;
            int need = type_align(element);
            member.unaligned = type.unaligned || type.record->align < need || offset % need;
            return member;
        }

        case AST_COMPOUND_LITERAL:
            return gen_compound_literal(cg, node);

        case AST_FUNCTION_CALL:
        case AST_ASSIGNMENT:
        case AST_BINARY_OP:     // the comma operator
        case AST_VA_ARG:
        case AST_TERNARY_OP: {
            // f().member: a struct's value is already an address
            CType type = gen_expr(cg, node);
            if (is_record(type)) return type;
            fail(node, "Expression is not assignable");
            return fallback;
        }

        default:
            fail(node, "Expression is not assignable");
            return fallback;
    }
}

static void check_assignable(ASTNode *node, CType to, CType from, ASTNode *value);

/** Evaluates a number or pointer and converts it to the type it is assigned to. */
static void gen_converted(CodeGenerator *cg, ASTNode *node, ASTNode *value, CType type) {
    CType from = gen_value(cg, value);
    check_assignable(node, type, from, value);
    emit_convert(cg, from, type);
}

/** Evaluates a condition: x0 / rax is 0 only if it is false. */
static void gen_condition(CodeGenerator *cg, ASTNode *node) {
    emit_condition(cg, gen_value(cg, node));
}

/** gen_operator for two numbers when at least one is a float or double. */
static CType gen_floating_operator(CodeGenerator *cg, ASTNode *node, TokenType op, CType left, CType right) {
    const CType int_type = make_type(TYPE_INT, 0);
    if (is_pointer(left) || is_pointer(right)) {
        fail(node, "Operator %s cannot be used with a pointer and a floating-point number", token_type_to_string(op));
        return int_type;
    }
    if (IS_SH2(cg)) return int_type;        // already reported
    CType result = make_type(common_type(left.base, right.base), 0);
    bool wide = result.base == TYPE_DOUBLE;
    const char *name = NULL, *arm_cond = NULL, *x86_cond = NULL;
    bool swap = false;
    // The conditions are the ones that are false when either side is not a number
    switch (op) {
        case TOKEN_PLUS:          name = "add"; break;
        case TOKEN_MINUS:         name = "sub"; break;
        case TOKEN_MULTIPLY:      name = "mul"; break;
        case TOKEN_DIVIDE:        name = "div"; break;
        case TOKEN_EQUAL:         arm_cond = "eq"; x86_cond = "e"; break;
        case TOKEN_NOT_EQUAL:     arm_cond = "ne"; x86_cond = "ne"; break;
        case TOKEN_LESS:          arm_cond = "mi"; x86_cond = "a"; swap = true; break;
        case TOKEN_LESS_EQUAL:    arm_cond = "ls"; x86_cond = "ae"; swap = true; break;
        case TOKEN_GREATER:       arm_cond = "gt"; x86_cond = "a"; break;
        case TOKEN_GREATER_EQUAL: arm_cond = "ge"; x86_cond = "ae"; break;
        default:
            fail(node, "Operator %s cannot be used with a floating-point number", token_type_to_string(op));
            return int_type;
    }
    emit_to_vector(cg, true, left, result.base);
    emit_to_vector(cg, false, right, result.base);
    if (name) {
        if (IS_ARM(cg)) {
            codegen_emit(cg, wide ? "    f%s d0, d1, d0" : "    f%s s0, s1, s0", name);
            emit_move_bits(cg, false, result.base, false);
        } else {
            codegen_emit(cg, "    %s%s %%xmm0, %%xmm1", name, wide ? "sd" : "ss");
            codegen_emit(cg, wide ? "    movq %%xmm1, %%rax" : "    movd %%xmm1, %%eax");
        }
        return result;
    }
    if (IS_ARM(cg)) {
        codegen_emit(cg, wide ? "    fcmp d1, d0" : "    fcmp s1, s0");
        codegen_emit(cg, "    cset x0, %s", arm_cond);
        return int_type;
    }
    codegen_emit(cg, "    %s %%xmm%d, %%xmm%d", wide ? "ucomisd" : "ucomiss", swap, !swap);
    codegen_emit(cg, "    set%s %%al", x86_cond);
    if (op == TOKEN_EQUAL || op == TOKEN_NOT_EQUAL) {
        codegen_emit(cg, "    set%s %%cl", op == TOKEN_EQUAL ? "np" : "p");
        codegen_emit(cg, "    %s %%cl, %%al", op == TOKEN_EQUAL ? "andb" : "orb");
    }
    codegen_emit(cg, "    movzbl %%al, %%eax");
    return int_type;
}

/**
 * Pops the left operand after the right one was evaluated. If either of them is
 * a 64-bit integer on the SH-2, this also makes them the same size: both types
 * change to what the registers then have.
 */
static void pop_left(CodeGenerator *cg, TokenType op, CType *left, CType *right) {
    if (!is_wide(*left) && !is_wide(*right)) {
        pop_second(cg);
        return;
    }
    bool is_shift = op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT, is_address = is_pointer(*left) || is_pointer(*right);
    if (is_shift || is_address) {
        // Only the low half of a count or an offset matters
        if (is_wide(*right)) {
            codegen_emit(cg, "    mov r1,r0");
            *right = make_type(TYPE_LONG, 0);
        }
        if (is_wide(*left) && is_address) {
            codegen_emit(cg, "    add #4,r15");
            *left = make_type(TYPE_LONG, 0);
        }
        if (!is_wide(*left)) {
            pop_second(cg);
            return;
        }
    } else {
        CType common = make_type(common_type(left->base, right->base), 0);
        emit_convert(cg, *right, common);
        *right = common;
        if (!is_wide(*left)) {
            codegen_emit(cg, "    mov.l @r15+,r5");
            sh2_extend(cg, 4, 5, is_unsigned(cg, *left));
            *left = common;
            return;
        }
    }
    codegen_emit(cg, "    mov.l @r15+,r4");
    codegen_emit(cg, "    mov.l @r15+,r5");
}

/**
 * Applies an operator to left (x1 / rcx) and right (x0 / rax).
 * The result is in x0 / rax.
 */
static CType gen_operator(CodeGenerator *cg, ASTNode *node, TokenType op, CType left, CType right) {
    const CType int_type = make_type(TYPE_INT, 0);
    if (is_floating(left) || is_floating(right)) return gen_floating_operator(cg, node, op, left, right);
    bool left_ptr = is_pointer(left), right_ptr = is_pointer(right);
    CType result = int_type;
    bool is_shift = op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT;
    if (!left_ptr && !right_ptr) {
        // The result of a shift has the type of its left operand.
        result.base = is_shift ? promote(left.base) : common_type(left.base, right.base);
        if (result.base == TYPE_UNSIGNED_INT && !is_shift && !IS_SH2(cg)) {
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
        if (is_wide(left)) {
            sh2_wide_operator(cg, op, compare_unsigned);
        } else if (IS_SH2(cg)) {
            sh2_operator(cg, op, compare_unsigned);
        } else if (IS_ARM(cg)) {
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
            int size = step_size(node, left);
            if (size != pointee_size(right)) fail(node, "Subtracting pointers to different types");
            if (IS_SH2(cg)) {
                sh2_operator(cg, op, true);
                sh2_divide_exactly(cg, size);
                return make_type(TYPE_LONG, 0);
            }
            EMIT(cg, "sub x0, x1, x0", "subq %rax, %rcx");
            if (!IS_ARM(cg)) codegen_emit(cg, "    movq %%rcx, %%rax");
            if (size_shift(size) > 0) {
                codegen_emit(cg, IS_ARM(cg) ? "    asr x0, x0, #%d" : "    sarq $%d, %%rax",
                             size_shift(size));
            } else if (size > 1 && IS_ARM(cg)) {
                arm_load_const(cg, 9, size);
                codegen_emit(cg, "    sdiv x0, x0, x9");
            } else if (size > 1) {
                codegen_emit(cg, "    movl $%d, %%ecx", size);
                codegen_emit(cg, "    cqto");
                codegen_emit(cg, "    idivq %%rcx");
            }
            return make_type(TYPE_LONG, 0);
        }
        if ((op == TOKEN_PLUS || op == TOKEN_MINUS) && left_ptr && !right_ptr) {
            emit_scale(cg, step_size(node, left));
            if (IS_SH2(cg)) {
                sh2_operator(cg, op, true);
            } else if (op == TOKEN_PLUS) {
                EMIT(cg, "add x0, x1, x0", "addq %rcx, %rax");
            } else {
                EMIT(cg, "sub x0, x1, x0", "subq %rax, %rcx");
                if (!IS_ARM(cg)) codegen_emit(cg, "    movq %%rcx, %%rax");
            }
            return left;
        }
        if (op == TOKEN_PLUS && right_ptr && !left_ptr) {
            int size = step_size(node, right);
            if (IS_SH2(cg)) {
                sh2_multiply(cg, 1, size);
                sh2_operator(cg, op, true);
            } else if (IS_ARM(cg)) {
                arm_load_const(cg, 9, size);
                codegen_emit(cg, "    madd x0, x1, x9, x0");
            } else {
                codegen_emit(cg, "    imulq $%d, %%rcx, %%rcx", size);
                codegen_emit(cg, "    addq %%rcx, %%rax");
            }
            return right;
        }
        fail(node, "Operator %s cannot be used with a pointer", token_type_to_string(op));
        return int_type;
    }

    if (IS_SH2(cg)) {
        if (!(is_wide(result) ? sh2_wide_operator : sh2_operator)(cg, op, is_unsigned(cg, result))) {
            fail(node, "Unsupported operator %s", token_type_to_string(op));
        }
        return result;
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
        gen_condition(cg, i == 0 ? node->data.binary_expr.left : node->data.binary_expr.right);
        if (!is_and) {
            // For ||, stop on a non-zero operand: invert, then test for zero.
            if (IS_SH2(cg)) {
                codegen_emit(cg, "    tst r0,r0");
                codegen_emit(cg, "    movt r0");
            } else if (IS_ARM(cg)) {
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
    if (is_record(to) || is_record(from)) {
        if (!is_record(to) || !is_record(from) || to.record != from.record) {
            fail(node, "These struct or union types do not match");
        } else if (!to.record->complete) {
            fail(node, "'%s' is declared but its members are not", to.record->tag);
        }
        return;
    }
    bool zero = value && value->type == AST_NUMBER_LITERAL && value->data.number.value == 0;
    if (is_pointer(to) && !is_pointer(from) && !zero) {
        fail(node, "Cannot convert %s to a pointer", is_floating(from) ? "a floating-point number" : "an integer");
    } else if (!is_pointer(to) && is_pointer(from) && !is_bool(to)) {
        fail(node, "Cannot convert a pointer to %s", is_floating(to) ? "a floating-point number" : "an integer");
    }
}

/**
 * Applies a shift by a constant to a value, or an unsigned division by a power
 * of two, as on the SH-2 those are much slower for any other number. Returns
 * false if this is neither.
 */
static bool gen_by_constant(CodeGenerator *cg, TokenType op, CType left, ASTNode *right, CType *result) {
    bool is_shift = op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT;
    long value;
    DataType type;
    if (!IS_SH2(cg) || !(is_shift || op == TOKEN_DIVIDE || op == TOKEN_MODULO) || is_pointer(left) || is_floating(left) ||
        !const_value(cg, codegen_char_is_unsigned(cg->target), right, &value, &type)) return false;
    if (is_shift) {
        CType shifted = make_type(promote(left.base), 0);
        if (value < 0 || value >= 8 * scalar_size(shifted)) return false;
        (is_wide(shifted) ? sh2_wide_shift : sh2_shift)(cg, op, (int)value, is_unsigned(cg, shifted));
        *result = shifted;
        return true;
    }
    CType common = make_type(common_type(left.base, type), 0);
    int shift = value > 0 && value <= INT32_MAX ? size_shift((int)value) : -1;
    if (is_wide(common) || !is_unsigned(cg, common) || shift < 0) return false;
    if (op == TOKEN_DIVIDE) {
        sh2_shift(cg, TOKEN_RIGHT_SHIFT, shift, true);
    } else {
        sh2_const(cg, 1, value - 1);
        codegen_emit(cg, "    and r1,r0");
    }
    *result = common;
    return true;
}

static CType gen_assignment(CodeGenerator *cg, ASTNode *node) {
    ASTNode *target = node->data.assignment.target;
    ASTNode *value = node->data.assignment.value;
    TokenType op = node->data.assignment.op;

    CType type = gen_address(cg, target);
    if (type.array || is_function(type)) {
        fail(node, "Cannot assign to %s", type.array ? "an array" : "a function");
        return decay(type);
    }
    if (!is_supported(type)) fail(node, "The type of this member is not supported");
    push(cg);

    if (is_record(type)) {
        CType from = make_type(TYPE_INT, 0);
        if (op == TOKEN_UNKNOWN) from = gen_object(cg, value);
        check_assignable(node, type, from, value);
        pop_second(cg);
        type.unaligned |= from.unaligned;
        emit_copy(cg, type);
        return type;
    }

    if (op == TOKEN_UNKNOWN) {
        gen_converted(cg, node, value, type);
        pop_target(cg, type);
        emit_store(cg, type);
        return type;
    }

    // Compound assignment, ++ and --: the address is evaluated only once.
    emit_load(cg, type);
    CType result;
    if (gen_by_constant(cg, op, type, value, &result)) {
        emit_convert(cg, result, type);
        pop_target(cg, type);
        emit_store(cg, type);
        return type;
    }
    if (IS_SH2(cg) && node->data.assignment.is_postfix) push_value(cg, type);       // the old value
    push_value(cg, type);
    CType left = type, right = gen_value(cg, value);
    pop_left(cg, op, &left, &right);
    if (node->data.assignment.is_postfix && !IS_SH2(cg)) {
        // Keep the old value in the slot above the address.
        if (IS_ARM(cg)) codegen_emit(cg, "    str x1, [sp, #8]");
        else codegen_emit(cg, "    movq %%rcx, 8(%%rsp)");
    }
    result = gen_operator(cg, node, op, left, right);
    if (is_pointer(type) != is_pointer(result)) fail(node, "Invalid compound assignment");
    emit_convert(cg, result, type);
    if (node->data.assignment.is_postfix) {
        if (is_wide(type)) {
            codegen_emit(cg, "    mov.l @r15+,r4");
            codegen_emit(cg, "    mov.l @r15+,r5");
        } else if (IS_SH2(cg)) codegen_emit(cg, "    mov.l @r15+,r2");
        else EMIT(cg, "ldr x2, [sp, #8]", "movq 8(%rsp), %rdx");
    }
    pop_target(cg, type);
    emit_store(cg, type);
    if (node->data.assignment.is_postfix) {
        if (is_wide(type)) {
            codegen_emit(cg, "    mov r4,r0");
            codegen_emit(cg, "    mov r5,r1");
        } else if (IS_SH2(cg)) codegen_emit(cg, "    mov r2,r0");
        else EMIT(cg, "mov x0, x2", "movq %rdx, %rax");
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
    return node_type(param, param->data.parameter.param_type);
}

/** True if a packed struct at this offset has a member that is not on its natural boundary. */
static bool has_unaligned_member(CType type, long offset) {
    if (type.array) {
        CType element = element_type(type);
        for (int i = 0; i < (type.array > 0 ? type.array : 1); i++) {
            if (has_unaligned_member(element, offset + i * object_size(element))) return true;
        }
        return false;
    }
    if (offset % type_align(type)) return true;
    for (int i = 0; is_record(type) && i < type.record->field_count; i++) {
        RecordField *field = &type.record->fields[i];
        if (has_unaligned_member(field_type(field), offset + field->offset)) return true;
    }
    return false;
}

/** Part of a value that has a register of its own. */
typedef struct {
    bool is_vector;
    int at, size;       // which bytes of the value it holds
    int reg;
} Piece;

/**
 * Finds the one floating-point type that all of a type's members have. Returns
 * how many there are, 0 for an empty type, or -1 if they differ or are others.
 */
static int count_same_floating(CType type, DataType *base) {
    if (type.array) {
        int each = count_same_floating(element_type(type), base);
        return type.array < 0 ? 0 : each < 0 ? -1 : each && type.array > 4 ? 5 : each * type.array;
    }
    if (is_floating(type)) {
        if (*base != TYPE_UNKNOWN && *base != type.base) return -1;
        *base = type.base;
        return 1;
    }
    if (!is_record(type)) return -1;
    int count = 0;
    for (int i = 0; i < type.record->field_count; i++) {
        int more = count_same_floating(field_type(&type.record->fields[i]), base);
        if (more < 0) return -1;
        count = !type.record->is_union ? count + more : more > count ? more : count;
    }
    return count;
}

/** Marks which of the two halves of a small struct hold anything but floating-point numbers. */
static void find_integers(CType type, long offset, bool *is_integer) {
    if (type.array) {
        CType element = element_type(type);
        for (int i = 0; i < type.array; i++) find_integers(element, offset + i * object_size(element), is_integer);
    } else if (is_record(type)) {
        for (int i = 0; i < type.record->field_count; i++) {
            RecordField *field = &type.record->fields[i];
            find_integers(field_type(field), offset + field->offset, is_integer);
        }
    } else if (!is_floating(type)) {
        is_integer[offset / 8] = true;
    }
}

/** Splits a value into the registers that hold it. Returns how many, or -1 if it has to be in memory. */
static int split_value(CodeGenerator *cg, CType type, Piece *pieces) {
    int size = scalar_size(type);
    if (!is_record(type)) {
        pieces[0] = (Piece){is_floating(type), 0, size, 0};
        return 1;
    }
    if (IS_ARM(cg)) {
        DataType base = TYPE_UNKNOWN;
        int count = count_same_floating(type, &base);
        if (count >= 1 && count <= 4 && size == count * data_type_size(base)) {
            for (int i = 0; i < count; i++) {
                pieces[i] = (Piece){true, i * data_type_size(base), data_type_size(base), 0};
            }
            return count;
        }
    }
    if (size > 16 || (!IS_ARM(cg) && has_unaligned_member(type, 0))) return -1;
    bool is_integer[2] = {IS_ARM(cg), IS_ARM(cg)};
    if (!IS_ARM(cg)) find_integers(type, 0, is_integer);
    int count = (size + 7) / 8;
    for (int i = 0; i < count; i++) pieces[i] = (Piece){!is_integer[i], i * 8, 8, 0};
    return count;
}

/** Structs that don't fit in registers are returned through a pointer. */
static bool is_returned_in_memory(CodeGenerator *cg, CType type) {
    Piece pieces[4];
    return is_record(type) && split_value(cg, type, pieces) < 0;
}

/** Moves a piece of a value between its argument or result register and memory. */
static void emit_piece(CodeGenerator *cg, Piece piece, bool is_result, bool load, const char *arm_base,
                       const char *x86_base, int offset) {
    static const char *arguments[] = {"di", "si", "dx", "cx", "8", "9"}, *results[] = {"ax", "dx"};
    char reg[8];
    offset += piece.at;
    if (IS_ARM(cg)) {
        const char *suffix = piece.size == 1 ? "b" : piece.size == 2 ? "h" : "";
        char kind = piece.is_vector ? (piece.size == 8 ? 'd' : 's') : (piece.size == 8 ? 'x' : 'w');
        codegen_emit(cg, "    %s%s %c%d, [%s, #%d]", load ? "ldr" : "str", suffix, kind, piece.reg, arm_base, offset);
        return;
    }
    const char *op = piece.size == 1 ? "movb" : piece.size == 2 ? "movw" : piece.size == 4 ? "movl" : "movq";
    if (piece.is_vector) {
        op = piece.size == 8 ? "movq" : "movd";
        snprintf(reg, sizeof(reg), "xmm%d", piece.reg);
    } else {
        const char *name = (is_result ? results : arguments)[piece.reg];
        bool numbered = isdigit((unsigned char)*name), indexed = name[1] == 'i';
        if (numbered) {
            snprintf(reg, sizeof(reg), "r%s%s", name, piece.size == 1 ? "b" : piece.size == 2 ? "w" : piece.size == 4 ? "d" : "");
        } else if (piece.size == 1) {
            snprintf(reg, sizeof(reg), indexed ? "%sl" : "%.1sl", name);
        } else {
            snprintf(reg, sizeof(reg), "%s%s", piece.size == 8 ? "r" : piece.size == 4 ? "e" : "", name);
        }
    }
    if (load) codegen_emit(cg, "    %s %d(%s), %%%s", op, offset, x86_base, reg);
    else codegen_emit(cg, "    %s %%%s, %d(%s)", op, reg, offset, x86_base);
}

/** Numbers the registers that return a value. */
static void number_results(Piece *pieces, int count) {
    int integers = 0, vectors = 0;
    for (int i = 0; i < count; i++) pieces[i].reg = pieces[i].is_vector ? vectors++ : integers++;
}

/** Where the calling convention puts an argument. */
typedef struct {
    int count;          // the registers it uses, or -1 when it is on the stack
    Piece pieces[4];
    int offset;         // on the stack, from the start of the arguments
    bool by_address;    // a pointer to a copy is passed in its place
} ArgPlace;

/** How many argument registers of each kind are taken. */
typedef struct {
    int integers, vectors;
} ArgRegisters;

/**
 * Places the arguments of a call. `named` of them are not part of "...". The
 * registers in `used` are taken; this adds the ones the arguments use. Returns
 * the stack space needed.
 */
static int place_arguments(CodeGenerator *cg, ASTNode *node, CType *types, int count, int named,
                           ArgRegisters *used, ArgPlace *places) {
    int max_integers = IS_ARM(cg) ? 8 : 6, cursor = 0;
    for (int i = 0; i < count; i++) {
        CType type = types[i];
        ArgPlace *place = &places[i];
        // Apple's arm64 ABI passes every variadic argument on the stack.
        bool stack_only = IS_ARM(cg) && IS_MACOS(cg) && i >= named;
        *place = (ArgPlace){0};
        if (is_record(type) && type.record->align > 8) {
            fail(node, "Passing a struct aligned to more than 8 bytes is not supported");
        }
        int pieces = split_value(cg, type, place->pieces), integers = 0, vectors = 0;
        if (pieces < 0 && IS_ARM(cg)) {
            place->by_address = true;
            type = make_type(TYPE_VOID, 1);
            pieces = split_value(cg, type, place->pieces);
        }
        for (int j = 0; j < pieces; j++) {
            if (place->pieces[j].is_vector) place->pieces[j].reg = used->vectors + vectors++;
            else place->pieces[j].reg = used->integers + integers++;
        }
        if (pieces >= 0 && !stack_only && used->integers + integers <= max_integers && used->vectors + vectors <= 8) {
            place->count = pieces;
            used->integers += integers;
            used->vectors += vectors;
            continue;
        }
        place->count = -1;
        if (!is_record(type)) {
            place->offset = stack_arg_offset(cg, type, i >= named, &cursor);
        } else {
            // Apple's arm64 ABI leaves no gaps between structs of floats
            int slot = IS_ARM(cg) && IS_MACOS(cg) && i < named && vectors ? place->pieces[0].size : 8;
            cursor = (cursor + slot - 1) / slot * slot;
            place->offset = cursor;
            cursor += (scalar_size(type) + slot - 1) / slot * slot;
        }
        if (IS_ARM(cg) && !stack_only) {        // nothing after it uses them
            if (vectors) used->vectors = 8;
            else used->integers = max_integers;
        }
    }
    return (cursor + 7) & ~7;
}

/** Leaves the address of a va_list's contents in x0 / rax. */
static bool gen_va_list(CodeGenerator *cg, ASTNode *node, ASTNode *list) {
    bool is_plain = IS_SH2(cg) || (IS_ARM(cg) && IS_MACOS(cg));
    CType type;
    if (IS_ARM(cg) || IS_SH2(cg)) {
        type = gen_address(cg, list);
        if (!is_plain && is_pointer(type)) {        // a pointer to one works as well
            emit_load(cg, type);
            type.ptr--;
        }
    } else {
        type = gen_value(cg, list);     // an array of one, so its address
        if (is_pointer(type)) type.ptr--;
    }
    bool valid = is_plain ? type.base == TYPE_CHAR && type.ptr == 1 && !type.array :
                 is_record(type) && type.record->field_count &&
                 strcmp(type.record->fields[0].name ? type.record->fields[0].name : "",
                        IS_ARM(cg) ? "__stack" : "gp_offset") == 0;
    if (!valid) fail(node, "A va_list is needed here");
    return valid;
}

/** va_start(list, last): points the list at the first argument after the named ones. */
static void gen_va_start(CodeGenerator *cg, ASTNode *node, ASTNode *list) {
    HostState *hs = cg->host;
    if (!hs->is_variadic) {
        fail(node, "va_start can only be used in a function that takes \"...\"");
        return;
    }
    if (!gen_va_list(cg, node, list)) return;
    if (IS_SH2(cg)) {
        sh2_frame_address(cg, 3, -(SH2_FRAME_LINKS + hs->named_stack));
        codegen_emit(cg, "    mov.l r3,@r0");
        return;
    }
    int stack = 16 + hs->named_stack;       // above the saved frame pointer and return address
    if (!IS_ARM(cg)) {
        codegen_emit(cg, "    movl $%d, (%%rax)", hs->named_registers * 8);
        codegen_emit(cg, "    movl $%d, 4(%%rax)", 48 + hs->named_vectors * 16);
        codegen_emit(cg, "    leaq %d(%%rbp), %%rcx", stack);
        codegen_emit(cg, "    movq %%rcx, 8(%%rax)");
        emit_local_address_in(cg, hs->saved_registers, 0, "%rcx");
        codegen_emit(cg, "    movq %%rcx, 16(%%rax)");
        return;
    }
    arm_load_const(cg, 9, stack);
    codegen_emit(cg, "    add x9, x29, x9");
    codegen_emit(cg, "    str x9, [x0]");
    if (IS_MACOS(cg)) return;
    emit_local_address_in(cg, hs->saved_registers, 9, "");
    codegen_emit(cg, "    add x9, x9, #64");
    codegen_emit(cg, "    str x9, [x0, #8]");       // the end of the integer registers
    codegen_emit(cg, "    add x9, x9, #128");
    codegen_emit(cg, "    str x9, [x0, #16]");      // the end of the vector registers
    codegen_emit(cg, "    mov w9, #%d", -8 * (8 - hs->named_registers));
    codegen_emit(cg, "    str w9, [x0, #24]");
    codegen_emit(cg, "    mov w9, #%d", -16 * (8 - hs->named_vectors));
    codegen_emit(cg, "    str w9, [x0, #28]");
}

static void gen_va_copy(CodeGenerator *cg, ASTNode *node, ASTNode *to, ASTNode *from) {
    if (!gen_va_list(cg, node, to)) return;
    push(cg);
    if (!gen_va_list(cg, node, from)) return;
    pop_second(cg);
    if (IS_SH2(cg)) {
        codegen_emit(cg, "    mov.l @r0,r0");
        codegen_emit(cg, "    mov.l r0,@r1");
        return;
    }
    int size = !IS_ARM(cg) ? 24 : IS_MACOS(cg) ? 8 : 32;
    for (int at = 0; at < size; at += 8) {
        codegen_emit(cg, IS_ARM(cg) ? "    ldr x9, [x0, #%d]" : "    movq %d(%%rax), %%rdx", at);
        codegen_emit(cg, IS_ARM(cg) ? "    str x9, [x1, #%d]" : "    movq %%rdx, %d(%%rcx)", at);
    }
}

/** va_arg(list, type): takes the next argument from the list. */
static CType gen_va_arg(CodeGenerator *cg, ASTNode *node) {
    CType type = node_type(node, node->data.cast_expr.target_type);
    if (!is_supported(type) || is_void(type) || (is_record(type) && !type.record->complete) ||
        type_align(type) > pointer_size()) {
        fail(node, "va_arg does not support this type");
        return make_type(TYPE_INT, 0);
    }
    if (is_floating(type) && type.base == TYPE_FLOAT) {
        fail(node, "A float is passed as a double, so va_arg needs double here");
        return make_type(TYPE_INT, 0);
    }
    if (!is_record(type) && scalar_size(type) < 4) {
        fail(node, "An argument this small is passed as an int, so va_arg needs int here");
        return make_type(TYPE_INT, 0);
    }
    if (!gen_va_list(cg, node, node->data.cast_expr.operand)) return type;
    if (IS_SH2(cg)) {
        int size = scalar_size(type);
        codegen_emit(cg, "    mov.l @r0,r1");
        codegen_emit(cg, "    mov r1,r7");
        sh2_add(cg, 7, (size + 3) / 4 * 4);
        codegen_emit(cg, "    mov.l r7,@r0");
        codegen_emit(cg, "    mov r1,r0");
        if (size < 4) sh2_add(cg, 0, 4 - size);     // a small struct is at the end of its word
        if (!is_record(type)) emit_load(cg, type);
        return type;
    }

    Piece pieces[4];
    int count = split_value(cg, type, pieces), vectors = 0;
    for (int i = 0; i < count; i++) vectors += pieces[i].is_vector;
    bool by_address = count < 0 && IS_ARM(cg), on_stack = count < 0 && !IS_ARM(cg);
    int slot = by_address ? 8 : (scalar_size(type) + 7) & ~7;
    int stack = new_label(cg), done = new_label(cg), joined = 0;
    if (vectors && !(IS_ARM(cg) && IS_MACOS(cg))) {
        // Its registers were not saved next to each other, so join them here
        joined = add_local(cg, "", (CType){TYPE_LONG, 0, 4, NULL, false}, 8)->offset;
    }
    if (!IS_ARM(cg)) {
        if (vectors) {
            int integers = count - vectors;
            if (integers) {
                codegen_emit(cg, "    cmpl $%d, (%%rax)", 48 - 8 * integers);
                codegen_emit(cg, "    ja %s%d", label_prefix(cg), stack);
            }
            codegen_emit(cg, "    cmpl $%d, 4(%%rax)", 176 - 16 * vectors);
            codegen_emit(cg, "    ja %s%d", label_prefix(cg), stack);
            for (int i = 0; i < count; i++) {
                int field = pieces[i].is_vector ? 4 : 0;
                codegen_emit(cg, "    movl %d(%%rax), %%ecx", field);
                codegen_emit(cg, "    addq 16(%%rax), %%rcx");
                codegen_emit(cg, "    movq (%%rcx), %%rdx");
                codegen_emit(cg, "    movq %%rdx, -%d(%%rbp)", joined - pieces[i].at);
                codegen_emit(cg, "    addl $%d, %d(%%rax)", pieces[i].is_vector ? 16 : 8, field);
            }
            emit_local_address_in(cg, joined, 0, "%rcx");
            emit_jump(cg, done);
            emit_label(cg, stack);
        } else if (!on_stack) {
            codegen_emit(cg, "    movl (%%rax), %%ecx");
            codegen_emit(cg, "    cmpl $%d, %%ecx", 48 - slot);
            codegen_emit(cg, "    ja %s%d", label_prefix(cg), stack);
            codegen_emit(cg, "    addl $%d, (%%rax)", slot);
            codegen_emit(cg, "    addq 16(%%rax), %%rcx");
            emit_jump(cg, done);
            emit_label(cg, stack);
        }
        codegen_emit(cg, "    movq 8(%%rax), %%rcx");
        codegen_emit(cg, "    addq $%d, 8(%%rax)", slot);
        emit_label(cg, done);
        codegen_emit(cg, "    movq %%rcx, %%rax");
    } else {
        if (joined) {
            codegen_emit(cg, "    ldrsw x9, [x0, #28]");
            codegen_emit(cg, "    tbz x9, #63, %s%d", label_prefix(cg), stack);
            codegen_emit(cg, "    add w10, w9, #%d", 16 * vectors);
            codegen_emit(cg, "    str w10, [x0, #28]");
            codegen_emit(cg, "    cmp w10, #0");
            codegen_emit(cg, "    b.gt %s%d", label_prefix(cg), stack);
            codegen_emit(cg, "    ldr x10, [x0, #16]");
            codegen_emit(cg, "    add x10, x10, x9");
            emit_local_address(cg, joined);
            for (int i = 0; i < count; i++) {
                char w = pieces[i].size == 8 ? 'x' : 'w';
                codegen_emit(cg, "    ldr %c9, [x10, #%d]", w, 16 * i);
                codegen_emit(cg, "    str %c9, [x0, #%d]", w, pieces[i].at);
            }
            emit_jump(cg, done);
            emit_label(cg, stack);
        } else if (!IS_MACOS(cg)) {
            // The offset is negative while there are registers left
            codegen_emit(cg, "    ldrsw x9, [x0, #24]");
            codegen_emit(cg, "    tbz x9, #63, %s%d", label_prefix(cg), stack);
            codegen_emit(cg, "    add w10, w9, #%d", slot);
            codegen_emit(cg, "    str w10, [x0, #24]");
            codegen_emit(cg, "    cmp w10, #0");
            codegen_emit(cg, "    b.gt %s%d", label_prefix(cg), stack);
            codegen_emit(cg, "    ldr x10, [x0, #8]");
            codegen_emit(cg, "    add x0, x10, x9");
            emit_jump(cg, done);
            emit_label(cg, stack);
        }
        codegen_emit(cg, "    ldr x9, [x0]");
        arm_load_const(cg, 10, slot);
        codegen_emit(cg, "    add x10, x9, x10");
        codegen_emit(cg, "    str x10, [x0]");
        codegen_emit(cg, "    mov x0, x9");
        emit_label(cg, done);
        if (by_address) codegen_emit(cg, "    ldr x0, [x0]");
    }
    if (!is_record(type)) emit_load(cg, type);
    return type;
}

/** The atomic operations on a number or pointer. They are all made as strict as possible. */
static CType gen_atomic(CodeGenerator *cg, ASTNode *node, const char *operation) {
    const CType fallback = make_type(TYPE_INT, 0);
    ASTNode **args = node->data.call_expr.arguments;
    bool loads = strcmp(operation, "load_n") == 0, stores = strcmp(operation, "store_n") == 0;
    bool adds = strcmp(operation, "fetch_add") == 0, subtracts = strcmp(operation, "fetch_sub") == 0;
    const char *name = node->data.call_expr.function_name;
    int count = loads ? 2 : 3;
    long order;
    DataType order_type;
    if (node->data.call_expr.argument_count != count) {
        fail(node, "'%s' takes %d arguments", name, count);
        return fallback;
    }
    if (!const_value(cg, codegen_char_is_unsigned(cg->target), args[count - 1], &order, &order_type)) {
        fail(node, "The last argument of '%s' must be a constant", name);
    }

    CType type = gen_value(cg, args[0]);
    if (!is_pointer(type)) {
        fail(node, "'%s' needs a pointer", name);
        return fallback;
    }
    type = pointed_type(type);
    if (is_record(type) || is_function(type) || type.array || is_void(type) || !is_supported(type) ||
        type.unaligned || is_floating(type) || (is_pointer(type) && (adds || subtracts))) {
        fail(node, "'%s' does not support this type", name);
        return fallback;
    }
    if (IS_SH2(cg)) {
        fail(node, "'%s' is not supported when generating sh2 code", name);
        return fallback;
    }
    int size = scalar_size(type);
    const char *suffix = size == 1 ? "b" : size == 2 ? "h" : "", *w = size == 8 ? "x" : "w";
    const char *x86 = size == 1 ? "b %al" : size == 2 ? "w %ax" : size == 4 ? "l %eax" : "q %rax";
    if (loads) {
        if (IS_ARM(cg)) {
            codegen_emit(cg, "    ldar%s %s0, [x0]", suffix, w);
            emit_narrow(cg, type);
        } else {
            emit_load(cg, type);
        }
        return type;
    }

    push(cg);
    gen_converted(cg, node, args[1], type);
    pop_second(cg);
    if (!IS_ARM(cg)) {
        if (subtracts) codegen_emit(cg, "    negq %%rax");
        codegen_emit(cg, "    %s%s, (%%rcx)", adds || subtracts ? "lock xadd" : "xchg", x86);
    } else if (stores) {
        codegen_emit(cg, "    stlr%s %s0, [x1]", suffix, w);
    } else {
        int again = new_label(cg);
        emit_label(cg, again);
        codegen_emit(cg, "    ldaxr%s %s9, [x1]", suffix, w);
        if (adds || subtracts) codegen_emit(cg, "    %s x10, x9, x0", adds ? "add" : "sub");
        else codegen_emit(cg, "    mov x10, x0");
        codegen_emit(cg, "    stlxr%s w11, %s10, [x1]", suffix, w);
        codegen_emit(cg, "    cbnz w11, %s%d", label_prefix(cg), again);
        codegen_emit(cg, "    mov x0, x9");
    }
    if (stores) return make_type(TYPE_VOID, 0);
    emit_narrow(cg, type);
    return type;
}

/** __builtin_bswap16, ctz and the others on r0, or r0 and r1, by their place in the table below. */
static void gen_sh2_bits(CodeGenerator *cg, int which) {
    bool wide = which % 3 == 2;
    if (which == 2) {
        for (int i = 0; i < 2; i++) {
            codegen_emit(cg, "    swap.b r%d,r%d", i, i);
            codegen_emit(cg, "    swap.w r%d,r%d", i, i);
            codegen_emit(cg, "    swap.b r%d,r%d", i, i);
        }
        codegen_emit(cg, "    mov r0,r2");
        codegen_emit(cg, "    mov r1,r0");
        codegen_emit(cg, "    mov r2,r1");
        return;
    }
    if (which < 3) {
        codegen_emit(cg, "    swap.b r0,r0");
        if (which) {
            codegen_emit(cg, "    swap.w r0,r0");
            codegen_emit(cg, "    swap.b r0,r0");
        } else {
            codegen_emit(cg, "    extu.w r0,r0");
        }
        return;
    }
    // Shift until a 1 comes out; like the other CPUs' it is undefined for 0
    int loop = new_label(cg);
    if (wide) codegen_emit(cg, "    mov r0,r2");
    else codegen_emit(cg, "    mov r0,r1");
    sh2_const(cg, 0, -1);
    emit_label(cg, loop);
    if (wide) codegen_emit(cg, which < 6 ? "    shlr r2" : "    shll r1");
    if (wide) codegen_emit(cg, which < 6 ? "    rotcr r1" : "    rotcl r2");
    else codegen_emit(cg, which < 6 ? "    shlr r1" : "    shll r1");
    codegen_emit(cg, "    add #1,r0");
    codegen_emit(cg, "\001if 0 %d", loop);
}

/**
 * Generates a call to something that is part of the compiler. Returns false if
 * the name is not one of those.
 */
static bool gen_builtin(CodeGenerator *cg, ASTNode *node, CType *result) {
    const char *name = node->data.call_expr.function_name;
    int count = node->data.call_expr.argument_count;
    ASTNode **args = node->data.call_expr.arguments;
    *result = make_type(TYPE_VOID, 0);

    // System headers are skipped, so <stdarg.h>'s names have to work by themselves
    const char *list = strncmp(name, "__builtin_va_", 13) == 0 ? name + 10 : name;
    int lists = strcmp(list, "va_start") == 0 || strcmp(list, "va_copy") == 0 ? 2 : strcmp(list, "va_end") == 0 ? 1 : 0;
    if (lists) {
        if (count != lists) fail(node, "'%s' takes %d argument%s", name, lists, lists == 1 ? "" : "s");
        else if (strcmp(list, "va_start") == 0) gen_va_start(cg, node, args[0]);
        else if (strcmp(list, "va_copy") == 0) gen_va_copy(cg, node, args[0], args[1]);
        else gen_va_list(cg, node, args[0]);
        return true;
    }
    if (strcmp(name, "__sync_synchronize") == 0) {
        if (!IS_SH2(cg)) EMIT(cg, "dmb ish", "mfence");     // which keeps memory in order by itself
        return true;
    }
    static const char *atomics[] = {"load_n", "store_n", "exchange_n", "fetch_add", "fetch_sub"};
    for (int i = 0; i < 5; i++) {
        if (strncmp(name, "__atomic_", 9) == 0 && strcmp(name + 9, atomics[i]) == 0) {
            *result = gen_atomic(cg, node, name + 9);
            return true;
        }
    }

    static const struct { const char *name; DataType type; } counts[] = {
        {"__builtin_bswap16", TYPE_UNSIGNED_SHORT}, {"__builtin_bswap32", TYPE_UNSIGNED_INT},
        {"__builtin_bswap64", TYPE_UNSIGNED_LONG},
        {"__builtin_ctz", TYPE_UNSIGNED_INT}, {"__builtin_ctzl", TYPE_UNSIGNED_LONG},
        {"__builtin_ctzll", TYPE_UNSIGNED_LONG},
        {"__builtin_clz", TYPE_UNSIGNED_INT}, {"__builtin_clzl", TYPE_UNSIGNED_LONG},
        {"__builtin_clzll", TYPE_UNSIGNED_LONG},
    };
    for (int i = 0; i < 9; i++) {
        if (strcmp(name, counts[i].name) != 0) continue;
        CType type = make_type(IS_SH2(cg) && i % 3 == 2 ? TYPE_UNSIGNED_LONG_LONG : counts[i].type, 0);
        *result = i < 3 ? type : make_type(TYPE_INT, 0);
        if (count != 1) {
            fail(node, "'%s' takes 1 argument", name);
            return true;
        }
        gen_converted(cg, node, args[0], type);
        bool wide = scalar_size(type) == 8;
        if (IS_SH2(cg)) {
            gen_sh2_bits(cg, i);
        } else if (i == 0) EMIT(cg, "rev16 w0, w0", "rolw $8, %ax");
        else if (i == 2) EMIT(cg, "rev x0, x0", "bswapq %rax");
        else if (i < 3) EMIT(cg, "rev w0, w0", "bswapl %eax");
        else if (IS_ARM(cg)) {
            if (i < 6) codegen_emit(cg, wide ? "    rbit x0, x0" : "    rbit w0, w0");
            codegen_emit(cg, wide ? "    clz x0, x0" : "    clz w0, w0");
        } else {
            codegen_emit(cg, i < 6 ? "    bsfq %%rax, %%rax" : "    bsrq %%rax, %%rax");
            if (i >= 6) codegen_emit(cg, "    xorl $%d, %%eax", wide ? 63 : 31);
        }
        return true;
    }

    // No library has the others
    if (strncmp(name, "__builtin_", 10) == 0 || strncmp(name, "__atomic_", 9) == 0 ||
        strncmp(name, "__sync_", 7) == 0) {
        fail(node, "'%s' is not supported", name);
        *result = make_type(TYPE_INT, 0);
        return true;
    }
    return false;
}

/**
 * Whether GCC for the SH-2 keeps a type in registers, as if it were a number:
 * 2 if so, 1 if only its alignment prevents that, or 0, which also goes for
 * whatever contains it.
 */
static int sh2_register_kind(CType type) {
    if (!type.array && !is_record(type)) return 2;
    long size = object_size(type);
    int align = type_align(type);
    if (type.array) {
        if (!sh2_register_kind(element_type(type))) return 0;
    } else {
        for (int i = 0; i < type.record->field_count; i++) {
            if (!sh2_register_kind(field_type(&type.record->fields[i]))) return 0;
        }
    }
    if (size != 1 && size != 2 && size != 4 && size != 8) return 0;
    return align < 4 && align < size ? 1 : 2;
}

/**
 * Finishes a call for the SH-2, with the arguments and before them the address
 * to call (if `name` is NULL) in temporaries. The arguments form one row of
 * 4-byte words; the first four go in r4 to r7 and the others on the stack. Less
 * than a word is at its end. r2 has the address for a struct that is returned
 * in memory.
 */
static void gen_sh2_call(CodeGenerator *cg, ASTNode *node, const char *name, CType *types, int count, CType result) {
    int words = 0, copies = 0, result_slot = 0;
    for (int i = 0; i < count; i++) {
        int size = (scalar_size(types[i]) + 3) / 4;
        if (is_record(types[i])) {
            copies += size;
            if (type_align(types[i]) > 4) fail(node, "Passing a struct aligned to more than 4 bytes is not supported");
        }
        words += size;
    }
    if (is_record(result)) result_slot = add_local(cg, "", result, 4)->offset;
    int temporaries[MAX_CALL_ARGS], below = 0;      // the last argument is the lowest on the stack
    for (int i = count - 1; i >= 0; i--) {
        temporaries[i] = below;
        below += is_wide(types[i]) ? 8 : 4;
    }
    int stack = words > 4 ? 4 * (words - 4) : 0, area = stack + 4 * copies;
    if (area > 16384) {
        fail(node, "The arguments of this call are too large");
        return;
    }
#define TEMP_OFFSET(i) (area + temporaries[i])
    sh2_reserve_stack(cg, area);
    for (int i = 0, at = stack; i < count; i++) {
        if (!is_record(types[i])) continue;
        int size = scalar_size(types[i]);
        sh2_stack_load(cg, 0, TEMP_OFFSET(i));
        sh2_stack_address(cg, 1, size < 4 ? at + 4 - size : at);
        emit_copy(cg, types[i]);
        at += (size + 3) / 4 * 4;
    }
    // The stack first, as that needs r0
    for (int in_registers = 0; in_registers < 2; in_registers++) {
        for (int i = 0, word = 0, copy = stack; i < count; i++) {
            int from = is_record(types[i]) ? copy : TEMP_OFFSET(i), size = (scalar_size(types[i]) + 3) / 4;
            for (int j = 0; j < size; j++, word++) {
                if (in_registers != (word < 4)) continue;
                sh2_stack_load(cg, in_registers ? 4 + word : 0, from + 4 * j);
                if (!in_registers) sh2_stack_store(cg, 0, 4 * (word - 4));
            }
            if (is_record(types[i])) copy += 4 * size;
        }
    }
    bool in_memory = is_record(result) && sh2_register_kind(result) < 2;
    if (in_memory) sh2_frame_address(cg, 2, result_slot);
    if (name) sh2_symbol(cg, 3, sym_prefix(cg), name);
    else sh2_stack_load(cg, 3, area + below);
#undef TEMP_OFFSET
    codegen_emit(cg, "\001call");
    sh2_reserve_stack(cg, -(area + below + (name ? 0 : 4)));

    if (!is_record(result)) {
        emit_narrow(cg, result);
        return;
    }
    if (!in_memory) {
        int size = scalar_size(result);
        sh2_frame_address(cg, 3, result_slot);
        codegen_emit(cg, "    mov.%c r0,@r3", size == 1 ? 'b' : size == 2 ? 'w' : 'l');
        if (size == 8) codegen_emit(cg, "    mov.l r1,@(4,r3)");
    }
    emit_local_address(cg, result_slot);
}

static CType gen_call(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const char *name = node->data.call_expr.function_name;
    int count = node->data.call_expr.argument_count;
    ASTNode **args = node->data.call_expr.arguments;
    CType result = make_type(TYPE_INT, 0);

    // A variable or an expression that points to the function
    ASTNode variable = {0};
    ASTNode *callee = node->data.call_expr.callee;
    if (!callee && (find_variable(hs->locals, hs->local_count, name) ||
                    find_variable(hs->globals, hs->global_count, name))) {
        variable.type = AST_IDENTIFIER;
        variable.line = node->line;
        variable.column = node->column;
        variable.data.identifier.name = node->data.call_expr.function_name;
        callee = &variable;
    }
    if (callee && !*name) name = "function pointer";

    if (count > MAX_CALL_ARGS) {
        fail(node, "Too many arguments in call to '%s'", name);
        return result;
    }

    RecordType *signature = NULL;
    if (callee) {
        CType type = gen_value(cg, callee);
        if (is_pointer(type)) type.ptr--;
        if (!is_function(type)) {
            fail(node, "This is not a function or a pointer to one, so it cannot be called");
            return result;
        }
        signature = type.record;
        push(cg);
    }
    ASTNode *func = callee ? NULL : find_function(hs, name);
    if (!func && !callee && gen_builtin(cg, node, &result)) return result;
    result = make_type(TYPE_INT, 0);
    if (func) {
        func->is_used = true;
        signature = func->signature;
    }
    int named = count;          // arguments that are not part of "..."
    bool variadic = false, known = true;
    DataType library_type = TYPE_UNKNOWN;       // what a library function without a prototype takes
    if (signature) {
        int params = signature->param_count;
        variadic = signature->is_variadic;
        result = from_spec(signature->inner);
        if (!is_supported(result) || (is_record(result) && !result.record->complete)) {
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
        else if (type == TYPE_LONG_LONG && !IS_SH2(cg)) result = make_type(TYPE_LONG, 0);
        else result = make_type(type, 0);
        if (IS_SH2(cg) && !is_supported(result)) {
            fail(node, "The return type of '%s' is not supported when generating sh2 code", name);
            return make_type(TYPE_INT, 0);
        }
        // The ones from <math.h> take what they return, and the others no floating-point numbers
        bool reads_text = strcmp(name, "atof") == 0 || strncmp(name, "strto", 5) == 0;
        library_type = is_floating(result) && !reads_text ? result.base : TYPE_LONG;
    } else {
        known = false;
        if (warn_once(hs, name)) {
            fprintf(stderr, "Warning: '%s' is not declared; assuming it returns int\n", name);
        }
    }

    // Evaluate left to right into 16-byte temporaries.
    CType types[MAX_CALL_ARGS];
    for (int i = 0; i < count; i++) {
        types[i] = gen_object(cg, args[i]);
        if (signature && i < signature->param_count) {
            CType want = from_spec(signature->params[i]);
            if (!is_supported(want)) {
                fail(node, "The type of parameter %d of '%s' is not supported", i + 1, name);
            }
            check_assignable(args[i], want, types[i], args[i]);
            emit_convert(cg, types[i], want);
            types[i] = want;
        } else if (library_type != TYPE_UNKNOWN && i < named) {
            CType want = make_type(library_type, 0);
            if (is_floating(types[i]) || is_floating(want) || is_wide(types[i])) {
                check_assignable(args[i], want, types[i], args[i]);
                emit_convert(cg, types[i], want);
                types[i] = want;
            }
        } else if (is_floating(types[i])) {
            if (!known) fail(args[i], "'%s' must be declared before passing it a floating-point number", name);
            CType want = make_type(TYPE_DOUBLE, 0);
            emit_convert(cg, types[i], want);
            types[i] = want;
        }
        push_value(cg, types[i]);
    }

    if (IS_SH2(cg)) {
        gen_sh2_call(cg, node, callee ? NULL : name, types, count, result);
        return result;
    }

    // The result of a call that returns a struct goes in a slot of its own.
    bool in_memory = is_returned_in_memory(cg, result);
    int result_slot = 0;
    if (is_record(result)) {
        CType slot = result;
        if (!in_memory) slot = (CType){TYPE_LONG, 0, 4, NULL, false};
        result_slot = add_local(cg, "", slot, 8)->offset;
    }

    ArgPlace places[MAX_CALL_ARGS];
    int copies[MAX_CALL_ARGS];
    ArgRegisters used = {in_memory && !IS_ARM(cg), 0};
    int area = place_arguments(cg, node, types, count, named, &used, places);
    // Structs passed in registers or by address are first copied above the arguments.
    for (int i = 0; i < count; i++) {
        copies[i] = places[i].offset;
        if (is_record(types[i]) && (places[i].count >= 0 || places[i].by_address)) {
            copies[i] = area;
            area += (scalar_size(types[i]) + 7) & ~7;
        }
    }
    area = (area + 15) & ~15;
    if (area > 16384) {
        fail(node, "The arguments of '%s' are too large", name);
        return result;
    }

#define TEMP_OFFSET(i) (area + 16 * (count - 1 - (i)))
    emit_reserve_stack(cg, area);
    for (int i = 0; i < count; i++) {
        if (!is_record(types[i])) continue;
        if (IS_ARM(cg)) codegen_emit(cg, "    ldr x0, [sp, #%d]", TEMP_OFFSET(i));
        else codegen_emit(cg, "    movq %d(%%rsp), %%rax", TEMP_OFFSET(i));
        emit_stack_address(cg, copies[i], 1, "%rcx");
        emit_copy(cg, types[i]);
    }
    for (int i = 0; i < count; i++) {
        if (places[i].count >= 0 || (is_record(types[i]) && !places[i].by_address)) continue;
        int size = 8;
        if (IS_ARM(cg) && IS_MACOS(cg) && i < named && !is_record(types[i])) size = scalar_size(types[i]);
        if (IS_ARM(cg)) {
            if (places[i].by_address) {
                emit_stack_address(cg, copies[i], 10, "");
                codegen_emit(cg, "    str x10, [sp, #%d]", places[i].offset);
                continue;
            }
            codegen_emit(cg, "    ldr x9, [sp, #%d]", TEMP_OFFSET(i));
            codegen_emit(cg, "    %s %s9, [sp, #%d]", size == 1 ? "strb" : size == 2 ? "strh" : "str",
                         size == 8 ? "x" : "w", places[i].offset);
        } else {
            codegen_emit(cg, "    movq %d(%%rsp), %%rax", TEMP_OFFSET(i));
            codegen_emit(cg, "    movq %%rax, %d(%%rsp)", places[i].offset);
        }
    }
    for (int i = 0; i < count; i++) {
        if (places[i].count > 0 && places[i].by_address) {
            emit_stack_address(cg, copies[i], places[i].pieces[0].reg, "");
            continue;
        }
        for (int j = 0; j < places[i].count; j++) {
            // Small integers were extended, and some platforms rely on that
            if (!places[i].pieces[j].is_vector) places[i].pieces[j].size = 8;
            emit_piece(cg, places[i].pieces[j], false, true, "sp", "%rsp",
                       is_record(types[i]) ? copies[i] : TEMP_OFFSET(i));
        }
    }
    if (in_memory) emit_local_address_in(cg, result_slot, 8, "%rdi");
#undef TEMP_OFFSET

    if (IS_ARM(cg)) {
        // Small numbers only need their low half, except where the other side can't tell their type
        uint32_t narrow = 0, wide = in_memory ? 1u << 8 : 0, vectors = 0;
        for (int i = 0; i < count; i++) {
            bool is_small = i < named && !is_record(types[i]) && scalar_size(types[i]) <= 4;
            for (int j = 0; j < places[i].count; j++) {
                uint32_t bit = 1u << places[i].pieces[j].reg;
                if (places[i].pieces[j].is_vector) vectors |= bit;
                else if (is_small && !places[i].by_address) narrow |= bit;
                else wide |= bit;
            }
        }
        codegen_emit(cg, "\001call %u %u %u", narrow, wide, vectors);
    }
    if (callee) {
        // Its address was kept below the temporaries
        codegen_emit(cg, IS_ARM(cg) ? "    ldr x16, [sp, #%d]" : "    movq %d(%%rsp), %%r11", area + 16 * count);
        if (!IS_ARM(cg)) codegen_emit(cg, "    movl $%d, %%eax", used.vectors);
        EMIT(cg, "blr x16", "callq *%r11");
    } else if (IS_ARM(cg)) {
        codegen_emit(cg, "    bl %s%s", sym_prefix(cg), name);
    } else {
        codegen_emit(cg, "    movl $%d, %%eax", used.vectors);      // variadic functions need to know
        codegen_emit(cg, "    callq %s%s%s", sym_prefix(cg), name, IS_MACOS(cg) ? "" : "@PLT");
    }
    emit_reserve_stack(cg, -(area + 16 * (count + (callee != NULL))));

    if (is_record(result)) {
        if (!in_memory) {
            Piece pieces[4];
            int parts = split_value(cg, result, pieces);
            number_results(pieces, parts);
            emit_local_address_in(cg, result_slot, 10, "%rcx");
            for (int i = 0; i < parts; i++) emit_piece(cg, pieces[i], true, false, "x10", "%rcx", 0);
        }
        emit_local_address(cg, result_slot);
    }
    if (is_floating(result)) emit_move_bits(cg, false, result.base, false);
    else emit_narrow(cg, result);
    return result;
}

// ---------------------------------------------------------------------------
// Types and constants
// ---------------------------------------------------------------------------

/**
 * Finds the type of an expression by generating code for it and throwing the
 * code away. An array keeps its type if `keep_array` is set.
 */
static CType type_of(CodeGenerator *cg, ASTNode *node, bool keep_array) {
    HostState *hs = cg->host;
    FILE *output = cg->output_file;
    char *text = NULL;
    size_t length = 0;
    int strings = hs->string_count, locals = hs->local_count;
    int stack = hs->stack_size, max_stack = hs->max_stack_size;
    cg->output_file = open_memstream(&text, &length);
    if (!cg->output_file) error_fatal("Out of memory in code generator");

    CType type;
    switch (node->type) {
        case AST_IDENTIFIER:
        case AST_ARRAY_ACCESS:
        case AST_POINTER_DEREFERENCE:
        case AST_MEMBER_ACCESS:
        case AST_COMPOUND_LITERAL:
            type = gen_address(cg, node);
            if (!keep_array) type = decay(type);
            break;
        default:
            type = gen_expr(cg, node);
            break;
    }

    fclose(cg->output_file);
    free(text);
    cg->output_file = output;
    while (hs->string_count > strings) free(hs->strings[--hs->string_count]);
    leave_scope(hs, locals, stack);
    hs->max_stack_size = max_stack;
    return type;
}

static long size_of(CodeGenerator *cg, ASTNode *node) {
    ASTNode *operand = node->data.sizeof_expr.operand;
    if (!operand) return 1;     // already reported
    if (operand->type == AST_STRING_LITERAL) {
        char *bytes = strdup(operand->data.string.value);
        int length = codegen_decode_string(operand->data.string.value, bytes);
        free(bytes);
        return length + 1;
    }
    CType type = type_of(cg, operand, true);
    long size = is_void(type) ? 0 : object_size(type);
    if (size > 0) return size;
    fail(node, "The size of this expression is not known");
    return 1;
}

/** Converts a constant to an integer type. */
static long convert_const(bool char_unsigned, long value, DataType type) {
    if (type == TYPE_BOOL) return value != 0;
    int shift = 64 - 8 * data_type_size(type);
    uint64_t bits = (uint64_t)value << shift;
    bool zero = type == TYPE_CHAR ? char_unsigned :
                type == TYPE_BOOL || type == TYPE_UNSIGNED_CHAR || type == TYPE_UNSIGNED_SHORT ||
                type == TYPE_UNSIGNED_INT || type == TYPE_UNSIGNED_LONG || type == TYPE_UNSIGNED_LONG_LONG;
    return zero ? (long)(bits >> shift) : (long)((int64_t)bits >> shift);
}

/** A constant: `number` if its type is float or double, or else `value`. */
typedef struct {
    DataType type;
    long value;
    double number;
} Constant;

/** True for the unsigned type whose values can be past the top of the long that holds them here. */
static bool is_unsigned_64(DataType type) {
    return type == TYPE_UNSIGNED_LONG_LONG || (type == TYPE_UNSIGNED_LONG && data_type_size(type) == 8);
}

static bool is_floating_base(DataType type) { return type == TYPE_FLOAT || type == TYPE_DOUBLE; }

static double constant_number(Constant a) {
    return is_floating_base(a.type) ? a.number : is_unsigned_64(a.type) ? (double)(uint64_t)a.value : (double)a.value;
}

/** Converts a constant to another number type. Fails if it doesn't fit in an integer. */
static bool convert_constant(bool char_unsigned, Constant *a, DataType type) {
    if (is_floating_base(type)) {
        if (type == TYPE_FLOAT) {
            // From a long directly, as going through double could round twice
            a->number = is_floating_base(a->type) ? (float)a->number :
                        is_unsigned_64(a->type) ? (float)(uint64_t)a->value : (float)a->value;
        } else {
            a->number = constant_number(*a);
        }
    } else if (type == TYPE_BOOL && is_floating_base(a->type)) {
        a->value = a->number != 0;
    } else if (is_floating_base(a->type)) {
        if (is_unsigned_64(type) && a->number >= 0x1p63 && a->number < 0x1p64) {
            a->value = (long)(uint64_t)a->number;
        } else if (a->number >= -0x1p63 && a->number < 0x1p63) {
            a->value = (long)a->number;
        } else {
            return false;
        }
        long fits = convert_const(char_unsigned, a->value, type);
        if (fits != a->value) return false;
    } else {
        a->value = convert_const(char_unsigned, a->value, type);
    }
    a->type = type;
    return true;
}

/**
 * Evaluates a constant expression. `cg` is NULL while parsing, when the size
 * of an expression can't be known yet.
 */
static bool const_number(CodeGenerator *cg, bool char_unsigned, ASTNode *node, Constant *out) {
    Constant left, right;
    if (!node) return false;
    if (node->type == AST_NUMBER_LITERAL) {
        *out = (Constant){node->data.number.type, node->data.number.value, 0};
        return true;
    }
    if (node->type == AST_FLOAT_LITERAL || node->type == AST_DOUBLE_LITERAL) {
        bool small = node->type == AST_FLOAT_LITERAL;
        *out = (Constant){small ? TYPE_FLOAT : TYPE_DOUBLE, 0,
                          small ? node->data.float_literal.value : node->data.double_literal.value};
        return true;
    }
    if (node->type == AST_CAST_EXPR && !node->pointer_depth &&
        data_type_size(node->data.cast_expr.target_type) &&
        const_number(cg, char_unsigned, node->data.cast_expr.operand, &left)) {
        *out = left;
        return convert_constant(char_unsigned, out, node->data.cast_expr.target_type);
    }
    if (node->type == AST_UNARY_OP && const_number(cg, char_unsigned, node->data.unary_expr.operand, &left)) {
        TokenType op = node->data.unary_expr.operator;
        bool floating = is_floating_base(left.type);
        *out = (Constant){promote(left.type), 0, -left.number};
        if (op == TOKEN_NOT) {
            *out = (Constant){TYPE_INT, floating ? !left.number : !left.value, 0};
            return true;
        }
        if (floating) return op == TOKEN_MINUS;
        if (op != TOKEN_MINUS && op != TOKEN_BITWISE_NOT) return false;
        out->value = convert_const(char_unsigned, op == TOKEN_MINUS ? (long)(0 - (uint64_t)left.value) : ~left.value,
                                   out->type);
        return true;
    }
    if (node->type == AST_SIZEOF_EXPR && cg) {
        *out = (Constant){TYPE_UNSIGNED_LONG, size_of(cg, node), 0};
        return true;
    }
    if (node->type == AST_TERNARY_OP) {
        Constant test;
        if (!const_number(cg, char_unsigned, node->data.if_stmt.condition, &test) ||
            !const_number(cg, char_unsigned, node->data.if_stmt.then_stmt, &left) ||
            !const_number(cg, char_unsigned, node->data.if_stmt.else_stmt, &right)) return false;
        *out = (is_floating_base(test.type) ? test.number != 0 : test.value != 0) ? left : right;
        return convert_constant(char_unsigned, out, common_type(left.type, right.type));
    }
    if (node->type != AST_BINARY_OP ||
        !const_number(cg, char_unsigned, node->data.binary_expr.left, &left) ||
        !const_number(cg, char_unsigned, node->data.binary_expr.right, &right)) {
        return false;
    }

    TokenType op = node->data.binary_expr.operator;
    if (op == TOKEN_AND || op == TOKEN_OR) {
        bool x = is_floating_base(left.type) ? left.number != 0 : left.value != 0;
        bool y = is_floating_base(right.type) ? right.number != 0 : right.value != 0;
        *out = (Constant){TYPE_INT, op == TOKEN_AND ? x && y : x || y, 0};
        return true;
    }

    DataType type = common_type(left.type, right.type);
    if (is_floating_base(type)) {
        convert_constant(char_unsigned, &left, type);
        convert_constant(char_unsigned, &right, type);
        double x = left.number, y = right.number, result;
        *out = (Constant){TYPE_INT, 0, 0};
        switch (op) {
            case TOKEN_PLUS:          result = x + y; break;
            case TOKEN_MINUS:         result = x - y; break;
            case TOKEN_MULTIPLY:      result = x * y; break;
            case TOKEN_DIVIDE:        result = x / y; break;
            case TOKEN_EQUAL:         out->value = x == y; return true;
            case TOKEN_NOT_EQUAL:     out->value = x != y; return true;
            case TOKEN_LESS:          out->value = x < y; return true;
            case TOKEN_LESS_EQUAL:    out->value = x <= y; return true;
            case TOKEN_GREATER:       out->value = x > y; return true;
            case TOKEN_GREATER_EQUAL: out->value = x >= y; return true;
            default: return false;
        }
        // One float operation done in double rounds to the same float
        *out = (Constant){type, 0, type == TYPE_FLOAT ? (float)result : result};
        return true;
    }

    long a = left.value, b = right.value, result;
    if (op == TOKEN_LEFT_SHIFT || op == TOKEN_RIGHT_SHIFT) {
        type = promote(left.type);
        if (b < 0 || b >= 8 * data_type_size(type)) return false;
        if (op == TOKEN_LEFT_SHIFT) result = (long)((uint64_t)a << b);
        else result = is_unsigned_64(type) ? (long)((uint64_t)a >> b) : a >> b;
        *out = (Constant){type, convert_const(char_unsigned, result, type), 0};
        return true;
    }

    a = convert_const(char_unsigned, a, type);
    b = convert_const(char_unsigned, b, type);
    uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    bool is_ulong = is_unsigned_64(type), compares = true;
    switch (op) {
        case TOKEN_EQUAL:         result = a == b; break;
        case TOKEN_NOT_EQUAL:     result = a != b; break;
        case TOKEN_LESS:          result = is_ulong ? ua < ub : a < b; break;
        case TOKEN_LESS_EQUAL:    result = is_ulong ? ua <= ub : a <= b; break;
        case TOKEN_GREATER:       result = is_ulong ? ua > ub : a > b; break;
        case TOKEN_GREATER_EQUAL: result = is_ulong ? ua >= ub : a >= b; break;
        default: compares = false; break;
    }
    if (compares) {
        *out = (Constant){TYPE_INT, result, 0};
        return true;
    }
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
            if (is_ulong) result = (long)(op == TOKEN_DIVIDE ? ua / ub : ua % ub);
            else if (b == -1) result = op == TOKEN_DIVIDE ? (long)(0 - ua) : 0;    // LONG_MIN / -1 traps
            else result = op == TOKEN_DIVIDE ? a / b : a % b;
            break;
        default: return false;
    }
    *out = (Constant){type, convert_const(char_unsigned, result, type), 0};
    return true;
}

/** Evaluates an integer constant expression. */
static bool const_value(CodeGenerator *cg, bool char_unsigned, ASTNode *node, long *value, DataType *type) {
    Constant constant;
    if (!const_number(cg, char_unsigned, node, &constant) || is_floating_base(constant.type)) return false;
    *value = constant.value;
    *type = constant.type;
    return true;
}

bool codegen_const_value(ASTNode *node, bool char_unsigned, long *value, DataType *type) {
    return const_value(NULL, char_unsigned, node, value, type);
}

// ---------------------------------------------------------------------------
// Initializers
// ---------------------------------------------------------------------------

/** One value from an initializer and where in the object it goes. */
typedef struct {
    long offset;
    CType type;         // a char array when the value is a string for it
    ASTNode *value;
} InitItem;

typedef struct {
    InitItem *items;
    int count, cap;
} InitList;

static bool is_string_for(CType type, ASTNode *value) {
    return value->type == AST_STRING_LITERAL && type.array && type.ptr == 0 && !type.record &&
           data_type_size(type.base) == 1;
}

static void add_init(InitList *list, CType type, ASTNode *value, long offset) {
    list->items = grow(list->items, list->count, &list->cap, sizeof(InitItem));
    list->items[list->count++] = (InitItem){offset, type, value};
}

/** Forgets what was given for part of an object, which is now given again. */
static void drop_init(InitList *list, long offset, long size) {
    int kept = 0;
    for (int i = 0; i < list->count; i++) {
        if (list->items[i].offset < offset || list->items[i].offset >= offset + size) {
            list->items[kept++] = list->items[i];
        }
    }
    list->count = kept;
}

static int init_members(CodeGenerator *cg, InitList *out, CType type, ASTNode *list, int *at,
                        long offset, bool braces);

/** Takes the initializer for one object of the given type from list[*at...]. */
static void init_object(CodeGenerator *cg, InitList *out, CType type, ASTNode *list, int *at, long offset) {
    ASTNode *value = list->data.array_literal.elements[*at];
    if (value->type == AST_COMPOUND_LITERAL && is_record(type) && !value->is_array &&
        !value->pointer_depth && value->record == type.record) {
        value = value->data.cast_expr.operand;      // the same as only its braces
    }
    if (value->type == AST_ARRAY_LITERAL) {
        int inner = 0;
        if (type.array || is_record(type)) {
            // char s[4] = {"abc"} is allowed too
            if (value->data.array_literal.element_count == 1 &&
                is_string_for(type, value->data.array_literal.elements[0])) {
                add_init(out, type, value->data.array_literal.elements[0], offset);
            } else {
                init_members(cg, out, type, value, &inner, offset, true);
            }
        } else if (value->data.array_literal.element_count == 1) {
            init_object(cg, out, type, value, &inner, offset);
        } else {
            fail(value, "A single value is needed here");
        }
        (*at)++;
    } else if (is_string_for(type, value) || !(type.array || is_record(type)) ||
               (is_record(type) && is_record(type_of(cg, value, false)))) {
        add_init(out, type, value, offset);
        (*at)++;
    } else {
        // The braces around this member's own values were left out.
        init_members(cg, out, type, list, at, offset, false);
    }
}

/**
 * Takes the initializers for the members of a struct or the elements of an
 * array. Without braces of its own it stops when it has one for each.
 * Returns the number of elements an array needs.
 */
static int init_members(CodeGenerator *cg, InitList *out, CType type, ASTNode *list, int *at,
                        long offset, bool braces) {
    int count = list->data.array_literal.element_count, index = 0, needed = 0;
    CType element = type.array ? element_type(type) : type;
    if (type.array ? !object_size(element) : !type.record->complete) {
        fail(list, "The type being initialized is not complete");
        return 1;
    }
    int limit = type.array > 0 ? type.array : type.array < 0 ? INT32_MAX :
                type.record->is_union ? 1 : type.record->field_count;

    bool overrides = false;
    while (*at < count) {
        ASTNode *value = list->data.array_literal.elements[*at];
        bool designated = value->init_field || value->init_index;
        if (designated && !braces) break;       // it is for the enclosing object
        if (designated) {
            if (type.array ? !value->init_index : !value->init_field) {
                fail(value, type.array ? "An array has no members to name" : "A struct has no [index]");
                return needed;
            }
            if (type.array) {
                index = value->init_index - 1;
            } else {
                for (index = 0; index < type.record->field_count; index++) {
                    const char *name = type.record->fields[index].name;
                    if (name && strcmp(name, value->init_field) == 0) break;
                }
                if (index == type.record->field_count) {
                    fail(value, "There is no member called '%s' to initialize", value->init_field);
                    return needed;
                }
            }
        }
        bool named_union_member = designated && !type.array && type.record->is_union;
        if (index >= limit && !named_union_member) {
            if (!braces) break;
            fail(value, "Too many initializers");
            return needed;
        }

        CType target = element;
        long position = offset;
        if (type.array) {
            position += index * object_size(element);
        } else {
            target = field_type(&type.record->fields[index]);
            position += type.record->fields[index].offset;
            if (target.array < 0) {
                fail(value, "Initializing a member without a size is not supported");
                return needed;
            }
        }
        overrides |= designated;        // from here on, values can replace earlier ones
        if (overrides) {
            drop_init(out, named_union_member ? offset : position,
                      named_union_member ? type.record->size : object_size(target));
        }
        init_object(cg, out, target, list, at, position);
        index++;
        if (index > needed) needed = index;
        if (named_union_member) index = limit;
    }
    return needed;
}

/** Lists the values in a variable's initializer. Returns the length of an array. */
static int list_initializer(CodeGenerator *cg, InitList *out, CType type, ASTNode *init) {
    if (type.array && init->type == AST_ARRAY_LITERAL &&
        init->data.array_literal.element_count == 1 &&
        is_string_for(type, init->data.array_literal.elements[0])) {
        init = init->data.array_literal.elements[0];
    }
    if (is_string_for(type, init)) {
        add_init(out, type, init, 0);
        char *bytes = strdup(init->data.string.value);
        int length = codegen_decode_string(init->data.string.value, bytes);
        free(bytes);
        // A string may drop its terminator to fit, as in char s[3] = "abc".
        if (type.array > 0 && length > type.array) fail(init, "This string is too long for its array");
        return length + 1;
    }
    if (type.array || is_record(type)) {
        int at = 0;
        return init_members(cg, out, type, init, &at, 0, true);
    }
    ASTNode list = {0};
    list.type = AST_ARRAY_LITERAL;
    list.data.array_literal.elements = &init;
    list.data.array_literal.element_count = 1;
    int at = 0;
    init_object(cg, out, type, &list, &at, 0);
    return 0;
}

/** Stores the values of a braced initializer in a local variable. */
static void gen_local_initializer(CodeGenerator *cg, CType type, ASTNode *init, int offset) {
    InitList list = {0};
    list_initializer(cg, &list, type, init);
    emit_clear_local(cg, offset, object_size(type));
    for (int i = 0; i < list.count; i++) {
        InitItem *item = &list.items[i];
        int at = offset - (int)item->offset;
        if (item->type.array) {
            char *bytes = strdup(item->value->data.string.value);
            int length = codegen_decode_string(item->value->data.string.value, bytes);
            if (length > item->type.array) length = item->type.array;
            CType byte = make_type(TYPE_CHAR, 0);
            for (int j = 0; j < length; j++) {
                if (!bytes[j]) continue;
                emit_const(cg, bytes[j]);
                emit_local_address_in(cg, at - j, 1, "%rcx");
                emit_store(cg, byte);
            }
            free(bytes);
            continue;
        }
        if (!is_supported(item->type)) {
            fail(item->value, "The type of this member is not supported");
            continue;
        }
        CType from = gen_object(cg, item->value);
        check_assignable(item->value, item->type, from, item->value);
        if (!is_record(item->type)) emit_convert(cg, from, item->type);
        emit_local_target(cg, at, item->type);
        // The object itself is aligned, so only its members' offsets matter.
        item->type.unaligned = item->offset % type_align(item->type) != 0;
        if (is_record(item->type)) {
            item->type.unaligned |= from.unaligned;
            emit_copy(cg, item->type);
        } else {
            emit_store(cg, item->type);
        }
    }
    free(list.items);
}

/** Makes the object of a (type){...} expression and leaves its address in x0 / rax. */
static CType gen_compound_literal(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    CType type = node_type(node, node->data.cast_expr.target_type);
    ASTNode *init = node->data.cast_expr.operand;
    if (!hs->in_function) {
        fail(node, "(type){...} is not supported here outside a function");
        return make_type(TYPE_INT, 0);
    }
    if (!is_supported(type) || is_void(type) || (is_record(type) && !type.record->complete)) {
        fail(node, "The type of this (type){...} is not supported");
        return make_type(TYPE_INT, 0);
    }
    if (node->is_array) {
        type.array = node->array_size ? node->array_size : -1;
        if (type.array < 0) {
            InitList list = {0};
            type.array = list_initializer(cg, &list, type, init);
            free(list.items);
            if (type.array <= 0) type.array = 1;
        }
    }
    int offset = add_local(cg, "", type, 8)->offset;
    if (type.array || is_record(type)) {
        gen_local_initializer(cg, type, init, offset);
    } else {
        ASTNode *value = init->data.array_literal.element_count == 1 ?
                         init->data.array_literal.elements[0] : NULL;
        if (!value) fail(node, "A single value is needed here");
        gen_converted(cg, node, value, type);
        emit_local_target(cg, offset, type);
        emit_store(cg, type);
    }
    emit_local_address(cg, offset);
    return type;
}

/** The type of a pointer to an object. */
static CType address_type(CodeGenerator *cg, CType type) {
    CType result = from_spec(type_pointer_to(&cg->host->types, to_spec(type)));
    result.unaligned = type.unaligned;
    return result;
}

/** True for 0 and (void *)0, which fit any pointer. */
static bool is_null(ASTNode *node) {
    while (node && node->type == AST_CAST_EXPR && node->pointer_depth == 1 &&
           node->data.cast_expr.target_type == TYPE_VOID) node = node->data.cast_expr.operand;
    return node && node->type == AST_NUMBER_LITERAL && node->data.number.value == 0;
}

static CType gen_expr(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const CType int_type = make_type(TYPE_INT, 0);
    if (!node) return int_type;     // the parser has already reported an error

    switch (node->type) {
        case AST_NUMBER_LITERAL:
            emit_typed_const(cg, node->data.number.value, make_type(node->data.number.type, 0));
            return make_type(node->data.number.type, 0);

        case AST_FLOAT_LITERAL:
            if (IS_SH2(cg)) fail(node, "Floating-point numbers are not supported when generating sh2 code yet");
            emit_floating_const(cg, node->data.float_literal.value, TYPE_FLOAT);
            return make_type(TYPE_FLOAT, 0);

        case AST_DOUBLE_LITERAL:
            if (IS_SH2(cg)) fail(node, "Floating-point numbers are not supported when generating sh2 code yet");
            emit_floating_const(cg, node->data.double_literal.value, TYPE_DOUBLE);
            return make_type(TYPE_DOUBLE, 0);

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
        case AST_MEMBER_ACCESS:
        case AST_COMPOUND_LITERAL:
        case AST_POINTER_DEREFERENCE: {
            CType type = gen_address(cg, node);
            if (type.array || is_function(type)) return decay(type);
            if (is_record(type)) return type;
            if (!is_supported(type)) {
                fail(node, "The type of this member is not supported");
                return int_type;
            }
            emit_load(cg, type);
            return type;
        }

        case AST_ADDRESS_OF: {
            CType type = gen_address(cg, node->data.address_of.operand);
            return address_type(cg, type);
        }

        case AST_CAST_EXPR: {
            CType type = node_type(node, node->data.cast_expr.target_type);
            if (is_record(type)) {
                fail(node, "Cannot cast to a struct or union");
                return int_type;
            }
            if (!is_supported(type)) fail(node, "Casting to this type is not supported");
            if (is_void(type)) {
                gen_expr(cg, node->data.cast_expr.operand);
                return type;
            }
            CType from = gen_value(cg, node->data.cast_expr.operand);
            if ((is_floating(type) && is_pointer(from)) || (is_pointer(type) && is_floating(from))) {
                fail(node, "Cannot cast between a pointer and a floating-point number");
            }
            emit_convert(cg, from, type);
            return type;
        }

        case AST_SIZEOF_EXPR:
            emit_const(cg, size_of(cg, node));
            return make_type(TYPE_UNSIGNED_LONG, 0);

        case AST_ASSIGNMENT:
            return gen_assignment(cg, node);

        case AST_FUNCTION_CALL:
            return gen_call(cg, node);

        case AST_VA_ARG:
            return gen_va_arg(cg, node);

        case AST_UNARY_OP: {
            TokenType op = node->data.unary_expr.operator;
            if (op == TOKEN_NOT) {
                gen_condition(cg, node->data.unary_expr.operand);
                if (IS_SH2(cg)) {
                    codegen_emit(cg, "    tst r0,r0");
                    codegen_emit(cg, "    movt r0");
                } else if (IS_ARM(cg)) {
                    codegen_emit(cg, "    cmp x0, #0");
                    codegen_emit(cg, "    cset x0, eq");
                } else {
                    codegen_emit(cg, "    testq %%rax, %%rax");
                    codegen_emit(cg, "    sete %%al");
                    codegen_emit(cg, "    movzbl %%al, %%eax");
                }
                return int_type;
            }
            CType type = gen_value(cg, node->data.unary_expr.operand);
            if (is_pointer(type)) {
                fail(node, "Operator %s cannot be used with a pointer", token_type_to_string(op));
                return int_type;
            }
            if (is_floating(type)) {
                if (IS_SH2(cg)) return type;        // already reported
                if (op != TOKEN_MINUS) {
                    fail(node, "Operator %s cannot be used with a floating-point number", token_type_to_string(op));
                } else if (type.base == TYPE_DOUBLE) {
                    EMIT(cg, "eor x0, x0, #0x8000000000000000", "btcq $63, %rax");
                } else {
                    EMIT(cg, "eor w0, w0, #0x80000000", "btcl $31, %eax");
                }
                return type;
            }
            if (is_wide(type) && op == TOKEN_MINUS) {
                codegen_emit(cg, "    clrt");
                codegen_emit(cg, "    negc r1,r1");
                codegen_emit(cg, "    negc r0,r0");
            } else if (is_wide(type) && op == TOKEN_BITWISE_NOT) {
                codegen_emit(cg, "    not r0,r0");
                codegen_emit(cg, "    not r1,r1");
            } else if (IS_SH2(cg) && (op == TOKEN_MINUS || op == TOKEN_BITWISE_NOT)) {
                codegen_emit(cg, op == TOKEN_MINUS ? "    neg r0,r0" : "    not r0,r0");
            } else if (op == TOKEN_MINUS) EMIT(cg, "neg x0, x0", "negq %rax");
            else if (op == TOKEN_BITWISE_NOT) EMIT(cg, "mvn x0, x0", "notq %rax");
            else fail(node, "Unsupported operator %s", token_type_to_string(op));
            type = make_type(promote(type.base), 0);
            emit_narrow(cg, type);
            return type;
        }

        case AST_BINARY_OP: {
            TokenType op = node->data.binary_expr.operator;
            if (op == TOKEN_AND || op == TOKEN_OR) return gen_logical(cg, node);
            if (op == TOKEN_COMMA) {
                gen_expr(cg, node->data.binary_expr.left);
                return gen_expr(cg, node->data.binary_expr.right);
            }
            long known;
            DataType known_type;
            if (IS_SH2(cg) && const_value(cg, codegen_char_is_unsigned(cg->target), node, &known, &known_type)) {
                emit_typed_const(cg, known, make_type(known_type, 0));
                return make_type(known_type, 0);
            }
            CType left = gen_value(cg, node->data.binary_expr.left), shifted;
            if (gen_by_constant(cg, op, left, node->data.binary_expr.right, &shifted)) return shifted;
            push_value(cg, left);
            CType right = gen_value(cg, node->data.binary_expr.right);
            pop_left(cg, op, &left, &right);
            return gen_operator(cg, node, op, left, right);
        }

        case AST_TERNARY_OP: {
            int other = new_label(cg), first = new_label(cg), end = new_label(cg);
            gen_condition(cg, node->data.if_stmt.condition);
            emit_jump_if_zero(cg, other);
            CType a = gen_expr(cg, node->data.if_stmt.then_stmt);
            emit_jump(cg, first);
            emit_label(cg, other);
            CType b = gen_expr(cg, node->data.if_stmt.else_stmt);
            bool has_void = is_void(a) || is_void(b);
            if (!has_void && (is_floating(a) || is_floating(b) || is_wide(a) != is_wide(b))) {
                // Each branch needs a conversion of its own, now that both types are known
                if (is_pointer(a) || is_pointer(b) || is_record(a) || is_record(b)) {
                    fail(node, "The two values of this ?: do not match");
                    return int_type;
                }
                CType type = make_type(common_type(a.base, b.base), 0);
                emit_convert(cg, b, type);
                emit_jump(cg, end);
                emit_label(cg, first);
                emit_convert(cg, a, type);
                emit_label(cg, end);
                return type;
            }
            emit_label(cg, first);
            if (is_record(a) || is_record(b)) {
                check_assignable(node, a, b, NULL);
                a.unaligned |= b.unaligned;
                return a;
            }
            if (is_pointer(a) && is_pointer(b) && is_null(node->data.if_stmt.then_stmt)) return b;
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
                 ast_node_type_to_string(node->type), cpu_name(cg));
            return int_type;
    }
}

// ---------------------------------------------------------------------------
// Declarations and statements
// ---------------------------------------------------------------------------

/** Works out a variable's type, sizing `int a[] = {...}` from its initializer. */
static bool declared_type(CodeGenerator *cg, ASTNode *node, CType *type) {
    const char *name = node->data.var_decl.name;
    ASTNode *init = node->data.var_decl.initializer;
    *type = node_type(node, node->data.var_decl.var_type);

    if (node->data.var_decl.type_node || !is_supported(*type)) {
        fail(node, "The type of '%s' is not supported (use integers, structs, or pointers to them)", name);
        return false;
    }
    if (is_void(*type)) {
        fail(node, "Variable '%s' cannot be void", name);
        return false;
    }
    bool elsewhere = node->is_extern && !init;      // so its size can be unknown
    if (is_record(*type) && !type->record->complete && !elsewhere) {
        fail(node, "The struct or union type of '%s' is declared but its members are not", name);
        return false;
    }
    if (!node->is_array) {
        if (init && init->type == AST_ARRAY_LITERAL && !is_record(*type) &&
            init->data.array_literal.element_count != 1) {
            fail(node, "'%s' is not an array or a struct", name);
            return false;
        }
        return true;
    }

    type->array = node->array_size ? node->array_size : -1;
    if (init && init->type != AST_ARRAY_LITERAL && !is_string_for(*type, init)) {
        fail(node, "Array '%s' needs a list or string initializer", name);
        return false;
    }
    if (type->array < 0) {
        InitList list = {0};
        type->array = init ? list_initializer(cg, &list, *type, init) : 0;
        free(list.items);
    }
    // "int x[];" can also repeat a global whose size is known already
    HostState *hs = cg->host;
    Variable *known = hs->in_function ? NULL : find_variable(hs->globals, hs->global_count, name);
    if (type->array <= 0 && !init && (elsewhere || (known && known->type.array > 0))) {
        type->array = -1;
        return true;
    }
    if (type->array <= 0) {
        fail(node, "Array '%s' has no size", name);
        return false;
    }
    return true;
}

/** Declares a static variable of a function: a global with a name of its own. */
static void gen_static_local(CodeGenerator *cg, ASTNode *node, CType type) {
    HostState *hs = cg->host;
    const char *name = node->data.var_decl.name;
    size_t length = strlen(hs->function_name) + strlen(name) + 16;

    hs->globals = grow(hs->globals, hs->global_count, &hs->global_cap, sizeof(Variable));
    Variable *var = &hs->globals[hs->global_count++];
    *var = (Variable){0};
    var->name = malloc(length);
    if (!var->name) error_fatal("Out of memory in code generator");
    snprintf(var->name, length, "%s.%s.%d", hs->function_name, name, hs->static_count++);
    var->type = type;
    var->is_static = true;
    var->align = node->align;
    var->section = node->section;
    var->definition = node;

    hs->locals = grow(hs->locals, hs->local_count, &hs->local_cap, sizeof(Variable));
    Variable *alias = &hs->locals[hs->local_count++];
    *alias = (Variable){0};
    alias->name = strdup(name);
    alias->type = type;
    alias->static_index = hs->global_count;

    // Its initializer can use other static locals, so it has to be read here
    Variable copy = *var;       // the array can move while reading it
    FILE *output = cg->output_file;
    cg->output_file = hs->static_data;
    gen_global(cg, node, &copy);
    cg->output_file = output;
}

static void gen_local(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    ASTNode *init = node->data.var_decl.initializer;
    CType type;
    if (!declared_type(cg, node, &type)) return;
    for (int i = hs->local_count - 1; i >= cg->scope_start; i--) {
        if (strcmp(hs->locals[i].name, node->data.var_decl.name) == 0) {
            fail(node, "'%s' is already declared in this scope", node->data.var_decl.name);
            return;
        }
    }
    if (node->is_static) {
        gen_static_local(cg, node, type);
        return;
    }
    Variable *var = add_local(cg, node->data.var_decl.name, type, node->align);
    var->register_name = node->register_name;
    if (IS_SH2(cg) && node->align > 4) fail(node, "'%s' cannot be aligned to more than 4 bytes here", node->data.var_decl.name);
    if (node->section) fail(node, "A section is only possible for a global or static variable");
    int offset = var->offset;
    if (!init) return;

    if (init->type == AST_ARRAY_LITERAL && !type.array && !is_record(type)) {
        init = init->data.array_literal.elements[0];    // int x = {1};
    }
    if (type.array || init->type == AST_ARRAY_LITERAL) {
        gen_local_initializer(cg, type, init, offset);
        return;
    }
    CType from = gen_object(cg, init);
    check_assignable(node, type, from, init);
    if (!is_record(type)) emit_convert(cg, from, type);
    emit_local_target(cg, offset, type);
    if (is_record(type)) {
        type.unaligned = from.unaligned;
        emit_copy(cg, type);
    } else {
        emit_store(cg, type);
    }
}

/** Compares two constants of the same type. */
static int compare_values(CodeGenerator *cg, CType type, long a, long b) {
    if (is_unsigned(cg, type)) return ((unsigned long)a > (unsigned long)b) - ((unsigned long)a < (unsigned long)b);
    return (a > b) - (a < b);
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

/** Finds the number of a label by its name in the function, or gives it one. */
static int find_label(HostState *hs, const char *name) {
    for (int i = 0; i < hs->label_count; i++) {
        if (strcmp(hs->labels[i].name, name) == 0) return i;
    }
    hs->labels = grow(hs->labels, hs->label_count, &hs->label_cap, sizeof(*hs->labels));
    hs->labels[hs->label_count].name = strdup(name);
    hs->labels[hs->label_count].label = -1;
    hs->labels[hs->label_count].defined = false;
    hs->labels[hs->label_count].used_by = NULL;
    return hs->label_count++;
}

/** Emits a label at this place in the code, and what jumps to it. */
static void gen_label(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    int label = new_label(cg);
    if (node->data.label_stmt.name) {
        int i = find_label(hs, node->data.label_stmt.name);
        if (hs->labels[i].defined) fail(node, "The label '%s' is defined twice", hs->labels[i].name);
        if (hs->labels[i].label < 0) hs->labels[i].label = label;
        hs->labels[i].defined = true;
        label = hs->labels[i].label;
    } else if (!hs->current_switch) {
        fail(node, "%s used outside a switch", node->data.label_stmt.low ? "case" : "default");
    } else if (!node->data.label_stmt.low) {
        if (hs->current_switch->default_label >= 0) fail(node, "This switch already has a default");
        hs->current_switch->default_label = label;
    } else {
        SwitchState *sw = hs->current_switch;
        bool char_unsigned = codegen_char_is_unsigned(cg->target);
        ASTNode *last = node->data.label_stmt.high ? node->data.label_stmt.high : node->data.label_stmt.low;
        long low, high;
        DataType type;
        if (!const_value(cg, char_unsigned, node->data.label_stmt.low, &low, &type) ||
            !const_value(cg, char_unsigned, last, &high, &type)) {
            fail(node, "The value of a case must be a constant that kcc can evaluate");
            low = high = 0;
        } else {
            low = convert_const(char_unsigned, low, sw->type.base);
            high = convert_const(char_unsigned, high, sw->type.base);
            if (compare_values(cg, sw->type, low, high) > 0) fail(node, "This range of values is empty");
            for (int i = 0; i < sw->case_count; i++) {
                if (compare_values(cg, sw->type, low, sw->cases[i].high) <= 0 &&
                    compare_values(cg, sw->type, high, sw->cases[i].low) >= 0) {
                    fail(node, "This switch already has a case for this value");
                    break;
                }
            }
        }
        sw->cases = grow(sw->cases, sw->case_count, &sw->case_cap, sizeof(*sw->cases));
        sw->cases[sw->case_count].low = low;
        sw->cases[sw->case_count].high = high;
        sw->cases[sw->case_count++].label = label;
    }
    emit_label(cg, label);
    gen_stmt(cg, node->data.label_stmt.statement);
}

/** Compares x0 / rax with a constant. Uses x9 or rcx. */
static void emit_compare_const(CodeGenerator *cg, long value) {
    if (IS_ARM(cg) && value >= 0 && value <= 4095) {
        codegen_emit(cg, "    cmp x0, #%ld", value);
    } else if (IS_ARM(cg)) {
        arm_load_const(cg, 9, value);
        codegen_emit(cg, "    cmp x0, x9");
    } else if (value >= INT32_MIN && value <= INT32_MAX) {
        codegen_emit(cg, "    cmpq $%ld, %%rax", value);
    } else {
        codegen_emit(cg, "    movabsq $%ld, %%rcx", value);
        codegen_emit(cg, "    cmpq %%rcx, %%rax");
    }
}

/**
 * Generates a switch. Its body comes first, which collects the cases; the
 * value stays in x0 / rax until the comparisons after it.
 */
static void gen_switch(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    int choose = new_label(cg), end = new_label(cg);
    CType type = gen_value(cg, node->data.while_stmt.condition);
    if (is_pointer(type) || is_floating(type)) {
        fail(node, "The value of a switch must be an integer");
        return;
    }
    SwitchState sw = {0}, *outer = hs->current_switch;
    sw.default_label = -1;
    sw.type = make_type(promote(type.base), 0);
    bool zero = is_unsigned(cg, sw.type);
    emit_jump(cg, choose);

    // break leaves the switch, but continue still belongs to the loop around it
    if (enter_loop(cg, node, end, hs->loop_depth ? hs->continue_labels[hs->loop_depth - 1] : -1)) {
        hs->current_switch = &sw;
        gen_stmt(cg, node->data.while_stmt.body);
        hs->current_switch = outer;
        hs->loop_depth--;
    }
    emit_jump(cg, end);

    emit_label(cg, choose);
    for (int i = 0; IS_SH2(cg) && i < sw.case_count; i++) {
        long low = sw.cases[i].low, high = sw.cases[i].high;
        if (is_wide(sw.type)) {
            sh2_wide_case(cg, low, high, sw.cases[i].label);
            continue;
        }
        if (low == high && low >= -128 && low <= 127) {
            codegen_emit(cg, "    cmp/eq #%ld,r0", low);
        } else {
            sh2_const(cg, 1, low);
            codegen_emit(cg, low == high ? "    cmp/eq r1,r0" : zero ? "    cmp/hs r1,r0" : "    cmp/ge r1,r0");
        }
        if (low != high) {
            int over = new_label(cg);
            codegen_emit(cg, "\001if 0 %d", over);
            sh2_const(cg, 1, high);
            codegen_emit(cg, zero ? "    cmp/hs r0,r1" : "    cmp/ge r0,r1");
            codegen_emit(cg, "\001if 1 %d", sw.cases[i].label);
            emit_label(cg, over);
        } else {
            codegen_emit(cg, "\001if 1 %d", sw.cases[i].label);
        }
    }
    for (int i = 0; !IS_SH2(cg) && i < sw.case_count; i++) {
        // Jump over an unconditional jump, which reaches further on arm64
        int over = new_label(cg);
        emit_compare_const(cg, sw.cases[i].low);
        if (sw.cases[i].low == sw.cases[i].high) {
            codegen_emit(cg, IS_ARM(cg) ? "    b.ne %s%d" : "    jne %s%d", label_prefix(cg), over);
        } else {
            codegen_emit(cg, "    %s %s%d", IS_ARM(cg) ? (zero ? "b.lo" : "b.lt") : (zero ? "jb" : "jl"),
                         label_prefix(cg), over);
            emit_compare_const(cg, sw.cases[i].high);
            codegen_emit(cg, "    %s %s%d", IS_ARM(cg) ? (zero ? "b.hi" : "b.gt") : (zero ? "ja" : "jg"),
                         label_prefix(cg), over);
        }
        emit_jump(cg, sw.cases[i].label);
        emit_label(cg, over);
    }
    if (sw.default_label >= 0) emit_jump(cg, sw.default_label);
    emit_label(cg, end);
    free(sw.cases);
}

/** Records a function, which can be declared any number of times. */
static void declare_function(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const char *name = node->data.function_decl.name;
    ASTNode *previous = find_function(hs, name);
    if (previous && previous->data.function_decl.body && node->data.function_decl.body) {
        fail(node, "Function '%s' is defined twice", name);
    } else if (previous && node->is_static && !previous->is_static) {
        fail(node, "'%s' is static here but not where it was declared before", name);
    } else if (find_variable(hs->globals, hs->global_count, name)) {
        fail(node, "'%s' is declared as both a variable and a function", name);
    }
    if (previous && previous->is_static) node->is_static = true;
    if (previous && previous->is_weak) node->is_weak = true;
    if (previous && node->is_weak) previous->is_weak = true;
    if (previous && previous->is_used) node->is_used = true;
    hs->functions = grow(hs->functions, hs->function_count, &hs->function_cap, sizeof(ASTNode *));
    hs->functions[hs->function_count++] = node;
}

/** Records a global, or adds what another declaration of it says. */
static void declare_global(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const char *name = node->data.var_decl.name;
    bool has_value = node->data.var_decl.initializer != NULL;
    bool defines = !node->is_extern || has_value;
    CType type;
    if (!declared_type(cg, node, &type)) return;
    if (find_function(hs, name)) {
        fail(node, "'%s' is declared as both a variable and a function", name);
        return;
    }

    Variable *var = find_variable(hs->globals, hs->global_count, name);
    if (!var) {
        hs->globals = grow(hs->globals, hs->global_count, &hs->global_cap, sizeof(Variable));
        var = &hs->globals[hs->global_count++];
        *var = (Variable){0};
        var->name = strdup(name);
        var->type = type;
        var->is_static = node->is_static;
    } else if (!type_spec_same(to_spec(var->type), to_spec(type))) {
        fail(node, "Global '%s' is declared twice, with different types", name);
        return;
    } else if (has_value && var->definition && var->definition->data.var_decl.initializer) {
        fail(node, "Global '%s' is defined twice", name);
        return;
    } else if (node->is_static ? !var->is_static : var->is_static && !node->is_extern) {
        fail(node, "Global '%s' is static in only one of its declarations", name);
        return;
    }
    if (type.array > 0) var->type.array = type.array;
    if (defines && (has_value || !var->definition)) var->definition = node;
    if (node->align > var->align) var->align = node->align;
    var->is_weak |= node->is_weak;
    if (node->section) var->section = node->section;
}

/** Returns the struct at the address in x0 / rax. */
static void gen_return_record(CodeGenerator *cg, bool unaligned) {
    HostState *hs = cg->host;
    CType type = hs->return_type;
    type.unaligned = unaligned;
    if (IS_SH2(cg)) {
        int size = scalar_size(type);
        if (sh2_register_kind(type) < 2) {
            emit_local_address_in(cg, hs->return_slot, 1, "");
            codegen_emit(cg, "    mov.l @r1,r1");
            emit_copy(cg, type);
            return;
        }
        if (unaligned) {
            emit_local_address_in(cg, add_local(cg, "", type, 4)->offset, 1, "");
            emit_copy(cg, type);
        }
        if (size == 8) codegen_emit(cg, "    mov.l @(4,r0),r1");
        codegen_emit(cg, "    mov.%c @r0,r0", size == 1 ? 'b' : size == 2 ? 'w' : 'l');
        return;
    }
    if (is_returned_in_memory(cg, type)) {
        if (IS_ARM(cg)) {
            emit_local_address_in(cg, hs->return_slot, 1, "");
            codegen_emit(cg, "    ldr x1, [x1]");
        } else {
            codegen_emit(cg, "    movq -%d(%%rbp), %%rcx", hs->return_slot);
        }
        emit_copy(cg, type);        // x86-64 also returns the address, now in rax
        return;
    }
    // Copy it first: reading whole registers could run past its end.
    CType space = {TYPE_LONG, 0, 4, NULL, false};
    emit_local_address_in(cg, add_local(cg, "", space, 8)->offset, 1, "%rcx");
    emit_copy(cg, type);
    Piece pieces[4];
    int count = split_value(cg, type, pieces);
    number_results(pieces, count);
    EMIT(cg, "mov x9, x0", "movq %rax, %rcx");       // not one that returns a value
    for (int i = 0; i < count; i++) emit_piece(cg, pieces[i], true, true, "x9", "%rcx", 0);
}

// ---------------------------------------------------------------------------
// Inline assembly with operands
// ---------------------------------------------------------------------------

#define MAX_ASM_OPERANDS 30

/** One operand and where it is kept while the assembly runs. */
typedef struct {
    CType type;
    enum { ASM_REGISTER, ASM_MEMORY, ASM_CONSTANT } kind;
    bool is_output, reads;      // "+" does both
    int reg;                    // -1 until one is chosen; for ASM_MEMORY it holds the address
    int same_as;                // the output that a digit names, or -1
    long constant;
    int address, value;         // which temporaries hold them
} AsmPlace;

static const char *x86_register_names[16][4] = {
    {"al", "ax", "eax", "rax"}, {"cl", "cx", "ecx", "rcx"}, {"dl", "dx", "edx", "rdx"}, {"bl", "bx", "ebx", "rbx"},
    {"spl", "sp", "esp", "rsp"}, {"bpl", "bp", "ebp", "rbp"}, {"sil", "si", "esi", "rsi"}, {"dil", "di", "edi", "rdi"},
    {"r8b", "r8w", "r8d", "r8"}, {"r9b", "r9w", "r9d", "r9"}, {"r10b", "r10w", "r10d", "r10"},
    {"r11b", "r11w", "r11d", "r11"}, {"r12b", "r12w", "r12d", "r12"}, {"r13b", "r13w", "r13d", "r13"},
    {"r14b", "r14w", "r14d", "r14"}, {"r15b", "r15w", "r15d", "r15"},
};

/** The number of an integer register, or -1. */
static int find_register(CodeGenerator *cg, const char *name) {
    if (*name == '%') name++;
    if (IS_SH2(cg)) {
        int number;
        char rest;
        return sscanf(name, "r%d%c", &number, &rest) == 1 && number >= 0 && number <= 15 ? number : -1;
    }
    if (IS_ARM(cg)) {
        int number;
        char kind, rest;
        if (strcmp(name, "sp") == 0) return 31;
        if (strcmp(name, "fp") == 0) return 29;
        if (strcmp(name, "lr") == 0) return 30;
        if (sscanf(name, "%c%d%c", &kind, &number, &rest) == 2 && (kind == 'x' || kind == 'w') &&
            number >= 0 && number <= 30) return number;
        return -1;
    }
    for (int i = 0; i < 16; i++) {
        for (int size = 0; size < 4; size++) {
            if (strcmp(name, x86_register_names[i][size]) == 0) return i;
        }
    }
    return -1;
}

/** Registers that a function has to leave as it found them. */
static bool is_preserved(CodeGenerator *cg, int reg) {
    if (IS_SH2(cg)) return reg >= 8 && reg <= 13;
    return IS_ARM(cg) ? reg >= 19 && reg <= 28 : reg == 3 || reg >= 12;
}

/** Registers that kcc's own code depends on. */
static bool is_reserved(CodeGenerator *cg, int reg) {
    if (IS_SH2(cg)) return reg >= 14;
    return IS_ARM(cg) ? reg == 29 || reg == 31 : reg == 4 || reg == 5;
}

/** Marks a changed register. Returns false for one that can't be. */
static bool add_clobber(CodeGenerator *cg, const char *name, uint32_t *changed) {
    static const char *others[] = {"memory", "cc", "flags", "fpsr", "dirflag", "nzcv", NULL};
    for (int i = 0; others[i]; i++) {
        if (strcmp(name, others[i]) == 0) return true;
    }
    if (IS_SH2(cg) && (strcmp(name, "t") == 0 || strcmp(name, "pr") == 0 || strcmp(name, "mach") == 0 ||
                       strcmp(name, "macl") == 0)) return true;
    int reg = find_register(cg, name), number;
    if (reg >= 0) {
        *changed |= 1u << reg;
        return !is_reserved(cg, reg);
    }
    // kcc keeps nothing in the vector registers, but some belong to the caller
    char rest;
    if (IS_SH2(cg)) return false;
    if (!IS_ARM(cg)) return sscanf(name + (*name == '%'), "xmm%d%c", &number, &rest) == 1 && number >= 0 && number < 16;
    return strchr("vqdsz", *name) && sscanf(name + 1, "%d%c", &number, &rest) == 1 && number >= 0 && number < 32 &&
           (number < 8 || number > 15);
}

/** Works out from its constraint what an operand can be. */
static bool read_constraint(CodeGenerator *cg, ASTNode *node, AsmOperand *operand, AsmPlace *place, int outputs) {
    const char *at = operand->constraint;
    bool any = false, memory = false, constant = false;
    place->reg = place->same_as = -1;
    if (place->is_output) {
        if (*at != '=' && *at != '+') return false;
        place->reads = *at++ == '+';
    }
    for (; *at; at++) {
        static const struct { char letter; int reg; } letters[] = {{'a', 0}, {'c', 1}, {'d', 2}, {'b', 3}, {'S', 6}, {'D', 7}};
        int fixed = -1;
        for (int i = 0; i < 6 && !IS_ARM(cg) && !IS_SH2(cg); i++) {
            if (letters[i].letter == *at) fixed = letters[i].reg;
        }
        if (IS_SH2(cg) && *at == 'z') fixed = 0;
        if (*at == '&' || *at == '%') continue;     // operands never share a register here
        if (isdigit((unsigned char)*at)) {
            if (place->is_output || place->same_as >= 0 || *at - '0' >= outputs) return false;
            place->same_as = *at - '0';
        } else if (fixed >= 0) {
            if (place->reg >= 0) return false;
            place->reg = fixed;
        } else if (*at == 'r' || *at == 'g' || (*at == 'q' && !IS_ARM(cg) && !IS_SH2(cg))) {
            any = true;
        } else if (*at == 'm' || *at == 'o' || (*at == 'Q' && IS_ARM(cg))) {
            memory = true;
        } else if (!place->is_output && (strchr("inZ", *at) || (*at >= 'I' && *at <= 'O') || (*at == 'e' && !IS_ARM(cg) && !IS_SH2(cg)))) {
            constant = true;
        } else {
            return false;
        }
    }
    DataType type;
    bool known = constant && const_value(cg, codegen_char_is_unsigned(cg->target), operand->value,
                                         &place->constant, &type);
    // These letters all allow 0 to 31 (on the SH-2, I is -128 to 127); anything else can go in the register
    bool fits = known && (strpbrk(operand->constraint, "in") ||
                          (IS_SH2(cg) && strchr(operand->constraint, 'I') &&
                           place->constant >= -128 && place->constant <= 127) ||
                          (!IS_SH2(cg) && strpbrk(operand->constraint, IS_ARM(cg) ? "I" : "IJKNe") &&
                           place->constant >= 0 && place->constant < 32));
    if (place->same_as >= 0 || place->reg >= 0 || (any && !fits)) {
        place->kind = ASM_REGISTER;
    } else if (constant) {
        place->kind = ASM_CONSTANT;
        if (!known) {
            fail(node, "This asm operand must be a constant that kcc can evaluate");
        }
    } else if (memory) {
        place->kind = ASM_MEMORY;
    } else {
        return false;
    }

    // register long x asm("x0") has to be in that register
    if (place->kind == ASM_REGISTER && operand->value && operand->value->type == AST_IDENTIFIER) {
        HostState *hs = cg->host;
        Variable *var = find_variable(hs->locals, hs->local_count, operand->value->data.identifier.name);
        if (var && var->register_name) {
            int reg = find_register(cg, var->register_name);
            if (reg < 0 || is_reserved(cg, reg) || (place->reg >= 0 && place->reg != reg)) {
                fail(node, "'%s' cannot be in register '%s' here", var->name, var->register_name);
                reg = 0;
            }
            place->reg = reg;
        }
    }
    return true;
}

/** Writes an operand the way the assembler wants it. */
static bool print_operand(CodeGenerator *cg, FILE *out, AsmPlace *place, char modifier) {
    if (IS_SH2(cg)) {
        if (modifier) return false;
        if (place->kind == ASM_CONSTANT) fprintf(out, "#%ld", place->constant);
        else fprintf(out, "%sr%d", place->kind == ASM_MEMORY ? "@" : "", place->reg);
        return true;
    }
    if (place->kind == ASM_CONSTANT) {
        if (modifier && modifier != 'c' && (modifier != 'P' || IS_ARM(cg))) return false;
        fprintf(out, "%s%ld", modifier ? "" : IS_ARM(cg) ? "#" : "$", place->constant);
        return true;
    }
    if (place->kind == ASM_MEMORY) {
        if (modifier && (IS_ARM(cg) || !strchr("bwkq", modifier))) return false;
        if (IS_ARM(cg)) fprintf(out, "[x%d]", place->reg);
        else fprintf(out, "(%%%s)", x86_register_names[place->reg][3]);
        return true;
    }
    if (IS_ARM(cg)) {
        if (modifier && modifier != 'w' && modifier != 'x') return false;
        fprintf(out, "%c%d", modifier ? modifier : 'x', place->reg);
        return true;
    }
    int size = scalar_size(place->type);
    const char *sizes = "bwkq", *found = modifier ? strchr(sizes, modifier) : NULL;
    if (modifier && !found) return false;
    fprintf(out, "%%%s", x86_register_names[place->reg][found ? found - sizes : size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3]);
    return true;
}

/** Fills the operands into the assembly. */
static char *fill_asm(CodeGenerator *cg, ASTNode *node, AsmPlace *places) {
    int count = node->data.asm_stmt.operand_count;
    char *code = strdup(node->data.asm_stmt.code), *text = NULL;
    size_t length = 0;
    FILE *out = open_memstream(&text, &length);
    if (!code || !out) error_fatal("Out of memory in code generator");
    codegen_decode_string(node->data.asm_stmt.code, code);
    for (const char *at = code; *at; at++) {
        if (!IS_ARM(cg) && !IS_SH2(cg) && strchr("{|}", *at)) {
            fail(node, "Choosing between dialects with '{' in asm is not supported");
            break;
        }
        if (*at != '%') {
            fputc(*at, out);
            continue;
        }
        at++;
        if (*at == '%') {
            fputc('%', out);
            continue;
        }
        const char *start = at;
        char modifier = isalpha((unsigned char)*at) ? *at++ : 0;
        int index = -1;
        if (isdigit((unsigned char)*at)) {
            char *end;
            long number = strtol(at, &end, 10);
            if (number < count) index = (int)number;
            at = end - 1;
        } else if (*at == '[') {
            size_t name = strcspn(at + 1, "]");
            for (int i = 0; i < count; i++) {
                const char *other = node->data.asm_stmt.operands[i].name;
                if (other && strlen(other) == name && strncmp(other, at + 1, name) == 0) index = i;
            }
            at += name;
            if (*at) at++;
        }
        if (index < 0 || !print_operand(cg, out, &places[index], modifier)) {
            fail(node, "'%%%.12s' in asm is not supported or names no operand", start);
            break;
        }
    }
    fclose(out);
    free(code);
    return text;
}

/** Writes the text of an asm that uses the registers in `reads`. */
static void emit_asm(CodeGenerator *cg, const char *text, uint32_t reads) {
    if (IS_ARM(cg) || IS_SH2(cg)) codegen_emit(cg, "\001asm %u", reads);
    codegen_emit(cg, "    %s", text);
    if (IS_ARM(cg) || IS_SH2(cg)) codegen_emit(cg, "\001end");
}

static void gen_asm(CodeGenerator *cg, ASTNode *node) {
    int count = node->data.asm_stmt.operand_count, outputs = node->data.asm_stmt.output_count;
    AsmOperand *operands = node->data.asm_stmt.operands;
    AsmPlace places[MAX_ASM_OPERANDS] = {0};
    uint32_t changed = 0, reads = 0, writes = 0;
    if (count > MAX_ASM_OPERANDS) {
        fail(node, "Too many operands in asm");
        return;
    }
    for (int i = 0; i < node->data.asm_stmt.clobber_count; i++) {
        if (!add_clobber(cg, node->data.asm_stmt.clobbers[i], &changed)) {
            fail(node, "asm that changes '%s' is not supported", node->data.asm_stmt.clobbers[i]);
        }
    }

    // Registers that were asked for by name come first
    for (int i = 0; i < count; i++) {
        AsmPlace *place = &places[i];
        place->is_output = i < outputs;
        if (!operands[i].value) return;     // already reported
        if (!read_constraint(cg, node, &operands[i], place, outputs)) {
            fail(node, "The asm constraint \"%s\" is not supported here", operands[i].constraint);
            return;
        }
        if (place->kind != ASM_REGISTER || place->reg < 0) continue;
        uint32_t bit = 1u << place->reg;
        if ((changed & bit) || (place->is_output && (writes & bit)) ||
            ((!place->is_output || place->reads) && (reads & bit))) {
            fail(node, "Two parts of this asm need the same register");
            return;
        }
        if (place->is_output) writes |= bit;
        if (!place->is_output || place->reads) reads |= bit;
    }
    static const int arm_order[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, -1};
    static const int x86_order[] = {0, 1, 2, 6, 7, 8, 9, 10, 11, 3, 12, 13, 14, 15, -1};
    static const int sh2_order[] = {1, 2, 3, 4, 5, 6, 7, 0, 8, 9, 10, 11, 12, 13, -1};      // some need r0
    const int *next = IS_ARM(cg) ? arm_order : IS_SH2(cg) ? sh2_order : x86_order;
    uint32_t taken = changed | reads | writes;
    for (int i = 0; i < count; i++) {
        AsmPlace *place = &places[i];
        if (place->kind == ASM_CONSTANT || place->reg >= 0) continue;
        if (place->same_as >= 0) {
            AsmPlace *output = &places[place->same_as];
            if (output->kind != ASM_REGISTER || output->reads || (reads & (1u << output->reg))) {
                fail(node, "This asm operand cannot share a register with output %d", place->same_as);
                return;
            }
            place->reg = output->reg;
            reads |= 1u << place->reg;
            continue;
        }
        while (*next >= 0 && (taken & (1u << *next))) next++;
        if (*next < 0) {
            fail(node, "This asm needs more registers than there are");
            return;
        }
        place->reg = *next;
        taken |= 1u << place->reg;
    }

    // Work out every operand before any register gets its value
    int temporaries = 0;
    for (int i = 0; i < count; i++) {
        AsmPlace *place = &places[i];
        ASTNode *value = operands[i].value;
        if (place->kind == ASM_CONSTANT) continue;
        if (!place->is_output && place->kind == ASM_REGISTER) {
            place->type = gen_value(cg, value);
            if (is_wide(place->type)) fail(node, "A 64-bit asm operand is not supported when generating sh2 code");
            push(cg);
            place->value = temporaries++;
            continue;
        }
        place->type = gen_address(cg, value);
        push(cg);
        place->address = temporaries++;
        if (place->kind == ASM_MEMORY) continue;
        if (is_wide(place->type)) fail(node, "A 64-bit asm operand is not supported when generating sh2 code");
        if (place->type.array || is_record(place->type) || is_function(place->type) || !is_supported(place->type)) {
            fail(node, "An asm operand in a register must be a number or a pointer");
            place->type = make_type(TYPE_INT, 0);
        }
        if (place->reads) emit_load(cg, place->type);
        push(cg);
        place->value = temporaries++;
    }
    const int slot = IS_SH2(cg) ? 4 : 16;
#define TEMP_OFFSET(i) (slot * (temporaries - 1 - (i)))
    int saved[32] = {0};
    uint32_t loaded = 0;
    for (int reg = 0; reg < 32; reg++) {
        if (!(taken & (1u << reg)) || !is_preserved(cg, reg)) continue;
        saved[reg] = add_local(cg, "", make_type(TYPE_LONG, 0), 8)->offset;
        emit_local_address_in(cg, saved[reg], 9, "%rax");
        if (IS_SH2(cg)) codegen_emit(cg, "    mov.l r%d,@r3", reg);
        else if (IS_ARM(cg)) codegen_emit(cg, "    str x%d, [x9]", reg);
        else codegen_emit(cg, "    movq %%%s, (%%rax)", x86_register_names[reg][3]);
    }
    for (int i = 0; i < count; i++) {
        AsmPlace *place = &places[i];
        bool loads = place->kind == ASM_MEMORY || (place->kind == ASM_REGISTER && (!place->is_output || place->reads));
        if (!loads) continue;
        int offset = TEMP_OFFSET(place->kind == ASM_MEMORY ? place->address : place->value);
        loaded |= 1u << place->reg;
        if (IS_SH2(cg)) sh2_stack_load(cg, place->reg, offset);
        else if (IS_ARM(cg)) codegen_emit(cg, "    ldr x%d, [sp, #%d]", place->reg, offset);
        else codegen_emit(cg, "    movq %d(%%rsp), %%%s", offset, x86_register_names[place->reg][3]);
    }

    char *text = fill_asm(cg, node, places);
    if (*text) emit_asm(cg, text, loaded);
    free(text);

    for (int i = 0; i < outputs; i++) {
        if (places[i].kind != ASM_REGISTER) continue;
        int offset = TEMP_OFFSET(places[i].value);
        if (IS_SH2(cg)) {
            if (offset > 60) fail(node, "Too many operands in asm");
            codegen_emit(cg, "    mov.l r%d,@(%d,r15)", places[i].reg, offset);
        } else if (IS_ARM(cg)) codegen_emit(cg, "    str x%d, [sp, #%d]", places[i].reg, offset);
        else codegen_emit(cg, "    movq %%%s, %d(%%rsp)", x86_register_names[places[i].reg][3], offset);
    }
    for (int reg = 0; reg < 32; reg++) {
        if (!saved[reg]) continue;
        emit_local_address_in(cg, saved[reg], 9, "%rax");
        if (IS_SH2(cg)) codegen_emit(cg, "    mov.l @r3,r%d", reg);
        else if (IS_ARM(cg)) codegen_emit(cg, "    ldr x%d, [x9]", reg);
        else codegen_emit(cg, "    movq (%%rax), %%%s", x86_register_names[reg][3]);
    }
    for (int i = 0; i < outputs; i++) {
        if (places[i].kind != ASM_REGISTER) continue;
        int value = TEMP_OFFSET(places[i].value), address = TEMP_OFFSET(places[i].address);
        if (IS_SH2(cg)) {
            sh2_stack_load(cg, 0, value);
            sh2_stack_load(cg, 1, address);
        } else {
            codegen_emit(cg, IS_ARM(cg) ? "    ldr x0, [sp, #%d]" : "    movq %d(%%rsp), %%rax", value);
            codegen_emit(cg, IS_ARM(cg) ? "    ldr x1, [sp, #%d]" : "    movq %d(%%rsp), %%rcx", address);
        }
        emit_store(cg, places[i].type);
    }
#undef TEMP_OFFSET
    emit_reserve_stack(cg, -slot * temporaries);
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

        case AST_FUNCTION_DECLARATION:
            if (node->data.function_decl.body) fail(node, "A function cannot be defined inside another");
            else declare_function(cg, node);
            break;

        case AST_VARIABLE_DECLARATION:
        case AST_VAR_DECL:
            if (node->is_extern) {
                const char *name = node->data.var_decl.name;
                if (node->data.var_decl.initializer) {
                    fail(node, "'%s' is extern here, so it cannot have a value", name);
                } else if (find_variable(cg->host->locals, cg->host->local_count, name)) {
                    fail(node, "Declaring '%s' extern where a local has that name is not supported", name);
                } else {
                    declare_global(cg, node);
                }
                break;
            }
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
                CType from = gen_object(cg, value);
                check_assignable(node, hs->return_type, from, value);
                if (is_record(hs->return_type)) gen_return_record(cg, from.unaligned);
                else emit_convert(cg, from, hs->return_type);
            } else if (!is_void(hs->return_type)) {
                fail(node, "This function must return a value");
            }
            emit_jump(cg, hs->return_label);
            break;
        }

        case AST_IF_STATEMENT: {
            int other = new_label(cg), end = new_label(cg);
            gen_condition(cg, node->data.if_stmt.condition);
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
            gen_condition(cg, node->data.while_stmt.condition);
            emit_jump_if_zero(cg, end);
            if (enter_loop(cg, node, end, start)) {
                gen_stmt(cg, node->data.while_stmt.body);
                hs->loop_depth--;
            }
            emit_jump(cg, start);
            emit_label(cg, end);
            break;
        }

        case AST_DO_STATEMENT: {
            int start = new_label(cg), next = new_label(cg), end = new_label(cg);
            emit_label(cg, start);
            if (enter_loop(cg, node, end, next)) {
                gen_stmt(cg, node->data.while_stmt.body);
                hs->loop_depth--;
            }
            emit_label(cg, next);
            gen_condition(cg, node->data.while_stmt.condition);
            emit_jump_if_zero(cg, end);
            emit_jump(cg, start);
            emit_label(cg, end);
            break;
        }

        case AST_SWITCH_BLOCK:
            gen_switch(cg, node);
            break;

        case AST_LABEL_STATEMENT:
            gen_label(cg, node);
            break;

        case AST_GOTO_STATEMENT: {
            if (!node->data.label_stmt.name) break;     // already reported
            int i = find_label(hs, node->data.label_stmt.name);
            if (hs->labels[i].label < 0) hs->labels[i].label = new_label(cg);
            if (!hs->labels[i].used_by) hs->labels[i].used_by = node;
            emit_jump(cg, hs->labels[i].label);
            break;
        }

        case AST_FOR_STATEMENT: {
            int start = new_label(cg), next = new_label(cg), end = new_label(cg);
            int locals = hs->local_count, stack = hs->stack_size, scope = cg->scope_start;
            ASTNode *init = node->data.for_stmt.init;
            cg->scope_start = locals;
            for (; init && init->type == AST_VAR_DECL; init = init->next_declared) gen_local(cg, init);
            if (init && init->type != AST_STRUCT) gen_expr(cg, init);
            emit_label(cg, start);
            if (node->data.for_stmt.condition) {
                gen_condition(cg, node->data.for_stmt.condition);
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
            int label = !hs->loop_depth ? -1 :
                        (is_break ? hs->break_labels : hs->continue_labels)[hs->loop_depth - 1];
            if (label < 0) {
                fail(node, is_break ? "break used outside a loop or switch" : "continue used outside a loop");
                break;
            }
            emit_jump(cg, label);
            break;
        }

        case AST_ASM_STATEMENT: {
            if (node->data.asm_stmt.has_operands) {
                gen_asm(cg, node);
                break;
            }
            char *code = strdup(node->data.asm_stmt.code);
            if (!code) error_fatal("Out of memory in code generator");
            codegen_decode_string(node->data.asm_stmt.code, code);
            emit_asm(cg, code, ~0u);
            free(code);
            break;
        }

        default:
            fail(node, "%s is not supported when generating %s code",
                 ast_node_type_to_string(node->type), cpu_name(cg));
            break;
    }
}

/** Keeps the argument registers in memory for va_arg, as each platform lays them out. */
static void save_argument_registers(CodeGenerator *cg) {
    HostState *hs = cg->host;
    if (IS_ARM(cg) && IS_MACOS(cg)) return;     // they are all on the stack there
    // First the integer registers, then the 16-byte vector ones
    int registers = IS_ARM(cg) ? 8 : 6;
    CType area = {TYPE_LONG, 0, registers + 16, NULL, false};
    hs->saved_registers = add_local(cg, "", area, 16)->offset;
    if (IS_ARM(cg)) {
        emit_local_address_in(cg, hs->saved_registers, 9, "");
        for (int i = 0; i < 8; i += 2) codegen_emit(cg, "    stp x%d, x%d, [x9, #%d]", i, i + 1, i * 8);
        for (int i = 0; i < 8; i += 2) {
            codegen_emit(cg, "    stp q%d, q%d, [x9, #%d]", i, i + 1, 64 + i * 16);
        }
        return;
    }
    static const char *names[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
    for (int i = 0; i < 6; i++) codegen_emit(cg, "    movq %s, -%d(%%rbp)", names[i], hs->saved_registers - i * 8);
    int none = new_label(cg);       // al says whether the caller used any
    codegen_emit(cg, "    testb %%al, %%al");
    codegen_emit(cg, "    je %s%d", label_prefix(cg), none);
    for (int i = 0; i < 8; i++) codegen_emit(cg, "    movaps %%xmm%d, -%d(%%rbp)", i, hs->saved_registers - 48 - i * 16);
    emit_label(cg, none);
}

/**
 * Makes the parameters of an SH-2 function known. The function starts by
 * putting the ones in registers right below those on the stack, so that all
 * of them are in one row, as va_arg needs.
 */
static void declare_sh2_parameters(CodeGenerator *cg, ASTNode *node, CType *types) {
    HostState *hs = cg->host;
    int at = 0;
    for (int i = 0; i < node->data.function_decl.parameter_count; i++) {
        const char *param = node->data.function_decl.parameters[i]->data.parameter.name;
        int size = scalar_size(types[i]);
        if (is_record(types[i]) && type_align(types[i]) > 4) {
            fail(node, "Passing a struct aligned to more than 4 bytes is not supported");
        }
        hs->locals = grow(hs->locals, hs->local_count, &hs->local_cap, sizeof(Variable));
        Variable *var = &hs->locals[hs->local_count++];
        *var = (Variable){0};
        var->name = strdup(param ? param : "");
        var->type = types[i];
        var->offset = -(SH2_FRAME_LINKS + at + (size < 4 ? 4 - size : 0));
        at += (size + 3) / 4 * 4;
    }
    hs->named_stack = at;
}

/** Writes an SH-2 function around its body. */
static void finish_sh2_function(CodeGenerator *cg, const char *body, size_t body_size) {
    HostState *hs = cg->host;
    int words = hs->is_variadic || hs->named_stack > 16 ? 4 : hs->named_stack / 4;
    char *code = NULL;
    size_t size = 0;
    FILE *output = cg->output_file;
    cg->output_file = open_memstream(&code, &size);
    if (!cg->output_file) error_fatal("Out of memory in code generator");
    for (int i = words - 1; i >= 0; i--) codegen_emit(cg, "    mov.l r%d,@-r15", 4 + i);
    codegen_emit(cg, "    mov.l r14,@-r15");
    codegen_emit(cg, "    sts.l pr,@-r15");
    codegen_emit(cg, "    mov r15,r14");
    sh2_reserve_stack(cg, (hs->max_stack_size + 3) & ~3);
    fwrite(body, 1, body_size, cg->output_file);
    codegen_emit(cg, "    mov r14,r15");
    codegen_emit(cg, "    lds.l @r15+,pr");
    if (words) {
        codegen_emit(cg, "    mov.l @r15+,r14");
        codegen_emit(cg, "\001return add #%d,r15", 4 * words);
    } else {
        codegen_emit(cg, "\001return mov.l @r15+,r14");
    }
    fclose(cg->output_file);
    cg->output_file = output;
    if (!error_has_errors()) hs->sh2_helpers |= sh2_lay_out(output, code, size, &cg->label_counter);
    free(code);
}

static void gen_function(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    const char *name = node->data.function_decl.name;
    int params = node->data.function_decl.parameter_count;

    hs->return_type = node_type(node, node->data.function_decl.return_type);
    if (!is_supported(hs->return_type) ||
        (is_record(hs->return_type) && !hs->return_type.record->complete)) {
        fail(node, "The return type of '%s' is not supported", name);
        return;
    }
    if (params > MAX_CALL_ARGS) {
        fail(node, "'%s' has too many parameters", name);
        return;
    }
    hs->in_function = true;
    hs->stack_size = hs->max_stack_size = 0;
    hs->loop_depth = 0;
    hs->current_switch = NULL;
    hs->function_name = name;
    hs->return_label = new_label(cg);
    cg->scope_start = 0;

    // Generate the body first: the frame size is only known afterwards.
    char *body = NULL;
    size_t body_size = 0;
    FILE *output = cg->output_file;
    cg->output_file = open_memstream(&body, &body_size);
    if (!cg->output_file) error_fatal("Out of memory in code generator");

    CType types[MAX_CALL_ARGS];
    for (int i = 0; i < params; i++) {
        ASTNode *param = node->data.function_decl.parameters[i];
        types[i] = param_type(param);
        const char *param_name = param->data.parameter.name ? param->data.parameter.name : "";
        if (!is_supported(types[i]) || is_void(types[i]) ||
                   (is_record(types[i]) && !types[i].record->complete)) {
            fail(node, "The type of parameter '%s' is not supported", param_name);
        } else {
            for (int j = 0; j < i; j++) {
                const char *other = node->data.function_decl.parameters[j]->data.parameter.name;
                if (other && strcmp(other, param_name) == 0) {
                    fail(node, "Parameter '%s' is declared twice", other);
                }
            }
            continue;
        }
        types[i] = make_type(TYPE_INT, 0);
    }

    const CType address = make_type(TYPE_VOID, 1);
    hs->is_variadic = node->is_variadic;
    if (IS_SH2(cg)) {
        declare_sh2_parameters(cg, node, types);
        if (is_record(hs->return_type) && sh2_register_kind(hs->return_type) < 2) {
            hs->return_slot = add_local(cg, "", address, 4)->offset;
            sh2_frame_address(cg, 0, hs->return_slot);
            codegen_emit(cg, "    mov.l r2,@r0");
        }
        params = 0;         // there is nothing left to do for them
    }
    bool in_memory = !IS_SH2(cg) && is_returned_in_memory(cg, hs->return_type);
    if (hs->is_variadic && !IS_SH2(cg)) save_argument_registers(cg);
    if (in_memory) {
        hs->return_slot = add_local(cg, "", address, 8)->offset;
        emit_local_address_in(cg, hs->return_slot, 9, "%rax");
        EMIT(cg, "str x8, [x9]", "movq %rdi, (%rax)");
    }
    ArgPlace places[MAX_CALL_ARGS];
    int offsets[MAX_CALL_ARGS], slots[MAX_CALL_ARGS];
    ArgRegisters used = {in_memory && !IS_ARM(cg), 0};
    int named_stack = place_arguments(cg, node, types, params, params, &used, places);
    if (!IS_SH2(cg)) hs->named_stack = named_stack;
    hs->named_registers = used.integers;
    hs->named_vectors = used.vectors;

    // First save every register, as copying a struct needs some of them.
    for (int i = 0; i < params; i++) {
        const char *param = node->data.function_decl.parameters[i]->data.parameter.name;
        CType type = types[i];
        offsets[i] = add_local(cg, param ? param : "", type, 0)->offset;
        slots[i] = offsets[i];
        if (places[i].count < 0) continue;
        if (places[i].by_address) slots[i] = add_local(cg, "", address, 8)->offset;
        if (IS_ARM(cg)) emit_local_address_in(cg, slots[i], 9, "");
        for (int j = 0; j < places[i].count; j++) {
            emit_piece(cg, places[i].pieces[j], false, false, "x9", "%rbp", IS_ARM(cg) ? 0 : -slots[i]);
        }
    }
    for (int i = 0; i < params; i++) {
        CType type = types[i];
        if (places[i].count >= 0 && !places[i].by_address) continue;
        if (places[i].count >= 0) {
            emit_local_address(cg, slots[i]);
        } else {
            // The caller's stack arguments start above the saved fp and return address.
            EMIT(cg, "mov x0, x29", "movq %rbp, %rax");
            emit_add_offset(cg, 16 + places[i].offset);
        }
        if (places[i].by_address) emit_load(cg, address);
        else if (!is_record(type)) emit_load(cg, type);
        emit_local_address_in(cg, offsets[i], 1, "%rcx");
        if (is_record(type)) emit_copy(cg, type);
        else emit_store(cg, type);
    }

    ASTNode *block = node->data.function_decl.body;
    for (int i = 0; i < block->data.compound_stmt.statement_count; i++) {
        gen_stmt(cg, block->data.compound_stmt.statements[i]);
    }
    leave_scope(hs, 0, 0);
    while (hs->label_count > 0) {
        int i = --hs->label_count;
        if (!hs->labels[i].defined) fail(hs->labels[i].used_by, "There is no label called '%s'", hs->labels[i].name);
        free(hs->labels[i].name);
    }
    hs->in_function = false;
    emit_const(cg, 0);      // falling off the end of main returns 0
    emit_label(cg, hs->return_label);
    if (is_floating(hs->return_type)) emit_move_bits(cg, false, hs->return_type.base, true);
    fclose(cg->output_file);
    cg->output_file = output;

    const char *section = NULL;
    for (int i = 0; i < hs->function_count; i++) {
        ASTNode *other = hs->functions[i];
        if (other->section && strcmp(other->data.function_decl.name, name) == 0) section = other->section;
    }
    int frame = (hs->max_stack_size + 15) & ~15;
    codegen_emit(cg, "");
    if (section) emit_section(cg, node, section, true);
    if (!node->is_static && (IS_MACOS(cg) || !node->is_weak)) codegen_emit(cg, ".globl %s%s", sym_prefix(cg), name);
    if (node->is_weak) codegen_emit(cg, "%s %s%s", IS_MACOS(cg) ? ".weak_definition" : ".weak", sym_prefix(cg), name);
    codegen_emit(cg, ".p2align %d", IS_ARM(cg) || IS_SH2(cg) ? 2 : 4);
    if (!IS_MACOS(cg)) codegen_emit(cg, ".type %s%s, %%function", sym_prefix(cg), name);
    codegen_emit(cg, "%s%s:", sym_prefix(cg), name);
    if (IS_SH2(cg)) {
        finish_sh2_function(cg, body, body_size);
        free(body);
        if (section) codegen_emit(cg, ".text");
        return;
    }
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
    if (IS_ARM(cg) && !error_has_errors()) {
        ArmResult result = {0};
        if (is_record(hs->return_type)) result = (ArmResult){8, true, 0xf};
        else if (is_floating(hs->return_type)) result.vectors = 1;
        else if (!is_void(hs->return_type)) result.size = scalar_size(hs->return_type) == 8 ? 8 : 4;
        arm_tidy(cg->output_file, body, body_size, frame, &cg->label_counter, label_prefix(cg), result);
    } else {
        fwrite(body, 1, body_size, cg->output_file);
    }
    free(body);
    if (IS_ARM(cg)) {
        codegen_emit(cg, "    mov sp, x29");
        codegen_emit(cg, "    ldp x29, x30, [sp], #16");
        codegen_emit(cg, "    ret");
    } else {
        codegen_emit(cg, "    movq %%rbp, %%rsp");
        codegen_emit(cg, "    popq %%rbp");
        codegen_emit(cg, "    retq");
    }
    if (section) codegen_emit(cg, ".text");
}

// ---------------------------------------------------------------------------
// Data
// ---------------------------------------------------------------------------

static void emit_bytes(CodeGenerator *cg, const char *bytes, int count) {
    for (int i = 0; i < count; i++) {
        codegen_emit(cg, "    .byte %d", (unsigned char)bytes[i]);
    }
}

/** Finds which part of which global an lvalue with a constant address is. */
static bool const_lvalue(CodeGenerator *cg, ASTNode *node, const char **symbol, long *offset, CType *type) {
    HostState *hs = cg->host;
    if (node->type == AST_IDENTIFIER) {
        Variable *var = find_variable(hs->locals, hs->local_count, node->data.identifier.name);
        if (var && !var->static_index) return false;
        ASTNode *func = var ? NULL : find_function(hs, node->data.identifier.name);
        if (func) {
            func->is_used = true;
            *symbol = func->data.function_decl.name;
            *offset = 0;
            *type = function_type(func);
            return true;
        }
        var = var ? &hs->globals[var->static_index - 1] :
                    find_variable(hs->globals, hs->global_count, node->data.identifier.name);
        if (!var) return false;
        var->is_used = true;
        *symbol = var->name;
        *offset = 0;
        *type = var->type;
        return true;
    }
    if (node->type == AST_MEMBER_ACCESS && node->data.binary_expr.operator == TOKEN_DOT) {
        if (!const_lvalue(cg, node->data.binary_expr.left, symbol, offset, type) || !is_record(*type)) return false;
        RecordField *field = find_field(type->record, node->data.binary_expr.right->data.identifier.name, offset);
        if (field) *type = field_type(field);
        return field != NULL;
    }
    long index;
    DataType index_type;
    if (node->type == AST_ARRAY_ACCESS &&
        const_lvalue(cg, node->data.array_access.array_expr, symbol, offset, type) && type->array &&
        const_value(cg, codegen_char_is_unsigned(cg->target), node->data.array_access.index_expr,
                    &index, &index_type)) {
        *type = element_type(*type);
        *offset += index * object_size(*type);
        return true;
    }
    return false;
}

/** Evaluates a pointer to a global, such as &table[2] or the name of an array. */
static bool const_address(CodeGenerator *cg, ASTNode *node, const char **symbol, long *offset, CType *type) {
    if (node->type == AST_ADDRESS_OF) {
        if (!const_lvalue(cg, node->data.address_of.operand, symbol, offset, type)) return false;
        *type = address_type(cg, *type);
        return true;
    }
    if (node->type == AST_CAST_EXPR && node->pointer_depth) {
        if (!const_address(cg, node->data.cast_expr.operand, symbol, offset, type)) return false;
        *type = node_type(node, node->data.cast_expr.target_type);
        return true;
    }
    long count;
    DataType count_type;
    if (node->type == AST_BINARY_OP &&
        (node->data.binary_expr.operator == TOKEN_PLUS || node->data.binary_expr.operator == TOKEN_MINUS)) {
        if (!const_address(cg, node->data.binary_expr.left, symbol, offset, type) ||
            !const_value(cg, codegen_char_is_unsigned(cg->target), node->data.binary_expr.right,
                         &count, &count_type) || !pointee_size(*type)) return false;
        if (node->data.binary_expr.operator == TOKEN_MINUS) count = -count;
        *offset += count * pointee_size(*type);
        return true;
    }
    if (!const_lvalue(cg, node, symbol, offset, type) || !(type->array || is_function(*type))) return false;
    *type = decay(*type);
    return true;
}

/** Writes one value of an initializer. The SH-2's assembler wants to know if it is not aligned. */
static void emit_global_value(CodeGenerator *cg, ASTNode *node, CType type, ASTNode *init, bool unaligned) {
    const char *address_directive = !IS_SH2(cg) ? ".quad" : unaligned ? ".ualong" : ".long";
    HostState *hs = cg->host;
    bool char_unsigned = codegen_char_is_unsigned(cg->target);
    long value;
    Constant constant;
    const char *symbol;
    CType pointer;
    ASTNode *number = init;
    while (type.ptr && number->type == AST_CAST_EXPR && number->pointer_depth) {
        number = number->data.cast_expr.operand;      // (char *)0x1000
    }

    if (init->type == AST_STRING_LITERAL && type.ptr == 1 && data_type_size(type.base) == 1) {
        hs->strings = grow(hs->strings, hs->string_count, &hs->string_cap, sizeof(char *));
        hs->strings[hs->string_count] = strdup(init->data.string.value);
        codegen_emit(cg, "    %s %sstr%d", address_directive, label_prefix(cg), hs->string_count++);
    } else if (is_supported(type) && !is_record(type) &&
               const_number(cg, char_unsigned, number, &constant) &&
               (type.ptr ? !is_floating_base(constant.type) && (constant.value == 0 || number != init) :
                           convert_constant(char_unsigned, &constant, type.base))) {
        static const char *aligned_directives[] = {".byte", ".short", ".long", ".quad"};
        static const char *unaligned_directives[] = {".byte", ".uaword", ".ualong"};
        const char **directives = IS_SH2(cg) && unaligned ? unaligned_directives : aligned_directives;
        value = constant.value;
        if (is_floating(type)) {
            uint32_t half;
            float small = (float)constant.number;
            memcpy(&half, &small, sizeof(half));
            memcpy(&value, &constant.number, sizeof(value));
            if (type.base == TYPE_FLOAT) value = half;
        }
        if (is_wide(type)) {        // the high half is first
            codegen_emit(cg, "    %s %ld", directives[2], value >> 32 & 0xffffffff);
            codegen_emit(cg, "    %s %ld", directives[2], value & 0xffffffff);
            return;
        }
        codegen_emit(cg, "    %s %ld", directives[size_shift(scalar_size(type))], value);
    } else if (type.ptr && const_address(cg, init, &symbol, &value, &pointer)) {
        codegen_emit(cg, "    %s %s%s + %ld", address_directive, sym_prefix(cg), symbol, value);
    } else {
        fail(node, "The initializer of global '%s' is not a constant kcc can evaluate",
             node->data.var_decl.name);
    }
}

/** Switches to the section that an attribute names. */
static void emit_section(CodeGenerator *cg, ASTNode *node, const char *section, bool is_code) {
    bool valid = *section != '\0';
    for (const char *c = section; *c; c++) {
        if (!isalnum((unsigned char)*c) && !strchr("._$-,", *c)) valid = false;
    }
    // On macOS it is "segment,section"; elsewhere there is only a name
    if (!valid || !strchr(section, ',') != !IS_MACOS(cg)) {
        fail(node, "'%s' is not a section name for this target", section);
        return;
    }
    if (IS_MACOS(cg)) {
        codegen_emit(cg, ".section %s%s", section, is_code ? ",regular,pure_instructions" : "");
        return;
    }
    bool is_text = is_code || strncmp(section, ".text", 5) == 0;
    codegen_emit(cg, ".section %s,\"%s\",%%%s", section,
                 is_text ? "ax" : strncmp(section, ".rodata", 7) == 0 ? "a" : "aw",
                 strncmp(section, ".bss", 4) == 0 ? "nobits" : "progbits");
}

static void gen_global(CodeGenerator *cg, ASTNode *node, Variable *var) {
    CType type = var->type;
    ASTNode *init = node->data.var_decl.initializer;
    const char *name = var->name;
    int align = var->align > type_align(type) ? var->align : type_align(type);
    if (align < pointer_size()) align = pointer_size();
    bool in_bss = !init && !IS_MACOS(cg) && !var->section;      // takes no space in the file

    codegen_emit(cg, "");
    if (in_bss) codegen_emit(cg, ".bss");
    if (var->section) emit_section(cg, node, var->section, false);
    if (!var->is_static && (IS_MACOS(cg) || !var->is_weak)) codegen_emit(cg, ".globl %s%s", sym_prefix(cg), name);
    if (var->is_weak) codegen_emit(cg, "%s %s%s", IS_MACOS(cg) ? ".weak_definition" : ".weak", sym_prefix(cg), name);
    codegen_emit(cg, ".p2align %d", size_shift(align));
    codegen_emit(cg, "%s%s:", sym_prefix(cg), name);

    InitList list = {0};
    if (init) list_initializer(cg, &list, type, init);
    // Designators can give the values in any order; the file needs them sorted.
    for (int i = 1; i < list.count; i++) {
        InitItem item = list.items[i];
        int j = i;
        for (; j > 0 && list.items[j - 1].offset > item.offset; j--) list.items[j] = list.items[j - 1];
        list.items[j] = item;
    }
    long at = 0;
    for (int i = 0; i < list.count; i++) {
        InitItem *item = &list.items[i];
        if (item->offset > at) codegen_emit(cg, "    .zero %ld", item->offset - at);
        at = item->offset;
        if (item->type.array) {
            char *bytes = strdup(item->value->data.string.value);
            int length = codegen_decode_string(item->value->data.string.value, bytes);
            if (length > item->type.array) length = item->type.array;
            emit_bytes(cg, bytes, length);
            free(bytes);
            at += length;
        } else {
            emit_global_value(cg, node, item->type, item->value, item->offset % type_align(item->type) != 0);
            at += scalar_size(item->type);
        }
    }
    free(list.items);
    if (object_size(type) > at) codegen_emit(cg, "    .zero %ld", object_size(type) - at);
    if (in_bss || var->section) codegen_emit(cg, ".data");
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
    free(hs->labels);
    free(hs->globals);
    free(hs->functions);
    free(hs->strings);
    free(hs->warned);
    type_free_all(hs->types);
}

/**
 * Checks a function that is not needed in the output, by generating it and
 * throwing the code away.
 */
static void check_function(CodeGenerator *cg, ASTNode *node) {
    HostState *hs = cg->host;
    FILE *output = cg->output_file;
    char *text = NULL;
    size_t length = 0;
    int strings = hs->string_count;
    FILE *static_data = hs->static_data;
    cg->output_file = hs->static_data = open_memstream(&text, &length);
    if (!cg->output_file) error_fatal("Out of memory in code generator");
    gen_function(cg, node);
    fclose(cg->output_file);
    hs->static_data = static_data;
    free(text);
    cg->output_file = output;
    while (hs->string_count > strings) free(hs->strings[--hs->string_count]);
}

/**
 * Generates every function that belongs in the output. A static inline one is
 * left out if nothing calls it, as it may call things that don't exist. One
 * that is only declared inline gets its code from another file (C99, 6.7.4).
 */
static void gen_functions(CodeGenerator *cg, ASTNode **decls, int count) {
    enum { NONE, WANTED, IF_USED, CHECK };
    int *todo = calloc((size_t)count + 1, sizeof(int));
    if (!todo) error_fatal("Out of memory in code generator");
    for (int i = 0; i < count; i++) {
        if (decls[i]->type != AST_FUNCTION_DECLARATION || !decls[i]->data.function_decl.body) continue;
        bool all_inline = true, any_inline = false;
        for (int j = 0; j < count; j++) {
            if (decls[j]->type != AST_FUNCTION_DECLARATION ||
                strcmp(decls[j]->data.function_decl.name, decls[i]->data.function_decl.name) != 0) continue;
            if (!decls[j]->is_inline || decls[j]->is_extern) all_inline = false;
            if (decls[j]->is_inline) any_inline = true;
            decls[i]->is_weak |= decls[j]->is_weak;
        }
        todo[i] = decls[i]->is_static ? (any_inline && !decls[i]->is_used ? IF_USED : WANTED) :
                  all_inline ? CHECK : WANTED;
    }
    for (int i = 0; i < count; i++) {
        if (todo[i] != WANTED) continue;
        gen_function(cg, decls[i]);
        todo[i] = NONE;
    }
    for (bool found = true; found; ) {
        found = false;
        for (int i = 0; i < count; i++) {
            if (todo[i] != IF_USED || !decls[i]->is_used) continue;
            gen_function(cg, decls[i]);
            todo[i] = NONE;
            found = true;
        }
    }
    for (int i = 0; i < count; i++) {
        if (todo[i] != NONE) check_function(cg, decls[i]);
    }
    free(todo);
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
            declare_function(cg, decl);
        } else if (decl->type == AST_VAR_DECL || decl->type == AST_VARIABLE_DECLARATION) {
            declare_global(cg, decl);
        } else if (decl->type != AST_STRUCT && decl->type != AST_UNION &&
                   decl->type != AST_ENUM && decl->type != AST_TYPEDEF) {
            // Type definitions generate no code; anything else needs support.
            fail(decl, "%s is not supported when generating %s code",
                 ast_node_type_to_string(decl->type), cpu_name(cg));
        }
    }

    codegen_emit(cg, "%s Generated by KCC v%s for %s-%s", IS_ARM(cg) ? "//" : IS_SH2(cg) ? "!" : "#", KCC_VERSION,
                 cpu_name(cg), IS_MACOS(cg) ? "macos" :
                 cg->target.platform == KCC_PLATFORM_LINUX ? "linux" : "bare-metal");
    if (IS_MACOS(cg)) codegen_emit(cg, ".build_version macos, 11, 0");
    codegen_emit(cg, ".text");
    char *static_data = NULL;
    size_t static_size = 0;
    hs->static_data = open_memstream(&static_data, &static_size);
    if (!hs->static_data) error_fatal("Out of memory in code generator");

    // The data comes later in the file, but it can use functions that would be left out
    char *data = NULL;
    size_t data_size = 0;
    FILE *output = cg->output_file;
    cg->output_file = open_memstream(&data, &data_size);
    if (!cg->output_file) error_fatal("Out of memory in code generator");
    for (int i = 0; i < count; i++) {
        if (decls[i]->type != AST_VAR_DECL && decls[i]->type != AST_VARIABLE_DECLARATION) continue;
        Variable *var = find_variable(hs->globals, hs->global_count, decls[i]->data.var_decl.name);
        if (var && var->definition == decls[i]) gen_global(cg, decls[i], var);
    }
    fclose(cg->output_file);
    cg->output_file = output;

    gen_functions(cg, decls, count);
    fclose(hs->static_data);

    codegen_emit(cg, "");
    codegen_emit(cg, ".data");
    fwrite(static_data, 1, static_size, cg->output_file);
    fwrite(data, 1, data_size, cg->output_file);
    free(static_data);
    free(data);

    // Lets the linker leave out weak symbols that no file defines
    const char *weak = IS_MACOS(cg) ? ".weak_reference" : ".weak";
    for (int i = 0; i < hs->global_count; i++) {
        Variable *var = &hs->globals[i];
        if (var->is_weak && var->is_used && !var->definition) {
            codegen_emit(cg, "%s %s%s", weak, sym_prefix(cg), var->name);
        }
    }
    for (int i = 0; i < hs->function_count; i++) {
        const char *name = hs->functions[i]->data.function_decl.name;
        ASTNode *func = find_function(hs, name);
        if (func == hs->functions[i] && func->is_weak && func->is_used && !func->data.function_decl.body) {
            codegen_emit(cg, "%s %s%s", weak, sym_prefix(cg), name);
        }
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
    if (IS_SH2(cg)) sh2_write_helpers(cg, hs->sh2_helpers);
    if (!IS_MACOS(cg) && !IS_SH2(cg)) codegen_emit(cg, ".section .note.GNU-stack,\"\",%%progbits");

    free_state(hs);
    cg->host = NULL;
    return error_count() == errors_before && !ferror(cg->output_file);
}
