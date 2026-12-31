// Shortens the arm64 code of one function.
//
// The generator evaluates every expression in x0 and keeps other values on the
// stack. That is simple and safe, but long. This turns its text into a list of
// instructions, removes what isn't needed, and writes the rest:
//
//   tidy_jumps      jumps to the next line, jumps to jumps, code nothing reaches
//   use_registers   values pushed and popped with no call in between
//   forward         known constants, copies and addresses inside a block
//   combine         an instruction whose only use can include it
//   remove_unused   results that nothing reads, and needless extensions
//
// Reads and writes of memory are never removed, joined or moved, as they can be
// a device's. Only reads of the function's own frame can go. Anything that
// isn't recognized is left alone, and nothing is assumed about it.

#include "arm_tidy.h"
#include "error.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { FP = 29, SP = 31, ZR = 32, NONE = -1 };

#define BIT(r) (1u << (r))
#define CALL_CHANGES 0x4003ffffu        // x0 to x17, and x30

typedef enum {
    OP_DELETED,
    OP_OTHER,       // text with known registers
    OP_ASM,         // inline assembly, or something unknown
    OP_LABEL,
    OP_JUMP,
    OP_JUMP_IF,     // cond
    OP_JUMP_ZERO,   // rn; cond is COND_EQ for cbz and COND_NE for cbnz
    OP_CALL,
    OP_PUSH,
    OP_POP,
    OP_MOVE_SP,     // sp += imm
    OP_CONST,       // rd = imm
    OP_MOVE,        // rd = rn
    OP_EXTEND,      // rd = the low `size` bytes of rn, signed or not
    OP_BINARY,      // rd = rn (kind) rm << shift, or imm if rm is NONE
    OP_MULTIPLY_ADD,// rd = ra + rn * rm, or ra - rn * rm if is_signed
    OP_SYMBOL,      // rd = text + imm
    OP_PAGE,        // rd = the page of text + imm
    OP_LOAD,        // rd = [rn + imm], [rn + rm << shift] or [rn + the rest of text + imm]
    OP_STORE,
    OP_COMPARE,     // rn with rm or imm
    OP_SET,         // rd = cond
    OP_TO_VECTOR,   // d/s rd = rn
    OP_FROM_VECTOR, // rd = d/s rn
} Op;

typedef enum { ADD, SUB, MUL, AND, ORR, EOR, LSL, LSR, ASR, SDIV, UDIV, KIND_COUNT } Kind;
static const char *const kind_names[] = {"add", "sub", "mul", "and", "orr", "eor", "lsl", "lsr", "asr", "sdiv", "udiv"};

// Each even condition is the opposite of the odd one after it
static const char *const cond_names[] = {"eq", "ne", "lo", "hs", "mi", "pl", "hi", "ls", "ge", "lt", "gt", "le"};
enum { COND_EQ, COND_NE, COND_LO, COND_HS, COND_MI, COND_PL, COND_HI, COND_LS, COND_GE, COND_LT, COND_GT, COND_LE, COND_COUNT };

typedef struct {
    Op op;
    Kind kind;
    int cond;
    int rd, rn, rm, ra;     // registers, or NONE
    long imm;
    int shift;
    int size;               // bytes, for a load, store, extension or vector move
    bool is_signed;
    bool is_vector;         // rd of a load or store
    bool narrow;            // compares 32 bits
    int label;
    int align;              // of a symbol
    int depth;              // bytes pushed before this instruction
    char *text;
    uint32_t reads, reads_narrow, writes;       // for OP_OTHER, OP_ASM and OP_CALL
    uint32_t reads_vector, writes_vector;
    bool reads_flags, writes_flags, is_pure;
} Ins;

/**
 * What is still needed later. A register is in needs[0] if its lowest byte is,
 * in needs[1] for the second byte, [2] for the next two and [3] for the rest.
 */
typedef struct {
    uint32_t needs[4];
    uint32_t vectors;
    bool flags;
} Live;

typedef struct {
    Ins *list;
    int count, cap;
    Live *after;            // for each instruction, once find_live has run
    int *places;            // where each label is
    int label_cap;
    int frame;
    int *next_label;
    const char *prefix;
    ArmResult result;
    bool changed;
    bool odd_stack;         // something uses the stack pointer in a way that isn't understood
} Code;

static void *checked(void *memory) {
    if (!memory) error_fatal("Out of memory in code generator");
    return memory;
}

static Ins *append(Code *code, Op op) {
    if (code->count == code->cap) {
        code->cap = code->cap ? code->cap * 2 : 256;
        code->list = checked(realloc(code->list, (size_t)code->cap * sizeof(Ins)));
    }
    Ins *ins = &code->list[code->count++];
    *ins = (Ins){0};
    ins->op = op;
    ins->rd = ins->rn = ins->rm = ins->ra = NONE;
    return ins;
}

static void delete_ins(Code *code, Ins *ins) {
    free(ins->text);
    ins->text = NULL;
    ins->op = OP_DELETED;
    code->changed = true;
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

typedef struct {
    char name[16];
    char args[6][160];
    int count;
} Line;

/** Splits "    ldr x0, [x1, #8]" into its name and "x0", "x1", "#8", noting brackets and "!". */
static bool split_line(const char *text, Line *line, bool *writes_back) {
    *line = (Line){0};
    *writes_back = strchr(text, '!') != NULL || strstr(text, "], ") != NULL;
    while (*text == ' ') text++;
    size_t length = strcspn(text, " ");
    if (!length || length >= sizeof(line->name)) return false;
    memcpy(line->name, text, length);
    text += length;
    while (*text) {
        while (*text == ' ' || *text == ',') text++;
        if (!*text) break;
        length = strcspn(text, ",");
        if (line->count == 6 || length >= sizeof(line->args[0])) return false;
        char *arg = line->args[line->count++];
        for (size_t i = 0; i < length; i++) {
            if (text[i] != '[' && text[i] != ']' && text[i] != '!') *arg++ = text[i];
        }
        *arg = '\0';
        text += length;
    }
    return true;
}

/** Reads a register's name. `kind` is x, w, d, s or q. */
static int read_register(const char *text, char *kind) {
    if (strcmp(text, "sp") == 0) { *kind = 'x'; return SP; }
    if (strcmp(text, "xzr") == 0 || strcmp(text, "wzr") == 0) { *kind = text[0]; return ZR; }
    if (!strchr("xwdsq", text[0]) || !isdigit((unsigned char)text[1])) return NONE;
    char *end;
    long number = strtol(text + 1, &end, 10);
    if (*end || number > 31) return NONE;
    *kind = text[0];
    return (int)number;
}

static bool read_number(const char *text, long *value) {
    char *end;
    if (*text != '#') return false;
    *value = (long)strtoul(text + 1, &end, 0);
    return *end == '\0' && end != text + 1;
}

static int find_name(const char *const *names, int count, const char *name) {
    for (int i = 0; i < count; i++) {
        if (strcmp(names[i], name) == 0) return i;
    }
    return NONE;
}

static bool read_label(Code *code, const char *text, int *label) {
    size_t length = strlen(code->prefix);
    if (strncmp(text, code->prefix, length) != 0 || !isdigit((unsigned char)text[length])) return false;
    char *end;
    long number = strtol(text + length, &end, 10);
    if (*end) return false;
    *label = (int)number;
    return true;
}

/** Reads one of the instructions this file knows well. Returns false for any other. */
static bool read_known(Code *code, const Line *line, bool writes_back) {
    const char *name = line->name;
    int r[6];
    char k[6] = {0};
    long value = 0;
    for (int i = 0; i < line->count; i++) r[i] = read_register(line->args[i], &k[i]);
    int count = line->count, label;
    Ins *last = code->count ? &code->list[code->count - 1] : NULL;
    bool all_x = true;
    for (int i = 0; i < count; i++) all_x &= r[i] == NONE || k[i] == 'x';

    if (count == 1 && strcmp(name, "b") == 0 && read_label(code, line->args[0], &label)) {
        append(code, OP_JUMP)->label = label;
        return true;
    }
    if (count == 1 && strncmp(name, "b.", 2) == 0 && read_label(code, line->args[0], &label)) {
        int cond = find_name(cond_names, COND_COUNT, name + 2);
        if (cond == NONE) return false;
        Ins *ins = append(code, OP_JUMP_IF);
        ins->cond = cond;
        ins->label = label;
        return true;
    }
    if (count == 2 && (strcmp(name, "cbz") == 0 || strcmp(name, "cbnz") == 0) && k[0] == 'x' &&
        read_label(code, line->args[1], &label)) {
        Ins *ins = append(code, OP_JUMP_ZERO);
        ins->cond = name[2] == 'z' ? COND_EQ : COND_NE;
        ins->rn = r[0];
        ins->label = label;
        return true;
    }

    // Loads and stores
    bool load = strncmp(name, "ldr", 3) == 0, store = strncmp(name, "str", 3) == 0;
    if ((load || store) && count >= 2 && r[0] != NONE && r[1] != NONE && k[0] != 'q') {
        if (count == 3 && !read_number(line->args[2], &value)) return false;
        if (count > 3) return false;
        const char *suffix = name + 3;
        bool is_signed = load && *suffix == 's';
        if (is_signed) suffix++;
        int size = *suffix == 'b' ? 1 : *suffix == 'h' ? 2 : *suffix == 'w' ? 4 : k[0] == 'x' || k[0] == 'd' ? 8 : 4;
        if (is_signed && k[0] != 'x') return false;
        if (writes_back) {
            if (r[1] != SP || size != 8 || k[0] != 'x' || labs(value) != 16 || (value < 0) != store) return false;
            Ins *ins = append(code, store ? OP_PUSH : OP_POP);
            if (store) ins->rn = r[0];
            else ins->rd = r[0];
            return true;
        }
        Ins *ins = append(code, load ? OP_LOAD : OP_STORE);
        ins->rd = r[0];
        ins->rn = r[1];
        ins->imm = value;
        ins->size = size;
        ins->is_signed = is_signed;
        ins->is_vector = k[0] == 'd' || k[0] == 's';
        return true;
    }
    if (writes_back) return false;

    if (count >= 2 && (strcmp(name, "movz") == 0 || strcmp(name, "movk") == 0) && k[0] == 'x' &&
        read_number(line->args[1], &value)) {
        int shift = count == 3 ? atoi(line->args[2] + strcspn(line->args[2], "#") + 1) : 0;
        if (name[3] == 'k') {
            if (!last || last->op != OP_CONST || last->rd != r[0]) return false;
            last->imm = (long)(((uint64_t)last->imm & ~(0xffffull << shift)) | (uint64_t)value << shift);
            return true;
        }
        Ins *ins = append(code, OP_CONST);
        ins->rd = r[0];
        ins->imm = (long)((uint64_t)value << shift);
        return true;
    }
    if (count == 2 && strcmp(name, "mov") == 0) {
        if (r[0] == NONE || r[0] == SP || r[1] == SP) return false;
        if (read_number(line->args[1], &value)) {
            Ins *ins = append(code, OP_CONST);
            ins->rd = r[0];
            ins->imm = k[0] == 'w' ? (long)(uint32_t)value : value;
            return true;
        }
        if (r[1] == NONE || k[0] != k[1]) return false;
        Ins *ins = append(code, k[0] == 'x' ? OP_MOVE : OP_EXTEND);
        ins->rd = r[0];
        ins->rn = r[1];
        ins->size = 4;
        return true;
    }
    if (count == 2 && (strncmp(name, "sxt", 3) == 0 || strncmp(name, "uxt", 3) == 0) && r[0] != NONE && k[1] == 'w') {
        Ins *ins = append(code, OP_EXTEND);
        ins->rd = r[0];
        ins->rn = r[1];
        ins->is_signed = name[0] == 's';
        ins->size = name[3] == 'b' ? 1 : name[3] == 'h' ? 2 : 4;
        return true;
    }
    if (count == 2 && strcmp(name, "fmov") == 0 && r[0] != NONE && r[1] != NONE) {
        bool to = k[0] == 'd' || k[0] == 's', from = k[1] == 'd' || k[1] == 's';
        if (to == from) return false;
        Ins *ins = append(code, to ? OP_TO_VECTOR : OP_FROM_VECTOR);
        ins->rd = r[0];
        ins->rn = r[1];
        ins->size = (to ? k[0] : k[1]) == 'd' ? 8 : 4;
        return true;
    }
    if (count == 2 && strcmp(name, "neg") == 0 && all_x && r[0] != NONE && r[1] != NONE) {
        Ins *ins = append(code, OP_BINARY);
        ins->kind = SUB;
        ins->rd = r[0];
        ins->rn = ZR;
        ins->rm = r[1];
        return true;
    }
    if (count == 2 && strcmp(name, "cset") == 0 && k[0] == 'x') {
        int cond = find_name(cond_names, COND_COUNT, line->args[1]);
        if (cond == NONE) return false;
        Ins *ins = append(code, OP_SET);
        ins->rd = r[0];
        ins->cond = cond;
        return true;
    }
    if (count == 2 && strcmp(name, "cmp") == 0 && k[0] == 'x' && r[0] != SP) {
        bool number = read_number(line->args[1], &value);
        if (!number && k[1] != 'x') return false;
        Ins *ins = append(code, OP_COMPARE);
        ins->rn = r[0];
        ins->rm = number ? NONE : r[1];
        ins->imm = value;
        return true;
    }
    if (count == 4 && (strcmp(name, "madd") == 0 || strcmp(name, "msub") == 0) && all_x) {
        Ins *ins = append(code, OP_MULTIPLY_ADD);
        ins->rd = r[0];
        ins->rn = r[1];
        ins->rm = r[2];
        ins->ra = r[3];
        ins->is_signed = name[1] == 's';
        return true;
    }

    // The address of a symbol takes two instructions
    if (count == 2 && strcmp(name, "adrp") == 0 && k[0] == 'x' && strncmp(line->args[1], ":got:", 5) != 0 &&
        !strstr(line->args[1], "@GOT")) {
        Ins *ins = append(code, OP_PAGE);
        ins->rd = r[0];
        ins->text = checked(strndup(line->args[1], strcspn(line->args[1], "@")));
        ins->align = 1;
        return true;
    }
    if (count == 3 && strcmp(name, "add") == 0 && last && last->op == OP_PAGE && r[0] == last->rd &&
        r[1] == last->rd && r[2] == NONE && line->args[2][0] != '#') {
        last->op = OP_SYMBOL;
        return true;
    }

    int kind = find_name(kind_names, KIND_COUNT, name);
    if (kind == NONE || (count != 3 && count != 4) || !all_x || r[0] == NONE || r[1] == NONE) return false;
    bool number = read_number(line->args[2], &value);
    if (!number && r[2] == NONE) return false;
    if (r[0] == SP) {
        // The generator loads a large amount into x9 first
        if (r[1] != SP || (kind != ADD && kind != SUB)) return false;
        if (!number) {
            if (!last || last->op != OP_CONST || last->rd != r[2]) return false;
            value = last->imm;
        }
        append(code, OP_MOVE_SP)->imm = kind == ADD ? value : -value;
        return true;
    }
    if (r[1] == SP) {
        if (kind != ADD) return false;
        if (!number) {
            if (!last || last->op != OP_CONST || last->rd != r[2]) return false;
            value = last->imm;
        }
        number = true;
    }
    Ins *ins = append(code, OP_BINARY);
    ins->kind = (Kind)kind;
    ins->rd = r[0];
    ins->rn = r[1];
    ins->rm = number ? NONE : r[2];
    ins->imm = value;
    if (count == 4) ins->shift = atoi(line->args[3] + strcspn(line->args[3], "#") + 1);
    return true;
}

/** Reads an instruction of which only the registers matter. */
static void read_other(Code *code, const char *text, const Line *line, bool writes_back) {
    // The first register is the result, except for these
    static const char *const no_result[] = {"str", "strb", "strh", "stp", "stlr", "stlrb", "stlrh", "fcmp", "cmp", "tbz", "dmb", "cbnz"};
    static const char *const pure[] = {"rev", "rev16", "rbit", "clz", "mvn", "neg", "eor", "lsl", "add", "fcvt", "scvtf", "ucvtf",
                                       "fcvtzs", "fcvtzu", "fadd", "fsub", "fmul", "fdiv"};
    static const char *const others[] = {"ldar", "ldarb", "ldarh", "ldaxr", "ldaxrb", "ldaxrh", "stlxr", "stlxrb", "stlxrh",
                                         "ldr", "ldrb", "ldrh", "subs", "adrp", "sub"};
    int has_result = find_name(no_result, 12, line->name) == NONE;
    bool is_pure = find_name(pure, 18, line->name) != NONE;
    bool known = !has_result || is_pure || find_name(others, 15, line->name) != NONE;

    Ins *ins = append(code, known ? OP_OTHER : OP_ASM);
    ins->text = checked(strdup(text));
    if (!known) {
        ins->reads = ~0u;
        ins->reads_vector = ~0u;
        ins->reads_flags = true;
        if (strstr(text, "sp")) code->odd_stack = true;
        return;
    }
    ins->is_pure = is_pure && !writes_back;
    ins->writes_flags = strcmp(line->name, "subs") == 0 || strcmp(line->name, "fcmp") == 0 || strcmp(line->name, "cmp") == 0;
    ins->label = NONE;
    for (int i = 0; i < line->count; i++) {
        char kind = 0;
        int reg = read_register(line->args[i], &kind);
        if (read_label(code, line->args[i], &ins->label)) continue;
        if (reg == SP) code->odd_stack = true;
        if (reg == NONE || reg == ZR || reg == SP) continue;
        bool vector = kind != 'x' && kind != 'w', is_result = i == 0 && has_result;
        // A register that a load or store moves along is both
        if (is_result || (writes_back && i > 0)) *(vector ? &ins->writes_vector : &ins->writes) |= BIT(reg);
        if (!is_result) *(vector ? &ins->reads_vector : &ins->reads) |= BIT(reg);
    }
}

static void read_code(Code *code, const char *text, size_t length) {
    const char *end = text + length;
    uint32_t narrow = 0, wide = 0, vectors = 0;
    while (text < end) {
        const char *next = memchr(text, '\n', (size_t)(end - text));
        if (!next) next = end;
        char *line = checked(strndup(text, (size_t)(next - text)));
        text = next + 1;
        int label;
        Line parts;
        bool writes_back;
        if (strncmp(line, "\001call ", 6) == 0) {
            sscanf(line + 6, "%u %u %u", &narrow, &wide, &vectors);
        } else if (strncmp(line, "\001align ", 7) == 0) {
            if (code->count) code->list[code->count - 1].align = atoi(line + 7);
        } else if (strncmp(line, "\001asm ", 5) == 0) {
            const char *stop = text;
            while (stop < end && strncmp(stop, "\001end\n", 5) != 0) {
                stop = memchr(stop, '\n', (size_t)(end - stop));
                stop = stop ? stop + 1 : end;
            }
            Ins *ins = append(code, OP_ASM);
            ins->reads = (uint32_t)strtoul(line + 5, NULL, 10);
            ins->text = checked(strndup(text, stop > text ? (size_t)(stop - text) - 1 : 0));
            text = stop < end ? stop + 5 : end;
        } else if (line[0] && line[0] != ' ' && strlen(line) > 1 && line[strlen(line) - 1] == ':') {
            line[strlen(line) - 1] = '\0';
            if (!read_label(code, line, &label)) error_fatal("Unexpected label '%s' in arm64 code", line);
            append(code, OP_LABEL)->label = label;
        } else if (line[0]) {
            if (!split_line(line, &parts, &writes_back)) {
                Ins *ins = append(code, OP_ASM);
                ins->text = checked(strdup(line));
                ins->reads = ins->reads_vector = ~0u;
                ins->reads_flags = code->odd_stack = true;
            } else if (strcmp(parts.name, "bl") == 0 || strcmp(parts.name, "blr") == 0) {
                Ins *ins = append(code, OP_CALL);
                ins->text = checked(strdup(line));
                ins->reads = narrow | wide;
                ins->reads_narrow = narrow & ~wide;
                ins->reads_vector = vectors;
                if (parts.name[2]) ins->reads |= BIT(16);
                ins->writes = CALL_CHANGES;
                ins->writes_vector = ~0u;
            } else if (!read_known(code, &parts, writes_back)) {
                read_other(code, line, &parts, writes_back);
            }
        }
        free(line);
    }
}

// ---------------------------------------------------------------------------
// What instructions do
// ---------------------------------------------------------------------------

static uint32_t bit(int reg) { return reg >= 0 && reg < SP ? BIT(reg) : 0; }

/** The general registers an instruction writes. */
static uint32_t writes(const Ins *ins) {
    switch (ins->op) {
        case OP_OTHER: case OP_CALL: return ins->writes;
        case OP_ASM: return ~0u;
        case OP_LOAD: return ins->is_vector ? 0 : bit(ins->rd);
        case OP_STORE: case OP_TO_VECTOR: return 0;
        default: return bit(ins->rd);
    }
}

static uint32_t reads(const Ins *ins) {
    switch (ins->op) {
        case OP_OTHER: case OP_CALL: case OP_ASM: return ins->reads;
        case OP_FROM_VECTOR: return 0;
        case OP_STORE: return (ins->is_vector ? 0 : bit(ins->rd)) | bit(ins->rn) | bit(ins->rm);
        default: return bit(ins->rn) | bit(ins->rm) | bit(ins->ra);
    }
}

static uint32_t writes_vector(const Ins *ins) {
    if (ins->op == OP_TO_VECTOR || (ins->op == OP_LOAD && ins->is_vector)) return BIT(ins->rd);
    return ins->op == OP_ASM ? ~0u : ins->writes_vector;
}

static uint32_t reads_vector(const Ins *ins) {
    if (ins->op == OP_FROM_VECTOR) return BIT(ins->rn);
    if (ins->op == OP_STORE && ins->is_vector) return BIT(ins->rd);
    return ins->reads_vector;
}

static bool writes_flags(const Ins *ins) {
    return ins->op == OP_COMPARE || ins->op == OP_CALL || ins->op == OP_ASM || ins->writes_flags;
}

static bool has_cond(const Ins *ins) { return ins->op == OP_SET || ins->op == OP_JUMP_IF; }
static bool reads_flags(const Ins *ins) { return has_cond(ins) || ins->reads_flags; }

/** True if an instruction only computes something, so that it can go when nothing reads that. */
static bool is_pure(const Ins *ins) {
    switch (ins->op) {
        case OP_CONST: case OP_MOVE: case OP_EXTEND: case OP_BINARY: case OP_MULTIPLY_ADD: case OP_SYMBOL:
        case OP_PAGE: case OP_COMPARE: case OP_SET: case OP_TO_VECTOR: case OP_FROM_VECTOR: return true;
        case OP_LOAD: return ins->rn == FP || ins->rn == SP;
        case OP_OTHER: return ins->is_pure;
        default: return false;
    }
}

static bool is_jump(const Ins *ins) {
    return ins->op == OP_JUMP || ins->op == OP_JUMP_IF || ins->op == OP_JUMP_ZERO ||
           (ins->op == OP_OTHER && ins->label != NONE);
}

static int level(int size) { return size == 8 ? 3 : size == 4 ? 2 : size == 2 ? 1 : 0; }

static void need(Live *live, uint32_t registers, int up_to) {
    for (int i = 0; i <= up_to; i++) live->needs[i] |= registers;
}

/** How much of a register is needed: a level, or -1 for nothing. */
static int needed(const Live *live, int reg) {
    int result = -1;
    while (result < 3 && (live->needs[result + 1] & BIT(reg))) result++;
    return result;
}

/** Turns what is needed after an instruction into what is needed before it. */
static void step_back(const Ins *ins, Live *live) {
    int result = ins->rd >= 0 && ins->rd < SP && writes(ins) ? needed(live, ins->rd) : -1;
    if (ins->op != OP_ASM) {        // it might not write everything
        for (int i = 0; i < 4; i++) live->needs[i] &= ~writes(ins);
        live->vectors &= ~writes_vector(ins);
    }
    if (writes_flags(ins)) live->flags = false;
    if (reads_flags(ins)) live->flags = true;
    live->vectors |= reads_vector(ins);
    switch (ins->op) {
        case OP_CALL:
            need(live, ins->reads & ~ins->reads_narrow, 3);
            need(live, ins->reads_narrow, 2);
            break;
        case OP_MOVE:
            need(live, bit(ins->rn), result);
            break;
        case OP_EXTEND: {
            int own = level(ins->size);
            need(live, bit(ins->rn), result < own ? result : own);
            break;
        }
        case OP_BINARY:
            // The low bits of these only depend on the low bits of what goes in
            if (ins->kind <= LSL && !(ins->kind == LSL && ins->rm != NONE)) {
                if (ins->kind == AND && ins->rm == NONE) {
                    uint64_t mask = (uint64_t)ins->imm;
                    int most = mask >> 32 ? 3 : mask >> 16 ? 2 : mask >> 8 ? 1 : 0;
                    if (result > most) result = most;
                }
                need(live, bit(ins->rn) | bit(ins->rm), result);
            } else {
                need(live, bit(ins->rn), ins->kind == LSL ? result : 3);
                need(live, bit(ins->rm), 3);
            }
            break;
        case OP_MULTIPLY_ADD:
            need(live, reads(ins), result);
            break;
        case OP_STORE:
            if (!ins->is_vector) need(live, bit(ins->rd), level(ins->size));
            need(live, bit(ins->rn) | bit(ins->rm), 3);
            break;
        case OP_TO_VECTOR:
            need(live, bit(ins->rn), level(ins->size));
            break;
        case OP_COMPARE:
        case OP_JUMP_ZERO:
            need(live, bit(ins->rn) | bit(ins->rm), ins->narrow ? 2 : 3);
            break;
        default:
            need(live, reads(ins), 3);
            break;
    }
}

static bool join(Live *into, const Live *from) {
    bool grew = (from->vectors & ~into->vectors) || (from->flags && !into->flags);
    for (int i = 0; i < 4; i++) {
        grew |= (from->needs[i] & ~into->needs[i]) != 0;
        into->needs[i] |= from->needs[i];
    }
    into->vectors |= from->vectors;
    into->flags |= from->flags;
    return grew;
}

static void find_labels(Code *code) {
    if (code->label_cap < *code->next_label) {
        code->label_cap = *code->next_label + 64;
        code->places = checked(realloc(code->places, (size_t)code->label_cap * sizeof(int)));
    }
    for (int i = 0; i < code->label_cap; i++) code->places[i] = NONE;
    for (int i = 0; i < code->count; i++) {
        if (code->list[i].op == OP_LABEL) code->places[code->list[i].label] = i;
    }
}

/** Works out what is needed after every instruction. */
static void find_live(Code *code) {
    find_labels(code);
    code->after = checked(realloc(code->after, (size_t)(code->count + 1) * sizeof(Live)));
    // At a label, what is needed there; it only grows until nothing changes
    Live *at_label = checked(calloc((size_t)code->label_cap, sizeof(Live)));
    Live end;
    memset(&end, 0, sizeof(end));
    need(&end, 0x7ffc0000u, 3);     // the caller's registers, which asm may have saved and restored
    need(&end, BIT(0), code->result.size ? level(code->result.size) : -1);
    if (code->result.is_record) need(&end, BIT(0) | BIT(1), 3);
    end.vectors = code->result.vectors;
    for (bool again = true; again;) {
        again = false;
        Live live = end;
        for (int i = code->count - 1; i >= 0; i--) {
            Ins *ins = &code->list[i];
            if (is_jump(ins)) {
                Live *target = &at_label[ins->label];
                if (ins->op == OP_JUMP) live = *target;
                else join(&live, target);
            }
            code->after[i] = live;
            step_back(ins, &live);
            if (ins->op == OP_LABEL && join(&at_label[ins->label], &live)) again = true;
        }
    }
    free(at_label);
}

/** Leaves out what was deleted. */
static void compact(Code *code) {
    int kept = 0;
    for (int i = 0; i < code->count; i++) {
        if (code->list[i].op != OP_DELETED) code->list[kept++] = code->list[i];
    }
    code->count = kept;
}

// ---------------------------------------------------------------------------
// Jumps
// ---------------------------------------------------------------------------

/** The first instruction at or after `i` that isn't a label. */
static int skip_labels(Code *code, int i) {
    while (i < code->count && (code->list[i].op == OP_LABEL || code->list[i].op == OP_DELETED)) i++;
    return i;
}

/** Follows jumps that lead to other jumps. */
static int final_label(Code *code, int label) {
    for (int steps = 0; steps < 20; steps++) {
        int i = skip_labels(code, code->places[label]);
        if (i >= code->count || code->list[i].op != OP_JUMP) break;
        label = code->list[i].label;
    }
    return label;
}

static bool is_next(Code *code, int i, int label) {
    for (i++; i < code->count && (code->list[i].op == OP_LABEL || code->list[i].op == OP_DELETED); i++) {
        if (code->list[i].op == OP_LABEL && code->list[i].label == label) return true;
    }
    return false;
}

/**
 * A constant that only decides the next jump, as && and || leave behind: jump
 * straight to where that goes.
 */
static void skip_known_tests(Code *code) {
    find_labels(code);
    int count = code->count;
    int *label_after = checked(calloc((size_t)count + 1, sizeof(int)));     // one more than the label to add
    int *jump_after = checked(calloc((size_t)count + 1, sizeof(int)));
    bool any = false;
    for (int i = 0; i + 1 < count; i++) {
        Ins *ins = &code->list[i], *next = &code->list[i + 1];
        if (ins->op != OP_CONST || (next->op != OP_JUMP && next->op != OP_LABEL)) continue;
        int test = skip_labels(code, next->op == OP_JUMP ? code->places[next->label] : i + 1);
        if (test >= count || code->list[test].op != OP_JUMP_ZERO || code->list[test].rn != ins->rd) continue;
        Ins *decides = &code->list[test];
        bool taken = (decides->narrow ? (uint32_t)ins->imm == 0 : ins->imm == 0) == (decides->cond == COND_EQ);
        int target = decides->label;
        if (!taken) {
            if (!label_after[test]) label_after[test] = ++*code->next_label;
            target = label_after[test] - 1;
        }
        if (next->op == OP_JUMP) next->label = target;
        else jump_after[i] = target + 1;
        any = true;
    }
    if (any) {
        Ins *old = code->list;
        code->list = NULL;
        code->count = code->cap = 0;
        for (int i = 0; i < count; i++) {
            *append(code, OP_DELETED) = old[i];
            if (jump_after[i]) append(code, OP_JUMP)->label = jump_after[i] - 1;
            if (label_after[i]) append(code, OP_LABEL)->label = label_after[i] - 1;
        }
        free(old);
        code->changed = true;
    }
    free(label_after);
    free(jump_after);
}

static void tidy_jumps(Code *code) {
    skip_known_tests(code);
    find_labels(code);
    for (int i = 0; i < code->count; i++) {
        Ins *ins = &code->list[i];
        if (ins->op != OP_JUMP && ins->op != OP_JUMP_IF && ins->op != OP_JUMP_ZERO) continue;
        int label = final_label(code, ins->label);
        if (label != ins->label) {
            ins->label = label;
            code->changed = true;
        }
        // A conditional jump over another jump
        if (ins->op != OP_JUMP && i + 1 < code->count && code->list[i + 1].op == OP_JUMP && is_next(code, i + 1, ins->label)) {
            ins->cond ^= 1;
            ins->label = code->list[i + 1].label;
            delete_ins(code, &code->list[i + 1]);
        }
        if (is_next(code, i, ins->label)) delete_ins(code, ins);
    }
    // Labels nothing jumps to, and code after a jump up to the next label
    bool *used = checked(calloc((size_t)code->label_cap, sizeof(bool)));
    for (int i = 0; i < code->count; i++) {
        if (is_jump(&code->list[i])) used[code->list[i].label] = true;
    }
    bool reached = true;
    for (int i = 0; i < code->count; i++) {
        Ins *ins = &code->list[i];
        if (ins->op == OP_LABEL) {
            if (used[ins->label]) reached = true;
            else delete_ins(code, ins);
        } else if (ins->op != OP_DELETED && !reached) {
            // Pushes and pops are kept, as use_registers follows them in order
            if (ins->op != OP_PUSH && ins->op != OP_POP && ins->op != OP_MOVE_SP) delete_ins(code, ins);
        } else if (ins->op == OP_JUMP) {
            reached = false;
        }
    }
    free(used);
    compact(code);
}

// ---------------------------------------------------------------------------
// Pushed values
// ---------------------------------------------------------------------------

/** Something on the stack: a pushed value, which has room for a second one, or space for arguments. */
typedef struct {
    int start, size;
    bool is_push, is_closed;
    int last[2], first_read[2];     // for both halves; last is NONE if unused
    int second;                     // where the second half gets its value
    bool is_bad;                    // used in a way that needs memory
    int reg[2];                     // what it is kept in instead, or NONE
} Slot;

typedef struct {
    Slot *list;
    int count, cap;
    int *open;          // the ones on the stack now
    int open_count;
} Slots;

/** Finds what is `offset` bytes above the stack pointer, and leaves the offset inside it. */
static Slot *find_slot(Slots *slots, long *offset) {
    for (int i = slots->open_count - 1; i >= 0; i--) {
        Slot *slot = &slots->list[slots->open[i]];
        if (*offset < slot->size) return slot;
        *offset -= slot->size;
    }
    return NULL;
}

static void open_slot(Slots *slots, int start, int size, bool is_push) {
    if (slots->count == slots->cap) {
        slots->cap = slots->cap ? slots->cap * 2 : 64;
        slots->list = checked(realloc(slots->list, (size_t)slots->cap * sizeof(Slot)));
        slots->open = checked(realloc(slots->open, (size_t)slots->cap * sizeof(int)));
    }
    slots->list[slots->count] = (Slot){start, size, is_push, false, {NONE, NONE}, {NONE, NONE}, NONE, false, {NONE, NONE}};
    slots->open[slots->open_count++] = slots->count++;
}

/** Closes what is above `size` bytes. Returns false if that isn't a whole number of slots. */
static bool close_slots(Slots *slots, long size) {
    while (size > 0 && slots->open_count) {
        Slot *slot = &slots->list[slots->open[--slots->open_count]];
        slot->is_closed = true;
        size -= slot->size;
    }
    return size == 0;
}

/** Notes how an instruction uses the stack. */
static void note_use(Slots *slots, Ins *ins, int i) {
    long offset = ins->imm;
    Slot *slot = find_slot(slots, &offset);
    if (!slot) return;      // the generator doesn't do this
    bool is_value = (ins->op == OP_LOAD || ins->op == OP_STORE) && (offset == 0 || offset == 8) && !ins->is_signed &&
                    (ins->is_vector ? ins->op == OP_LOAD : ins->size == 8);
    int half = offset == 8;
    if (!is_value || ins->rm != NONE || (ins->op == OP_STORE && (!half || slot->second != NONE)) ||
        (ins->op == OP_LOAD && half && slot->second == NONE)) {
        slot->is_bad = true;
        return;
    }
    if (ins->op == OP_STORE) slot->second = i;
    else if (slot->first_read[half] == NONE) slot->first_read[half] = i;
    slot->last[half] = i;
}

/** Picks a register that nothing else uses from `start` to `last`, or NONE. */
static int pick_register(Code *code, uint32_t *taken, int start, int last) {
    static const int order[] = {10, 11, 12, 13, 14, 15, 9, 7, 6, 5, 4, 3, 2, 1, 17, 0, NONE};
    if (last - start > 4000) return NONE;       // keeps this quick
    uint32_t busy = code->after[start].needs[0] & ~writes(&code->list[start]);
    for (int i = start + 1; i < last; i++) {
        Op op = code->list[i].op;
        if (op == OP_CALL || op == OP_ASM) return NONE;
        busy |= reads(&code->list[i]) | writes(&code->list[i]) | taken[i];
    }
    busy |= taken[start];
    // Best is the one that the value goes to in the end
    Ins *end = &code->list[last];
    int wanted = (end->op == OP_LOAD && !end->is_vector) || end->op == OP_POP ? end->rd : NONE;
    int found = NONE;
    if (wanted != NONE && wanted < 18 && !(busy & BIT(wanted))) found = wanted;
    for (int i = 0; found == NONE && order[i] != NONE; i++) {
        if (!(busy & BIT(order[i]))) found = order[i];
    }
    if (found == NONE) return NONE;
    for (int i = start; i < last; i++) taken[i] |= BIT(found);
    return found;
}

/** Keeps pushed values in registers where it can. */
static void use_registers(Code *code) {
    if (code->odd_stack) return;
    code->odd_stack = true;     // unless this gets to the end
    find_live(code);
    Slots slots = {0};
    int count = code->count;
    int *popped = checked(malloc((size_t)(count + 1) * sizeof(int)));
    for (int i = 0; i < count; i++) {
        Ins *ins = &code->list[i];
        popped[i] = NONE;
        if (ins->op == OP_PUSH) {
            open_slot(&slots, i, 16, true);
        } else if (ins->op == OP_POP) {
            if (!slots.open_count) goto done;
            int top = slots.open[slots.open_count - 1];
            Slot *slot = &slots.list[top];
            if (!slot->is_push) goto done;
            if (slot->first_read[0] == NONE) slot->first_read[0] = i;
            slot->last[0] = i;
            popped[i] = top;
            close_slots(&slots, 16);
        } else if (ins->op == OP_MOVE_SP && ins->imm < 0) {
            open_slot(&slots, i, (int)-ins->imm, false);
        } else if (ins->op == OP_MOVE_SP) {
            if (!close_slots(&slots, ins->imm)) goto done;
        } else if (ins->rn == SP) {
            note_use(&slots, ins, i);
        }
    }

    uint32_t *taken = checked(calloc((size_t)count + 1, sizeof(uint32_t)));
    for (int i = slots.count - 1; i >= 0; i--) {        // inner ones first
        Slot *slot = &slots.list[i];
        if (!slot->is_push || slot->is_bad || !slot->is_closed) continue;
        int first = slot->last[0] == NONE ? NONE : pick_register(code, taken, slot->start, slot->last[0]);
        if (slot->last[0] != NONE && first == NONE) continue;
        int second = NONE;
        if (slot->second != NONE) {
            second = pick_register(code, taken, slot->second, slot->last[1]);
            if (second == NONE) continue;
        }
        slot->reg[0] = first;
        slot->reg[1] = second;
        slot->size = 0;
        code->changed = true;
    }
    free(taken);

    // Now rewrite, following the stack in the same way
    int next = 0;
    slots.open_count = 0;
    int *order = checked(malloc((size_t)(slots.count + 1) * sizeof(int)));
    int depth = 0, open = 0;
    for (int i = 0; i < count; i++) {
        Ins *ins = &code->list[i];
        ins->depth = depth;
        if (ins->op == OP_PUSH || (ins->op == OP_MOVE_SP && ins->imm < 0)) {
            Slot *slot = &slots.list[next];
            order[open++] = next++;
            depth += slot->size;
            if (slot->size || ins->op != OP_PUSH) continue;
            if (slot->reg[0] == NONE) {
                delete_ins(code, ins);
            } else {
                ins->op = OP_MOVE;
                ins->rd = slot->reg[0];
            }
        } else if (ins->op == OP_POP) {
            Slot *slot = &slots.list[order[--open]];
            depth -= slot->size;
            if (slot->size) continue;
            ins->op = OP_MOVE;
            ins->rn = slot->reg[0];
        } else if (ins->op == OP_MOVE_SP) {
            long size = ins->imm, left = 0;
            while (size > 0) {
                Slot *slot = &slots.list[order[--open]];
                size -= slot->is_push ? 16 : slot->size;
                left += slot->size;
            }
            depth -= (int)left;
            ins->imm = left;
            if (!left) delete_ins(code, ins);
        } else if (ins->rn == SP) {
            long offset = ins->imm, moved = 0;
            for (int j = open - 1; j >= 0; j--) {
                Slot *slot = &slots.list[order[j]];
                int old = slot->is_push ? 16 : slot->size;
                if (offset >= old) {
                    offset -= old;
                    moved += slot->size;
                    continue;
                }
                if (slot->size) {
                    ins->imm = moved + offset;
                } else if (ins->op == OP_STORE) {
                    ins->op = OP_MOVE;
                    ins->rn = ins->rd;
                    ins->rd = slot->reg[1];
                } else {
                    ins->op = ins->is_vector ? OP_TO_VECTOR : OP_MOVE;
                    ins->is_vector = false;
                    ins->rn = slot->reg[offset == 8];
                    ins->imm = 0;
                }
                break;
            }
        }
    }
    free(order);
    code->odd_stack = false;
done:
    free(popped);
    free(slots.list);
    free(slots.open);
    compact(code);
}

// ---------------------------------------------------------------------------
// Known values
// ---------------------------------------------------------------------------

/** What is known about a register: that it equals something, and how many bits its value takes. */
typedef struct {
    enum { UNKNOWN, IS_CONST, IS_COPY, IS_SUM } kind;      // IS_SUM: reg + value
    int reg;
    long value;
    int bits, signed_bits;      // it fits in this many unsigned, or signed, bits
} Value;

static int bits_of(long value) { return value < 0 ? 64 : value == 0 ? 0 : 64 - __builtin_clzl((unsigned long)value); }

/** True if an `and`, `orr` or `eor` can hold this constant: a repeated, rotated run of ones. */
static bool is_mask(uint64_t value) {
    if (value == 0 || value == ~0ull) return false;
    for (int size = 2; size <= 64; size *= 2) {
        uint64_t part = size == 64 ? value : value & ((1ull << size) - 1), all = 0;
        for (int i = 0; i < 64; i += size) all |= part << i;
        if (all != value) continue;
        uint64_t low = size == 64 ? ~0ull : (1ull << size) - 1;
        for (int turn = 0; turn < size; turn++) {
            uint64_t turned = turn ? ((part >> turn) | (part << (size - turn))) & low : part;
            if (((turned + 1) & turned) == 0) return true;
        }
        return false;
    }
    return false;
}

static bool is_add_number(long value) {
    return (value >= 0 && value <= 4095) || (value > 0 && value <= 0xfff000 && !(value & 0xfff));
}

/** True if a load or store of this size can add the offset to a register. */
static bool is_offset(long offset, int size) {
    return (offset >= -256 && offset <= 255) || (offset >= 0 && offset % size == 0 && offset / size <= 4095);
}

/** The same place in the frame seen from the stack pointer, which reaches further. */
static long from_sp(Code *code, const Ins *ins, long offset) { return code->frame + ins->depth + offset; }

static bool is_frame_offset(Code *code, const Ins *ins, long offset, int size) {
    return is_offset(offset, size) || (!code->odd_stack && is_offset(from_sp(code, ins, offset), size));
}

/** True if this can be added to a register. Two instructions can add more, which is worth it for the frame. */
static bool can_add(int reg, long value) { return is_add_number(value) || (reg == FP && value >= 0 && value <= 0xffffff); }

static void forget(Value *values, uint32_t registers) {
    for (int i = 0; i < 31; i++) {
        bool uses = (values[i].kind == IS_COPY || values[i].kind == IS_SUM) && (registers & BIT(values[i].reg));
        if (registers & BIT(i)) values[i] = (Value){UNKNOWN, 0, 0, 64, 64};
        else if (uses) values[i].kind = UNKNOWN;
    }
    values[FP] = (Value){UNKNOWN, 0, 0, 64, 64};
}

static void replace_copy(Code *code, Value *values, int *reg) {
    if (*reg < 0 || *reg >= SP || values[*reg].kind != IS_COPY) return;
    *reg = values[*reg].reg;
    code->changed = true;
}

static int power_of_two(long value) {
    return value > 0 && !(value & (value - 1)) ? __builtin_ctzl((unsigned long)value) : NONE;
}

static void make_const(Code *code, Ins *ins, long value) {
    ins->op = OP_CONST;
    ins->imm = value;
    ins->rn = ins->rm = ins->ra = NONE;
    code->changed = true;
}

static void make_move(Code *code, Ins *ins, int from) {
    ins->op = OP_MOVE;
    ins->rn = from;
    ins->rm = ins->ra = NONE;
    ins->imm = ins->shift = 0;
    code->changed = true;
}

static long calculate(Kind kind, long a, long b) {
    uint64_t x = (uint64_t)a, y = (uint64_t)b;
    switch (kind) {
        case ADD: return (long)(x + y);
        case SUB: return (long)(x - y);
        case MUL: return (long)(x * y);
        case AND: return a & b;
        case ORR: return a | b;
        case EOR: return a ^ b;
        case LSL: return (long)(x << (y & 63));
        case LSR: return (long)(x >> (y & 63));
        default:  return a >> (y & 63);
    }
}

static void forward_binary(Code *code, Ins *ins, Value *values) {
    bool swaps = ins->kind == ADD || ins->kind == MUL || ins->kind == AND || ins->kind == ORR || ins->kind == EOR;
    replace_copy(code, values, &ins->rn);
    replace_copy(code, values, &ins->rm);
    if (ins->rm != NONE && ins->rm != ZR && !ins->shift && swaps && ins->rn < SP && values[ins->rn].kind == IS_CONST &&
        values[ins->rm].kind != IS_CONST) {
        int other = ins->rn;
        ins->rn = ins->rm;
        ins->rm = other;
    }
    long b = ins->imm;
    bool known = ins->rm == NONE;
    if (!known && ins->rm < SP && values[ins->rm].kind == IS_CONST) {
        b = (long)((uint64_t)values[ins->rm].value << ins->shift);
        known = true;
    }
    if (!known) return;
    if (ins->kind >= LSL && ins->kind <= ASR) b &= 63;
    if (ins->rn != SP && values[ins->rn].kind == IS_CONST && ins->kind < SDIV) {
        make_const(code, ins, calculate(ins->kind, values[ins->rn].value, b));
        return;
    }
    if (ins->rn == SP) return;
    int power = power_of_two(b);
    Kind kind = ins->kind;
    if ((kind == ADD || kind == SUB) && b < 0 && b != LONG_MIN && can_add(ins->rn, -b)) {
        kind = kind == ADD ? SUB : ADD;
        b = -b;
    }
    if (kind == MUL && b == 0) {
        make_const(code, ins, 0);
        return;
    }
    if ((b == 0 && kind != MUL && kind != AND && kind < SDIV) || (b == 1 && (kind == MUL || kind >= SDIV)) || (b == -1 && kind == AND)) {
        make_move(code, ins, ins->rn);
        return;
    }
    if (kind == MUL && power != NONE) {
        kind = LSL;
        b = power;
    } else if (kind == UDIV && power != NONE) {
        kind = LSR;
        b = power;
    } else if (kind == MUL && power_of_two(b - 1) != NONE) {
        ins->kind = ADD;        // x * 5 is x + (x << 2)
        ins->rm = ins->rn;
        ins->shift = power_of_two(b - 1);
        code->changed = true;
        return;
    }
    bool fits = kind == ADD || kind == SUB ? can_add(ins->rn, b) : kind == AND || kind == ORR || kind == EOR ? is_mask((uint64_t)b) :
                kind >= LSL && kind <= ASR;
    if (!fits) return;
    if (ins->rm != NONE || ins->kind != kind || ins->imm != b) code->changed = true;
    ins->kind = kind;
    ins->rm = NONE;
    ins->imm = b;
    ins->shift = 0;

    // Add to what it was the sum of, if that is still there
    Value *value = &values[ins->rn];
    if ((kind == ADD || kind == SUB) && ins->rn < SP && value->kind == IS_SUM) {
        long sum = value->value + (kind == ADD ? b : -b);
        if (!can_add(value->reg, labs(sum))) return;
        ins->rn = value->reg;
        ins->kind = sum < 0 ? SUB : ADD;
        ins->imm = labs(sum);
        code->changed = true;
        if (!sum) make_move(code, ins, ins->rn);
    }
}

/** How many bits the result of an instruction takes. */
static void find_bits(const Ins *ins, const Value *values, Value *result) {
    Value a = {UNKNOWN, 0, 0, 64, 64}, b = a;
    if (ins->rn >= 0 && ins->rn < SP) a = values[ins->rn];
    if (ins->rm >= 0 && ins->rm < SP) b = values[ins->rm];
    if (ins->rm == NONE) {
        b.bits = bits_of(ins->imm);
        b.signed_bits = bits_of(ins->imm < 0 ? ~ins->imm : ins->imm) + 1;
    } else if (ins->shift) {
        b.bits += ins->shift;
        b.signed_bits += ins->shift;
    }
    int most = a.bits > b.bits ? a.bits : b.bits, most_signed = a.signed_bits > b.signed_bits ? a.signed_bits : b.signed_bits;
    int bits = 64, signed_bits = 64;
    switch (ins->op) {
        case OP_CONST:   bits = b.bits; signed_bits = b.signed_bits; break;
        case OP_MOVE:    bits = a.bits; signed_bits = a.signed_bits; break;
        case OP_SET:     bits = 1; break;
        case OP_EXTEND:
        case OP_LOAD:
            if (ins->is_signed) signed_bits = ins->size * 8;
            else bits = ins->size * 8;
            break;
        case OP_FROM_VECTOR: bits = ins->size * 8; break;
        case OP_BINARY:
            switch (ins->kind) {
                case ADD: bits = most + 1; signed_bits = most_signed + 1; break;
                case SUB: signed_bits = most_signed + 1; break;
                case MUL: bits = a.bits + b.bits; signed_bits = a.signed_bits + b.signed_bits; break;
                case AND: bits = a.bits < b.bits ? a.bits : b.bits; signed_bits = most_signed; break;
                case ORR:
                case EOR: bits = most; signed_bits = most_signed; break;
                case LSL: if (ins->rm == NONE) { bits = a.bits + (int)ins->imm; signed_bits = a.signed_bits + (int)ins->imm; } break;
                case LSR: if (ins->rm == NONE) bits = a.bits == 64 ? 64 - (int)ins->imm : a.bits; break;
                case ASR: signed_bits = a.signed_bits; if (a.bits < 64) bits = a.bits; break;
                case UDIV: bits = a.bits; break;
                default: break;
            }
            break;
        default: break;
    }
    if (bits > 64) bits = 64;
    if (bits + 1 < signed_bits) signed_bits = bits + 1;
    result->bits = bits;
    result->signed_bits = signed_bits > 64 ? 64 : signed_bits;
}

/** True if comparing the low 32 bits gives the same answer for every use of the flags. */
static bool compares_narrow(Code *code, int i, const Value *values) {
    Ins *ins = &code->list[i];
    Value a = values[ins->rn], b = {IS_CONST, 0, ins->imm, 0, 0};
    if (ins->rm != NONE) {
        if (ins->rm >= SP) return false;
        b = values[ins->rm];
    } else {
        b.bits = bits_of(ins->imm);
        b.signed_bits = bits_of(ins->imm < 0 ? ~ins->imm : ins->imm) + 1;
    }
    if (a.signed_bits <= 32 && b.signed_bits <= 32) return true;
    if (a.bits > 32 || b.bits > 32) return false;
    // Without a sign, only these conditions stay the same
    Ins *use = i + 1 < code->count ? &code->list[i + 1] : NULL;
    if (!use || !has_cond(use) || code->after[i + 1].flags) return false;
    return use->cond <= COND_HS || use->cond == COND_HI || use->cond == COND_LS;
}

static void forward(Code *code) {
    find_live(code);
    Value values[33];
    values[SP] = (Value){UNKNOWN, 0, 0, 64, 64};
    values[ZR] = (Value){IS_CONST, 0, 0, 0, 1};
    forget(values, ~0u);
    for (int i = 0; i < code->count; i++) {
        Ins *ins = &code->list[i];
        switch (ins->op) {
            case OP_LABEL:
                forget(values, ~0u);
                continue;
            case OP_MOVE:
                replace_copy(code, values, &ins->rn);
                if (ins->rn < SP && values[ins->rn].kind == IS_CONST) {
                    make_const(code, ins, values[ins->rn].value);
                } else if (ins->rn < SP && values[ins->rn].kind == IS_SUM && values[ins->rn].reg == FP) {
                    long sum = values[ins->rn].value;
                    if (is_add_number(labs(sum))) {
                        ins->op = OP_BINARY;
                        ins->kind = sum < 0 ? SUB : ADD;
                        ins->rn = FP;
                        ins->imm = labs(sum);
                        code->changed = true;
                    }
                }
                if (ins->op == OP_MOVE && ins->rd == ins->rn) {
                    delete_ins(code, ins);
                    continue;
                }
                break;
            case OP_EXTEND:
                replace_copy(code, values, &ins->rn);
                if (values[ins->rn].kind == IS_CONST) {
                    int shift = 64 - 8 * ins->size;
                    uint64_t bits = (uint64_t)values[ins->rn].value << shift;
                    make_const(code, ins, ins->is_signed ? (long)((int64_t)bits >> shift) : (long)(bits >> shift));
                } else if ((ins->is_signed ? values[ins->rn].signed_bits : values[ins->rn].bits) <= 8 * ins->size) {
                    make_move(code, ins, ins->rn);
                    if (ins->rd == ins->rn) {
                        delete_ins(code, ins);
                        continue;
                    }
                }
                break;
            case OP_BINARY:
                forward_binary(code, ins, values);
                break;
            case OP_MULTIPLY_ADD: {
                replace_copy(code, values, &ins->rn);
                replace_copy(code, values, &ins->rm);
                replace_copy(code, values, &ins->ra);
                if (values[ins->rn].kind == IS_CONST && values[ins->rm].kind != IS_CONST) {
                    int other = ins->rn;
                    ins->rn = ins->rm;
                    ins->rm = other;
                }
                int power = values[ins->rm].kind == IS_CONST ? power_of_two(values[ins->rm].value) : NONE;
                if (power != NONE) {
                    ins->op = OP_BINARY;
                    ins->kind = ins->is_signed ? SUB : ADD;
                    ins->rm = ins->rn;
                    ins->rn = ins->ra;
                    ins->ra = NONE;
                    ins->shift = power;
                    ins->is_signed = false;
                    code->changed = true;
                    if (values[ins->rm].kind == IS_CONST) forward_binary(code, ins, values);
                }
                break;
            }
            case OP_LOAD:
            case OP_STORE: {
                replace_copy(code, values, &ins->rn);
                replace_copy(code, values, &ins->rm);
                if (ins->op == OP_STORE && !ins->is_vector) {
                    replace_copy(code, values, &ins->rd);
                    if (ins->rd < SP && values[ins->rd].kind == IS_CONST && values[ins->rd].value == 0) {
                        ins->rd = ZR;
                        code->changed = true;
                    }
                }
                Value *base = &values[ins->rn];
                if (ins->rn < SP && base->kind == IS_SUM && ins->rm == NONE && !ins->text) {
                    long offset = base->value + ins->imm;
                    if (base->reg == FP ? is_frame_offset(code, ins, offset, ins->size) : is_offset(offset, ins->size)) {
                        ins->rn = base->reg;
                        ins->imm = offset;
                        code->changed = true;
                    }
                }
                break;
            }
            case OP_COMPARE:
                replace_copy(code, values, &ins->rn);
                replace_copy(code, values, &ins->rm);
                if (ins->rm != NONE && ins->rm < SP && values[ins->rm].kind == IS_CONST && values[ins->rm].value > -4096 &&
                    values[ins->rm].value < 4096) {
                    ins->imm = values[ins->rm].value;
                    ins->rm = NONE;
                    code->changed = true;
                }
                if (!ins->narrow && ins->rn < SP && compares_narrow(code, i, values)) {
                    ins->narrow = true;
                    code->changed = true;
                }
                break;
            case OP_JUMP_ZERO: {
                replace_copy(code, values, &ins->rn);
                Value *value = &values[ins->rn];
                if (value->kind == IS_CONST) {
                    if ((value->value == 0) == (ins->cond == COND_EQ)) {
                        ins->op = OP_JUMP;
                        ins->rn = NONE;
                        code->changed = true;
                    } else {
                        delete_ins(code, ins);
                    }
                } else if (!ins->narrow && (value->bits <= 32 || value->signed_bits <= 32)) {
                    ins->narrow = true;
                    code->changed = true;
                }
                continue;
            }
            case OP_TO_VECTOR:
                replace_copy(code, values, &ins->rn);
                continue;
            default: break;
        }

        uint32_t changed = writes(ins);
        if (!changed) continue;
        if (ins->op == OP_OTHER || ins->op == OP_CALL || ins->op == OP_ASM) {
            forget(values, changed);
            continue;
        }
        Value value = {UNKNOWN, 0, 0, 64, 64};
        find_bits(ins, values, &value);
        if (ins->op == OP_CONST) {
            value.kind = IS_CONST;
            value.value = ins->imm;
        } else if (ins->op == OP_MOVE && ins->rn < SP) {
            value.kind = IS_COPY;
            value.reg = ins->rn;
        } else if (ins->op == OP_BINARY && ins->rm == NONE && (ins->kind == ADD || ins->kind == SUB) && ins->rn < SP &&
                   ins->rn != ins->rd) {
            value.kind = IS_SUM;
            value.reg = ins->rn;
            value.value = ins->kind == ADD ? ins->imm : -ins->imm;
        }
        forget(values, changed);
        if (ins->rd < SP) values[ins->rd] = value;
    }
    compact(code);
}

// ---------------------------------------------------------------------------
// Joining instructions
// ---------------------------------------------------------------------------

static uint32_t base_reads(const Ins *ins) { return bit(ins->rn) | bit(ins->rm); }

/**
 * Puts `ins`, which computes a register that only `use` reads, into `use`.
 * Returns true if `ins` is no longer needed.
 */
static bool fold(Code *code, Ins *ins, Ins *use) {
    int reg = ins->rd;
    bool adds = ins->op == OP_BINARY && ins->rm == NONE && (ins->kind == ADD || ins->kind == SUB);
    long amount = !adds ? 0 : ins->kind == ADD ? ins->imm : -ins->imm;
    bool is_memory = (use->op == OP_LOAD || use->op == OP_STORE) && use->rn == reg && use->rm == NONE && !use->text &&
                     (use->op == OP_LOAD || use->is_vector || use->rd != reg);
    if (is_memory && adds && ins->rn < SP) {
        long offset = use->imm + amount;
        if (ins->rn == FP ? !is_frame_offset(code, use, offset, use->size) : !is_offset(offset, use->size)) return false;
        use->rn = ins->rn;
        use->imm = offset;
        return true;
    }
    if (is_memory && ins->op == OP_BINARY && ins->kind == ADD && ins->rm != NONE && use->imm == 0 && ins->rn < SP &&
        ins->rm < SP && (ins->shift == 0 || 1 << ins->shift == use->size)) {
        use->rn = ins->rn;
        use->rm = ins->rm;
        use->shift = ins->shift;
        return true;
    }
    if (is_memory && ins->op == OP_SYMBOL) {
        long offset = ins->imm + use->imm;
        if (ins->align < use->size || offset < 0 || offset > 0xfffff || offset % use->size) return false;
        ins->op = OP_PAGE;
        ins->imm = offset;
        use->text = checked(strdup(ins->text));
        use->imm = offset;
        code->changed = true;
        return false;
    }
    if (use->op == OP_BINARY && use->rn == reg && use->rm == NONE && (use->kind == ADD || use->kind == SUB)) {
        long sum = use->kind == ADD ? use->imm : -use->imm;
        if (ins->op == OP_SYMBOL && sum + ins->imm >= 0 && sum + ins->imm <= 0xfffff) {
            use->op = OP_SYMBOL;
            use->text = ins->text;
            use->align = ins->align;
            use->imm = sum + ins->imm;
            use->rn = NONE;
            ins->text = NULL;
            return true;
        }
        if (adds && ins->rn < SP && can_add(ins->rn, labs(sum + amount))) {
            use->rn = ins->rn;
            use->kind = sum + amount < 0 ? SUB : ADD;
            use->imm = labs(sum + amount);
            return true;
        }
    }
    if (ins->op == OP_BINARY && ins->kind == LSL && ins->rm == NONE && use->op == OP_BINARY && use->kind != MUL &&
        use->kind < LSL && use->rm != NONE && !use->shift && use->rn != use->rm && use->rn < SP) {
        if (use->rn == reg && use->kind != SUB) {
            use->rn = use->rm;
            use->rm = reg;
        }
        if (use->rm != reg) return false;
        use->rm = ins->rn;
        use->shift = (int)ins->imm;
        return true;
    }
    // From a vector register to memory, without going through a general one
    if (use->op == OP_STORE && !use->is_vector && use->rd == reg && use->rn != reg && use->rm != reg &&
        ins->op == OP_FROM_VECTOR && ins->size == use->size) {
        use->rd = ins->rn;
        use->is_vector = true;
        return true;
    }
    return false;
}

static void combine(Code *code) {
    find_live(code);
    for (int i = 0; i < code->count; i++) {
        Ins *ins = &code->list[i];

        // cset, a test of that, and a jump or another cset
        if (ins->op == OP_SET && i + 1 < code->count) {
            Ins *test = &code->list[i + 1], *use = i + 2 < code->count ? &code->list[i + 2] : NULL;
            if (test->op == OP_JUMP_ZERO && test->rn == ins->rd && needed(&code->after[i + 1], ins->rd) < 0) {
                test->op = OP_JUMP_IF;
                test->cond = test->cond == COND_EQ ? ins->cond ^ 1 : ins->cond;
                test->rn = NONE;
                test->narrow = false;
                delete_ins(code, ins);
                continue;
            }
            if (use && test->op == OP_COMPARE && test->rn == ins->rd && test->rm == NONE && test->imm == 0 && has_cond(use) &&
                use->cond <= COND_NE && !code->after[i + 2].flags &&
                (use->rd == ins->rd || needed(&code->after[i + 2], ins->rd) < 0)) {
                use->cond = use->cond == COND_EQ ? ins->cond ^ 1 : ins->cond;
                delete_ins(code, ins);
                delete_ins(code, test);
                continue;
            }
        }
        if (ins->op == OP_COMPARE && ins->rm == NONE && ins->imm == 0 && i + 1 < code->count) {
            Ins *use = &code->list[i + 1];
            if (use->op == OP_JUMP_IF && use->cond <= COND_NE && !code->after[i + 1].flags) {
                use->op = OP_JUMP_ZERO;
                use->rn = ins->rn;
                use->narrow = ins->narrow;
                delete_ins(code, ins);
                continue;
            }
        }

        bool has_result = ins->op >= OP_CONST && ins->op != OP_STORE && ins->op != OP_COMPARE && ins->op != OP_TO_VECTOR &&
                          !(ins->op == OP_LOAD && ins->is_vector) && ins->op != OP_PAGE;
        if (!has_result || ins->rd >= 18 || ins->rd < 0) continue;
        int reg = ins->rd;

        // Find the first instruction that uses the result
        uint32_t between = 0, between_vector = 0, kept = ins->op == OP_FROM_VECTOR || ins->op == OP_LOAD ? 0 : base_reads(ins);
        int j = i + 1;
        Ins *use = NULL;
        for (; j < code->count && j < i + 60; j++) {
            Ins *other = &code->list[j];
            if (other->op == OP_DELETED) continue;
            if (other->op == OP_LABEL || is_jump(other) || other->op == OP_ASM || other->op == OP_CALL) break;
            if ((reads(other) | writes(other)) & BIT(reg)) {
                use = other;
                break;
            }
            between |= reads(other) | writes(other);
            between_vector |= writes_vector(other) | reads_vector(other);
            if (writes(other) & kept) break;
        }
        if (!use || !(reads(use) & BIT(reg))) continue;
        if (!(writes(use) & BIT(reg)) && needed(&code->after[j], reg) >= 0) continue;

        // Compute it where it goes
        if (use->op == OP_MOVE && use->rd < 18 && !(between & BIT(use->rd))) {
            int to = use->rd;
            for (int k = i; k < j; k++) {
                for (int n = 0; n < 4; n++) {
                    code->after[k].needs[n] = (code->after[k].needs[n] & ~(BIT(reg) | BIT(to))) |
                                              (code->after[j].needs[n] & BIT(to));
                }
            }
            ins->rd = to;
            if (ins->op == OP_SYMBOL || ins->op == OP_LOAD) code->changed = true;
            delete_ins(code, use);
            continue;
        }
        if (use->op == OP_TO_VECTOR && ins->op == OP_LOAD) {
            // The load itself stays where it is
            if (ins->size != use->size || (between_vector & BIT(use->rd))) continue;
            ins->rd = use->rd;
            ins->is_vector = true;
            ins->is_signed = false;
            delete_ins(code, use);
            continue;
        }
        if (ins->op == OP_LOAD) continue;
        if (ins->op == OP_FROM_VECTOR && (between_vector & BIT(ins->rn))) continue;
        if (fold(code, ins, use)) {
            uint32_t longer = ins->op == OP_FROM_VECTOR ? 0 : base_reads(ins);
            for (int k = i; k < j; k++) {
                need(&code->after[k], longer, 3);
                if (ins->op == OP_FROM_VECTOR) code->after[k].vectors |= BIT(ins->rn);
            }
            delete_ins(code, ins);
        }
    }
    compact(code);
}

/** Removes results that nothing reads, and extensions of bits that nothing reads. */
static void remove_unused(Code *code) {
    find_live(code);
    for (int i = code->count - 1; i >= 0; i--) {
        Ins *ins = &code->list[i];
        if (!is_pure(ins)) continue;
        const Live *after = &code->after[i];
        bool used = (after->needs[0] & writes(ins)) || (after->vectors & writes_vector(ins)) || (writes_flags(ins) && after->flags);
        if (!used) {
            delete_ins(code, ins);
        } else if (ins->op == OP_EXTEND && needed(after, ins->rd) <= level(ins->size)) {
            make_move(code, ins, ins->rn);
            if (ins->rd == ins->rn) delete_ins(code, ins);
        }
    }
    compact(code);
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------

static const char *reg_name(int reg, bool wide, char *buffer) {
    if (reg == SP) return "sp";
    if (reg == ZR) return wide ? "xzr" : "wzr";
    snprintf(buffer, 8, "%c%d", wide ? 'x' : 'w', reg);
    return buffer;
}

static void write_const(FILE *out, int reg, long value) {
    uint64_t bits = (uint64_t)value;
    int zeros = 0, ones = 0;
    for (int shift = 0; shift < 64; shift += 16) {
        zeros += ((bits >> shift) & 0xffff) == 0;
        ones += ((bits >> shift) & 0xffff) == 0xffff;
    }
    if (zeros < 3 && ones < 3 && is_mask(bits)) {
        fprintf(out, "    orr x%d, xzr, #0x%llx\n", reg, (unsigned long long)bits);
        return;
    }
    // Start from all zeros or all ones, whichever leaves less to fill in
    unsigned rest = ones > zeros ? 0xffff : 0;
    bool started = false;
    for (int shift = 0; shift < 64; shift += 16) {
        unsigned part = (unsigned)((bits >> shift) & 0xffff);
        if (part == rest && !(shift == 48 && !started)) continue;
        if (started) fprintf(out, "    movk x%d, #%u", reg, part);
        else fprintf(out, "    %s x%d, #%u", rest ? "movn" : "movz", reg, rest ? part ^ 0xffff : part);
        fprintf(out, shift ? ", lsl #%d\n" : "\n", shift);
        started = true;
    }
}

static void write_symbol(FILE *out, const Ins *ins, const char *macos, const char *elf, bool is_macos) {
    if (!is_macos) fputs(elf, out);
    fputs(ins->text, out);
    if (is_macos) fputs(macos, out);
    if (ins->imm) fprintf(out, "+%ld", ins->imm);
}

static void write_memory(Code *code, FILE *out, const Ins *ins, bool is_macos) {
    bool load = ins->op == OP_LOAD, wide = ins->size == 8 || ins->is_signed;
    char reg[8], base[8], index[8];
    int rn = ins->rn;
    long offset = ins->imm;
    if (rn == FP && !ins->text && ins->rm == NONE && !is_offset(offset, ins->size)) {
        rn = SP;
        offset = from_sp(code, ins, offset);
    }
    bool scaled = ins->text || ins->rm != NONE || (offset >= 0 && offset % ins->size == 0);
    const char *suffix = ins->is_vector ? "" : ins->size == 1 ? "b" : ins->size == 2 ? "h" : ins->size == 4 && ins->is_signed ? "w" : "";
    if (ins->is_vector) snprintf(reg, sizeof(reg), "%c%d", ins->size == 8 ? 'd' : 's', ins->rd);
    fprintf(out, "    %s%s%s %s, [%s", load ? (scaled ? "ldr" : "ldur") : (scaled ? "str" : "stur"), ins->is_signed ? "s" : "", suffix,
            ins->is_vector ? reg : reg_name(ins->rd, wide, reg), reg_name(rn, true, base));
    if (ins->text) {
        fputs(", ", out);
        write_symbol(out, ins, "@PAGEOFF", ":lo12:", is_macos);
    } else if (ins->rm != NONE) {
        fprintf(out, ", %s", reg_name(ins->rm, true, index));
        if (ins->shift) fprintf(out, ", lsl #%d", ins->shift);
    } else if (offset) {
        fprintf(out, ", #%ld", offset);
    }
    fputs("]\n", out);
}

static void write_code(Code *code, FILE *out) {
    bool is_macos = code->prefix[0] == 'L';
    // Conditional jumps reach 1 MB; a function that could be larger jumps over a plain one
    bool far = code->count > 50000;
    char a[8], b[8], c[8], d[8];
    for (int i = 0; i < code->count; i++) {
        Ins *ins = &code->list[i];
        switch (ins->op) {
            case OP_DELETED: break;
            case OP_OTHER:
            case OP_CALL:
            case OP_ASM: fprintf(out, "%s\n", ins->text); break;
            case OP_LABEL: fprintf(out, "%s%d:\n", code->prefix, ins->label); break;
            case OP_JUMP: fprintf(out, "    b %s%d\n", code->prefix, ins->label); break;
            case OP_JUMP_IF:
            case OP_JUMP_ZERO: {
                int cond = far ? ins->cond ^ 1 : ins->cond, label = far ? (*code->next_label)++ : ins->label;
                if (ins->op == OP_JUMP_IF) fprintf(out, "    b.%s ", cond_names[cond]);
                else fprintf(out, "    %s %s, ", cond == COND_EQ ? "cbz" : "cbnz", reg_name(ins->rn, !ins->narrow, a));
                fprintf(out, "%s%d\n", code->prefix, label);
                if (far) fprintf(out, "    b %s%d\n%s%d:\n", code->prefix, ins->label, code->prefix, label);
                break;
            }
            case OP_PUSH: fprintf(out, "    str x%d, [sp, #-16]!\n", ins->rn); break;
            case OP_POP: fprintf(out, "    ldr x%d, [sp], #16\n", ins->rd); break;
            case OP_MOVE_SP: {
                long size = labs(ins->imm);
                const char *name = ins->imm < 0 ? "sub" : "add";
                // Both parts keep it a multiple of 16
                if (size & 0xfff) fprintf(out, "    %s sp, sp, #%ld\n", name, size & 0xfff);
                if (size >> 12) fprintf(out, "    %s sp, sp, #%ld, lsl #12\n", name, size >> 12);
                break;
            }
            case OP_CONST: write_const(out, ins->rd, ins->imm); break;
            case OP_MOVE: fprintf(out, "    mov x%d, %s\n", ins->rd, reg_name(ins->rn, true, a)); break;
            case OP_EXTEND:
                if (ins->size == 4 && !ins->is_signed) fprintf(out, "    mov w%d, w%d\n", ins->rd, ins->rn);
                else fprintf(out, "    %cxt%c %c%d, w%d\n", ins->is_signed ? 's' : 'u', ins->size == 1 ? 'b' : ins->size == 2 ? 'h' : 'w',
                             ins->is_signed ? 'x' : 'w', ins->rd, ins->rn);
                break;
            case OP_BINARY:
                if ((ins->kind == ADD || ins->kind == SUB) && ins->rm == NONE && !is_add_number(ins->imm)) {
                    const char *to = reg_name(ins->rd, true, a), *name = kind_names[ins->kind];
                    fprintf(out, "    %s %s, %s, #%ld, lsl #12\n", name, to, reg_name(ins->rn, true, b), ins->imm >> 12);
                    fprintf(out, "    %s %s, %s, #%ld\n", name, to, to, ins->imm & 0xfff);
                    break;
                }
                fprintf(out, "    %s %s, %s, ", kind_names[ins->kind], reg_name(ins->rd, true, a), reg_name(ins->rn, true, b));
                if (ins->rm != NONE) fputs(reg_name(ins->rm, true, c), out);
                else if (ins->kind == ADD || ins->kind == SUB) {
                    if (ins->imm > 4095 && !(ins->imm & 0xfff)) fprintf(out, "#%ld, lsl #12", ins->imm >> 12);
                    else fprintf(out, "#%ld", ins->imm);
                } else {
                    fprintf(out, "#0x%lx", (unsigned long)ins->imm);
                }
                fprintf(out, ins->shift ? ", lsl #%d\n" : "\n", ins->shift);
                break;
            case OP_MULTIPLY_ADD:
                fprintf(out, "    %s %s, %s, %s, %s\n", ins->is_signed ? "msub" : "madd", reg_name(ins->rd, true, a),
                        reg_name(ins->rn, true, b), reg_name(ins->rm, true, c), reg_name(ins->ra, true, d));
                break;
            case OP_SYMBOL:
            case OP_PAGE:
                fprintf(out, "    adrp x%d, ", ins->rd);
                write_symbol(out, ins, "@PAGE", "", is_macos);
                fputs("\n", out);
                if (ins->op == OP_PAGE) break;
                fprintf(out, "    add x%d, x%d, ", ins->rd, ins->rd);
                write_symbol(out, ins, "@PAGEOFF", ":lo12:", is_macos);
                fputs("\n", out);
                break;
            case OP_LOAD:
            case OP_STORE: write_memory(code, out, ins, is_macos); break;
            case OP_COMPARE:
                fprintf(out, "    cmp %s, ", reg_name(ins->rn, !ins->narrow, a));
                if (ins->rm != NONE) fprintf(out, "%s\n", reg_name(ins->rm, !ins->narrow, b));
                else fprintf(out, "#%ld\n", ins->imm);
                break;
            case OP_SET: fprintf(out, "    cset w%d, %s\n", ins->rd, cond_names[ins->cond]); break;
            case OP_TO_VECTOR:
                fprintf(out, "    fmov %c%d, %s\n", ins->size == 8 ? 'd' : 's', ins->rd, reg_name(ins->rn, ins->size == 8, a));
                break;
            case OP_FROM_VECTOR:
                fprintf(out, "    fmov %s, %c%d\n", reg_name(ins->rd, ins->size == 8, a), ins->size == 8 ? 'd' : 's', ins->rn);
                break;
        }
    }
}

void arm_tidy(FILE *out, const char *text, size_t length, int frame, int *next_label, const char *label_prefix,
              ArmResult result) {
    Code code = {0};
    code.frame = frame;
    code.next_label = next_label;
    code.prefix = label_prefix;
    code.result = result;
    read_code(&code, text, length);
    tidy_jumps(&code);
    use_registers(&code);
    for (int round = 0; round < 12; round++) {
        code.changed = false;
        forward(&code);
        combine(&code);
        remove_unused(&code);
        tidy_jumps(&code);
        if (!code.changed) break;
    }
    write_code(&code, out);
    for (int i = 0; i < code.count; i++) free(code.list[i].text);
    free(code.list);
    free(code.after);
    free(code.places);
}
