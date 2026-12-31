#include <stdio.h>
#include "kcc.h"
#include "parser.h"

#include <errno.h>
#include <limits.h>

ASTNode *parser_parse_array_literal(Parser *parser);
ASTNode *parser_parse_address_of(Parser *parser);
ASTNode *parser_parse_pointer_dereference(Parser *parser);
ASTNode *parser_parse_primary_expression_with_arrays(Parser *parser);
static ASTNode *parser_create_assignment(ASTNode *target, TokenType op, ASTNode *value, bool is_postfix);

static void parser_skip_member(Parser *parser);
static ASTNode *parser_parse_postfix(Parser *parser, ASTNode *primary);
static ASTNode *parser_parse_conditional_expression(Parser *parser);
static ASTNode *parser_parse_comma_expression(Parser *parser);
static void parser_parse_arguments(Parser *parser, ASTNode *call);

// Words that are C keywords but that kcc does not handle yet. Without this
// check they would be read as ordinary names.
static bool parser_reject_reserved(Parser *parser) {
    static const char *reserved[] = {
        "auto", "case", "default", "do", "goto",
        "inline", "restrict", "switch",
        "__attribute__", NULL
    };
    if (parser->current_token.type != TOKEN_IDENTIFIER) return false;
    for (int i = 0; reserved[i]; i++) {
        if (strcmp(parser->current_token.value, reserved[i]) == 0) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "'%s' is not supported", reserved[i]);
            return true;
        }
    }
    return false;
}

typedef struct {
    bool packed;
    bool weak;
    bool used;
    int align;
    char *section;      // belongs to whoever reads the attributes
} Attributes;

typedef struct TypeName {
    char *name;
    TypeSpec type;
    bool is_type;       // false for a variable, which hides a typedef
    bool is_constant;   // an enum constant, with this value
    long value;
    bool is_open;       // its enum is still being read
} TypeName;

static TypeName *parser_find_name(Parser *parser, const char *name) {
    for (int i = parser->type_name_count - 1; i >= 0; i--) {
        if (strcmp(parser->type_names[i].name, name) == 0) return &parser->type_names[i];
    }
    return NULL;
}

static bool parser_is_typedef_name(Parser *parser, Token token) {
    if (token.type != TOKEN_IDENTIFIER) return false;
    TypeName *found = parser_find_name(parser, token.value);
    return found && found->is_type;
}

static void parser_push_name(Parser *parser, const char *name, TypeSpec type, bool is_type) {
    if (parser->type_name_count == parser->type_name_capacity) {
        parser->type_name_capacity = parser->type_name_capacity * 2 + 32;
        parser->type_names = realloc(parser->type_names,
                                     (size_t)parser->type_name_capacity * sizeof(TypeName));
        if (!parser->type_names) error_fatal("Memory allocation failed");
    }
    TypeName *entry = &parser->type_names[parser->type_name_count++];
    entry->name = strdup(name);
    entry->type = type;
    entry->is_type = is_type;
    entry->is_constant = false;
    entry->value = 0;
    entry->is_open = false;
}

static void parser_add_name(Parser *parser, const char *name, TypeSpec type, bool is_type) {
    TypeName *found = parser_find_name(parser, name);
    if (found && found - parser->type_names >= parser->type_scope_start &&
        (is_type || found->is_type || found->is_constant)) {
        // C allows repeating a typedef as long as it stays the same
        if (!is_type || !found->is_type || !type_spec_same(found->type, type)) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "'%s' is already declared in this scope", name);
        }
        return;
    }
    parser_push_name(parser, name, type, is_type);
}

// Notes a new variable, parameter or function: its name can no longer be a type's or an enum constant's
static void parser_add_variable(Parser *parser, const char *name, TypeSpec type) {
    TypeName *found = parser_find_name(parser, name);
    if (found && found - parser->type_names >= parser->type_scope_start && !found->is_type && !found->is_constant) {
        // Declared again: "extern int a[];" says less than "int a[3];"
        if (type_spec_size(type) || !type_spec_size(found->type)) found->type = type;
        return;
    }
    parser_add_name(parser, name, type, false);
}

typedef struct {
    int start, count;
} TypeScope;

static TypeScope parser_enter_scope(Parser *parser) {
    TypeScope outer = {parser->type_scope_start, parser->type_name_count};
    parser->type_scope_start = parser->type_name_count;
    return outer;
}

static void parser_leave_scope(Parser *parser, TypeScope outer) {
    while (parser->type_name_count > outer.count) {
        free(parser->type_names[--parser->type_name_count].name);
    }
    parser->type_scope_start = outer.start;
}

// System headers are skipped, so the types they are most often used for are
// known from the start. A program can still define them itself.
// The va_list that the target's C library uses
static TypeSpec parser_va_list_type(Parser *parser) {
    int kind = parser->lexer->va_list_kind;
    if (!kind) return (TypeSpec){TYPE_CHAR, 1, 0, NULL};
    static const struct { const char *name; DataType base; int depth; } members[2][5] = {
        {{"gp_offset", TYPE_UNSIGNED_INT, 0}, {"fp_offset", TYPE_UNSIGNED_INT, 0},
         {"overflow_arg_area", TYPE_VOID, 1}, {"reg_save_area", TYPE_VOID, 1}, {NULL, TYPE_VOID, 0}},
        {{"__stack", TYPE_VOID, 1}, {"__gr_top", TYPE_VOID, 1}, {"__vr_top", TYPE_VOID, 1},
         {"__gr_offs", TYPE_INT, 0}, {"__vr_offs", TYPE_INT, 0}},
    };
    // Both names have to be the same type
    TypeName *known = parser_find_name(parser, "__builtin_va_list");
    if (known) return known->type;
    RecordType *record = type_add(&parser->records, RECORD_STRUCT, (TypeSpec){TYPE_UNKNOWN, 0, 0, NULL});
    record->fields = calloc(5, sizeof(RecordField));
    if (!record->fields) error_fatal("Memory allocation failed");
    for (int i = 0; i < 5 && members[kind - 1][i].name; i++) {
        TypeSpec type = {members[kind - 1][i].base, members[kind - 1][i].depth, 0, NULL};
        record->fields[record->field_count++] = (RecordField){
            strdup(members[kind - 1][i].name), type.base, type.depth, 0, NULL, 0, record->size};
        record->size += type_spec_size(type);
    }
    record->align = 8;
    return (TypeSpec){TYPE_STRUCT, 0, kind == 1 ? 1 : 0, record};
}

static void parser_add_standard_types(Parser *parser) {
    static const struct { const char *name; DataType type; } types[] = {
        {"int8_t", TYPE_SIGNED_CHAR},    {"uint8_t", TYPE_UNSIGNED_CHAR},
        {"int16_t", TYPE_SHORT},         {"uint16_t", TYPE_UNSIGNED_SHORT},
        {"int32_t", TYPE_INT},           {"uint32_t", TYPE_UNSIGNED_INT},
        {"intptr_t", TYPE_LONG},         {"uintptr_t", TYPE_UNSIGNED_LONG},
        {"ssize_t", TYPE_LONG},          {"size_t", TYPE_UNSIGNED_LONG},
        {"ptrdiff_t", TYPE_LONG},
    };
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        parser_add_name(parser, types[i].name, (TypeSpec){types[i].type, 0, 0, NULL}, true);
    }
    // There is no 64-bit type on a 32-bit CPU yet; using this one is an error
    bool wide = pointer_size() == 8;
    parser_add_name(parser, "int64_t", (TypeSpec){wide ? TYPE_LONG : TYPE_LONG_LONG, 0, 0, NULL}, true);
    parser_add_name(parser, "uint64_t", (TypeSpec){wide ? TYPE_UNSIGNED_LONG : TYPE_LONG_LONG, 0, 0, NULL}, true);
    parser_add_name(parser, "__builtin_va_list", parser_va_list_type(parser), true);
    parser_add_name(parser, "va_list", parser_va_list_type(parser), true);
    parser->type_scope_start = parser->type_name_count;
}

// True if the token can start a type: a keyword, a qualifier or a typedef name
static bool parser_starts_type(Parser *parser, Token token) {
    return parser_is_type_specifier(token.type) || parser_is_type_qualifier(token.type) ||
           token.type == TOKEN_STRUCT || token.type == TOKEN_UNION || token.type == TOKEN_ENUM ||
           parser_is_typedef_name(parser, token);
}

// Parses an expression that must be an integer constant
static bool parser_parse_constant(Parser *parser, long *value, DataType *type) {
    int line = parser->current_token.line, column = parser->current_token.column;
    DataType ignored;
    if (!type) type = &ignored;
    ASTNode *node = parser_parse_conditional_expression(parser);
    bool known = node && codegen_const_value(node, parser->lexer->char_unsigned, value, type);
    if (node && !known) error_syntax(line, column, "Expected a constant that kcc can evaluate");
    ast_destroy(node);
    return known;
}

// Parses any __attribute__((...)). The ones that only advise the compiler are
// ignored; one that would change the program and isn't supported is an error.
static void parser_parse_attributes(Parser *parser, Attributes *attributes) {
    static const char *ignored[] = {
        "format", "unused", "noreturn", "always_inline", "noinline", "const", "pure",
        "nonnull", "warn_unused_result", "cold", "hot", "deprecated", "malloc", "returns_nonnull",
        "fallthrough", "may_alias", NULL
    };
    while (parser_match(parser, TOKEN_IDENTIFIER) &&
           (strcmp(parser->current_token.value, "__attribute__") == 0 ||
            strcmp(parser->current_token.value, "__attribute") == 0)) {
        parser_advance(parser);
        parser_expect(parser, TOKEN_LPAREN);
        parser_expect(parser, TOKEN_LPAREN);
        while (!parser_match(parser, TOKEN_RPAREN) && !parser_match(parser, TOKEN_EOF)) {
            int line = parser->current_token.line, column = parser->current_token.column;
            char name[64];
            snprintf(name, sizeof(name), "%s",
                     parser->current_token.value ? parser->current_token.value : "");
            size_t length = strlen(name);
            if (length > 4 && strncmp(name, "__", 2) == 0 && strcmp(name + length - 2, "__") == 0) {
                memmove(name, name + 2, length - 4);
                name[length - 4] = '\0';
            }
            parser_advance(parser);

            bool is_ignored = false;
            for (int i = 0; ignored[i]; i++) {
                if (strcmp(name, ignored[i]) == 0) is_ignored = true;
            }
            if (strcmp(name, "packed") == 0) {
                attributes->packed = true;
            } else if (strcmp(name, "weak") == 0) {
                attributes->weak = true;
            } else if (strcmp(name, "used") == 0) {
                attributes->used = true;
            } else if (strcmp(name, "aligned") == 0) {
                long align = 16;
                if (parser_match(parser, TOKEN_LPAREN)) {
                    parser_advance(parser);
                    parser_parse_constant(parser, &align, NULL);
                    parser_expect(parser, TOKEN_RPAREN);
                }
                if (align < 1 || align > 65536 || (align & (align - 1))) {
                    error_syntax(line, column, "An alignment must be a power of two, up to 65536");
                } else if (align > attributes->align) {
                    attributes->align = (int)align;
                }
            } else if (strcmp(name, "section") == 0 && parser_match(parser, TOKEN_LPAREN)) {
                parser_advance(parser);
                if (parser_match(parser, TOKEN_STRING)) {
                    free(attributes->section);
                    attributes->section = strdup(parser->current_token.value);
                }
                parser_expect(parser, TOKEN_STRING);
                parser_expect(parser, TOKEN_RPAREN);
            } else if (!is_ignored) {
                error_syntax(line, column, "The attribute '%s' is not supported", name);
            }
            if (parser_match(parser, TOKEN_LPAREN)) {
                int depth = 0;
                do {
                    if (parser_match(parser, TOKEN_LPAREN)) depth++;
                    if (parser_match(parser, TOKEN_RPAREN)) depth--;
                    parser_advance(parser);
                } while (depth > 0 && !parser_match(parser, TOKEN_EOF));
            }
            if (!parser_match(parser, TOKEN_COMMA)) break;
            parser_advance(parser);
        }
        parser_expect(parser, TOKEN_RPAREN);
        parser_expect(parser, TOKEN_RPAREN);
    }
}

// Size and alignment of a type; the size is 0 if it isn't known
// Works out where each member goes. Attributes can follow the last member, so
// this has to wait until the whole type has been read.
static void parser_lay_out_record(RecordType *record, Attributes attributes, int pack) {
    long offset = 0, size = 0;
    int align = 1;
    for (int i = 0; i < record->field_count; i++) {
        RecordField *field = &record->fields[i];
        TypeSpec type = {field->base, field->depth, field->array, field->record};
        int field_align = attributes.packed ? 1 : type_spec_align(type);
        if (field->align > field_align) field_align = field->align;
        if (pack && field_align > pack) field_align = pack;
        if (field_align > align) align = field_align;
        offset = record->is_union ? 0 : (offset + field_align - 1) / field_align * field_align;
        field->offset = offset;
        offset += type_spec_size(type);
        if (offset > size) size = offset;
    }
    if (attributes.align > align) align = attributes.align;
    record->align = align;
    record->size = (size + align - 1) / align * align;
    record->complete = true;
}

static RecordField *parser_find_field(RecordType *record, const char *name) {
    for (int i = 0; i < record->field_count; i++) {
        RecordField *field = &record->fields[i];
        if (field->name ? strcmp(field->name, name) == 0
                        : parser_find_field(field->record, name) != NULL) {
            return field;
        }
    }
    return NULL;
}

static TypeSpec parser_parse_base_type(Parser *parser);
// Finds a member of the first record that the second one also has
static const char *parser_shared_member(RecordType *record, RecordType *added) {
    for (int i = 0; i < added->field_count; i++) {
        RecordField *field = &added->fields[i];
        const char *shared = !field->name ? parser_shared_member(record, field->record) :
                             parser_find_field(record, field->name) ? field->name : NULL;
        if (shared) return shared;
    }
    return NULL;
}

static TypeSpec parser_parse_named_type(Parser *parser, TypeSpec base, char **name);

// Checks "_Static_assert(condition, "message");" and returns false if there is none
static bool parser_parse_static_assert(Parser *parser) {
    if (!parser_match(parser, TOKEN_IDENTIFIER) ||
        strcmp(parser->current_token.value, "_Static_assert") != 0) return false;
    int line = parser->current_token.line, column = parser->current_token.column;
    parser_advance(parser);
    parser_expect(parser, TOKEN_LPAREN);
    long value = 0;
    bool known = parser_parse_constant(parser, &value, NULL);
    char message[128] = "";
    if (parser_match(parser, TOKEN_COMMA)) {
        parser_advance(parser);
        if (parser_match(parser, TOKEN_STRING)) snprintf(message, sizeof(message), ": %s", parser->current_token.value);
        do {
            parser_expect(parser, TOKEN_STRING);
        } while (parser_match(parser, TOKEN_STRING));
    }
    if (known && !value) error_syntax(line, column, "Static assertion failed%s", message);
    parser_expect(parser, TOKEN_RPAREN);
    parser_expect(parser, TOKEN_SEMICOLON);
    return true;
}

// Parses the members between '{' and '}'
static void parser_parse_members(Parser *parser, RecordType *record) {
    parser_expect(parser, TOKEN_LBRACE);
    while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF)) {
        int line = parser->current_token.line, column = parser->current_token.column;
        if (parser_parse_static_assert(parser)) continue;
        if (!parser_starts_type(parser, parser->current_token)) {
            if (!parser_reject_reserved(parser)) {
                error_syntax(line, column, "Expected the type of a member");
            }
            parser_skip_member(parser);
            continue;
        }
        parser_parse_type_qualifiers(parser);
        TypeSpec base = parser_parse_base_type(parser);
        parser_parse_type_qualifiers(parser);

        bool anonymous = parser_match(parser, TOKEN_SEMICOLON);
        if (anonymous && (!base.record || base.record->tag)) {
            error_syntax(line, column, "This member has no name");
            parser_advance(parser);
            continue;
        }
        while (true) {
            char *name = NULL;
            TypeSpec type = base;
            Attributes attributes = {0};
            if (!anonymous) {
                type = parser_parse_named_type(parser, base, &name);
                if (!name) break;
                parser_parse_attributes(parser, &attributes);
            }
            if (parser_match(parser, TOKEN_COLON)) {
                error_syntax(line, column, "Bit-fields are not supported");
            } else if (record->field_count && record->fields[record->field_count - 1].array < 0) {
                error_syntax(line, column, "Only the last member can be an array without a size");
            } else if (type.array >= 0 && !type_spec_size(type)) {
                error_syntax(line, column, "The type of '%s' is not complete or not supported",
                             name ? name : "this member");
            } else {
                const char *shared = !name ? parser_shared_member(record, type.record) :
                                     parser_find_field(record, name) ? name : NULL;
                if (shared) error_syntax(line, column, "There is already a member called '%s'", shared);
            }
            record->fields = realloc(record->fields,
                                     (size_t)(record->field_count + 1) * sizeof(RecordField));
            if (!record->fields) error_fatal("Memory allocation failed");
            record->fields[record->field_count++] = (RecordField){
                name, type.base, type.depth, type.array, type.record,
                attributes.packed && !attributes.align ? 0 : attributes.align, 0};
            if (anonymous || !parser_match(parser, TOKEN_COMMA)) break;
            parser_advance(parser);
        }
        if (parser_match(parser, TOKEN_SEMICOLON)) {
            parser_advance(parser);
        } else {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "Expected ';' after a member");
            parser_skip_member(parser);
        }
    }
    parser_expect(parser, TOKEN_RBRACE);
    if (record->field_count == 0) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                     "A struct or union needs at least one member");
    }
}

// Parses "struct tag", "struct { ... }" and the same for union. Tags are kept
// with the typedef names, spelled so that they can't be mistaken for one.
static TypeSpec parser_parse_record(Parser *parser) {
    bool is_union = parser_match(parser, TOKEN_UNION);
    int line = parser->current_token.line, column = parser->current_token.column;
    TypeSpec type = {is_union ? TYPE_UNION : TYPE_STRUCT, 0, 0, NULL};
    Attributes attributes = {0};
    parser_advance(parser);
    parser_parse_attributes(parser, &attributes);

    char tag[300] = "";
    if (parser_match(parser, TOKEN_IDENTIFIER)) {
        snprintf(tag, sizeof(tag), "struct %s", parser->current_token.value);
        parser_advance(parser);
        TypeName *found = parser_find_name(parser, tag);
        // A definition, or "struct tag;", belongs to the innermost scope
        bool here = found && found - parser->type_names >= parser->type_scope_start;
        if (found && !found->type.record) {
            error_syntax(line, column, "'%s' is an enum", tag + 7);
            found = NULL;
        }
        if (found && (here || !(parser_match(parser, TOKEN_LBRACE) ||
                                parser_match(parser, TOKEN_SEMICOLON)))) {
            type.record = found->type.record;
            if (type.record->is_union != is_union) {
                error_syntax(line, column, "'%s' is used as both a struct and a union", tag + 7);
            }
        }
    } else if (!parser_match(parser, TOKEN_LBRACE)) {
        error_syntax(line, column, "Expected a name or '{' after %s", is_union ? "union" : "struct");
    }

    if (!type.record) {
        type.record = calloc(1, sizeof(RecordType));
        if (!type.record) error_fatal("Memory allocation failed");
        type.record->is_union = is_union;
        type.record->align = 1;
        type.record->next = parser->records;
        parser->records = type.record;
        if (tag[0]) {
            type.record->tag = strdup(tag + 7);
            parser_push_name(parser, tag, type, false);
        }
    }

    if (parser_match(parser, TOKEN_LBRACE)) {
        RecordType *record = type.record;
        int pack = parser->current_token.pack;
        if (record->complete) {
            error_syntax(line, column, "'%s' is defined twice", tag + 7);
            // Read the members into a type nothing refers to
            record = calloc(1, sizeof(RecordType));
            if (!record) error_fatal("Memory allocation failed");
            record->next = parser->records;
            parser->records = record;
        }
        parser_parse_members(parser, record);
        parser_parse_attributes(parser, &attributes);
        parser_lay_out_record(record, attributes, pack);
    }
    return type;
}

// Parses "enum tag", "enum { ... }" or both. An enum is an integer type, chosen
// the way GCC and Clang do: unsigned int unless a constant doesn't fit in it.
static TypeSpec parser_parse_enum(Parser *parser) {
    int line = parser->current_token.line, column = parser->current_token.column;
    TypeSpec type = {TYPE_UNSIGNED_INT, 0, 0, NULL};
    Attributes attributes = {0};
    parser_advance(parser);
    parser_parse_attributes(parser, &attributes);

    char tag[300] = "";
    if (parser_match(parser, TOKEN_IDENTIFIER)) {
        snprintf(tag, sizeof(tag), "struct %s", parser->current_token.value);
        parser_advance(parser);
        TypeName *found = parser_find_name(parser, tag);
        bool here = found && found - parser->type_names >= parser->type_scope_start;
        if (!parser_match(parser, TOKEN_LBRACE)) {
            if (found && !found->type.record) return found->type;
            error_syntax(line, column, found ? "'%s' is a struct or union" :
                         "enum '%s' is used before its constants are known", tag + 7);
            return type;
        }
        if (here) error_syntax(line, column, "'%s' is defined twice", tag + 7);
    } else if (!parser_match(parser, TOKEN_LBRACE)) {
        error_syntax(line, column, "Expected a name or '{' after enum");
        return type;
    }
    parser_expect(parser, TOKEN_LBRACE);

    int first = parser->type_name_count;
    long next = 0, lowest = 0;
    unsigned long highest = 0;
    DataType next_type = TYPE_INT;
    if (parser_match(parser, TOKEN_RBRACE)) error_syntax(line, column, "An enum needs at least one constant");
    while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF)) {
        if (!parser_match(parser, TOKEN_IDENTIFIER) || parser_reject_reserved(parser)) {
            if (!parser_match(parser, TOKEN_IDENTIFIER)) {
                error_syntax(parser->current_token.line, parser->current_token.column,
                             "Expected the name of an enum constant");
            }
            while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF)) {
                parser_advance(parser);
            }
            break;
        }
        char *name = strdup(parser->current_token.value);
        parser_advance(parser);
        parser_parse_attributes(parser, &(Attributes){0});
        if (parser_match(parser, TOKEN_ASSIGN)) {
            parser_advance(parser);
            parser_parse_constant(parser, &next, &next_type);
        }
        // Only an unsigned long can hold a number past the top of long, kept here as negative
        bool past_long = next < 0 && next_type == TYPE_UNSIGNED_LONG;
        if (next < 0 && !past_long) {
            if (next < lowest) lowest = next;
        } else if ((unsigned long)next > highest) {
            highest = (unsigned long)next;
        }

        if (pointer_size() < 8 && next == INT_MAX + 1L) next_type = TYPE_UNSIGNED_INT;
        if (pointer_size() < 8 && (next < INT_MIN || next > UINT_MAX)) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "The value of '%s' is too large", name);
        }
        TypeSpec constant = {past_long ? TYPE_UNSIGNED_LONG : next >= INT_MIN && next <= INT_MAX ? TYPE_INT :
                             next_type == TYPE_UNSIGNED_LONG ? next_type :
                             next_type == TYPE_UNSIGNED_INT && next <= UINT_MAX ? next_type : TYPE_LONG, 0, 0, NULL};
        int count = parser->type_name_count;
        parser_add_name(parser, name, constant, false);
        if (parser->type_name_count > count) {
            parser->type_names[count].is_constant = true;
            parser->type_names[count].value = next;
            parser->type_names[count].is_open = true;
        } else {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "'%s' is already declared in this scope", name);
        }
        free(name);

        if (!parser_match(parser, TOKEN_COMMA)) break;
        parser_advance(parser);
        if ((next == LONG_MAX || (past_long && next == -1)) && parser_match(parser, TOKEN_IDENTIFIER) &&
            parser->peek_token.type != TOKEN_ASSIGN) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "The value of '%s' is too large", parser->current_token.value);
        }
        next = (long)((unsigned long)next + 1);
    }
    parser_expect(parser, TOKEN_RBRACE);
    parser_parse_attributes(parser, &attributes);

    bool all_int = lowest >= INT_MIN && highest <= INT_MAX;
    if (lowest < 0) {
        if (highest > (pointer_size() < 8 ? INT_MAX : LONG_MAX)) error_syntax(line, column, "No type can hold all the constants of this enum");
        type.base = attributes.packed && lowest >= SCHAR_MIN && highest <= SCHAR_MAX ? TYPE_SIGNED_CHAR :
                    attributes.packed && lowest >= SHRT_MIN && highest <= SHRT_MAX ? TYPE_SHORT :
                    all_int ? TYPE_INT : TYPE_LONG;
    } else {
        type.base = attributes.packed && highest <= UCHAR_MAX ? TYPE_UNSIGNED_CHAR :
                    attributes.packed && highest <= USHRT_MAX ? TYPE_UNSIGNED_SHORT :
                    highest <= UINT_MAX ? TYPE_UNSIGNED_INT : TYPE_UNSIGNED_LONG;
    }
    if (attributes.align) error_syntax(line, column, "An alignment is not supported on an enum");
    // The constants are ints if they all fit; otherwise each has the enum's type
    for (int i = first; i < parser->type_name_count; i++) {
        TypeName *entry = &parser->type_names[i];
        if (!entry->is_open) continue;
        entry->type.base = all_int ? TYPE_INT : type.base;
        entry->is_open = false;
    }
    if (tag[0]) parser_push_name(parser, tag, type, false);
    return type;
}

static TypeSpec parser_parse_base_type(Parser *parser) {
    if (parser_match(parser, TOKEN_ENUM)) return parser_parse_enum(parser);
    if (parser_match(parser, TOKEN_STRUCT) || parser_match(parser, TOKEN_UNION)) {
        return parser_parse_record(parser);
    }
    if (parser_is_typedef_name(parser, parser->current_token)) {
        TypeSpec type = parser_find_name(parser, parser->current_token.value)->type;
        parser_advance(parser);
        return type;
    }
    TypeSpec type = {parser_parse_type_specifier(parser), 0, 0, NULL};
    return type;
}

// Parses "[size]", and returns -1 for "[]"
static int parser_parse_array_size(Parser *parser) {
    int line = parser->current_token.line, column = parser->current_token.column;
    long count = -1;
    parser_expect(parser, TOKEN_LBRACKET);
    if (!parser_match(parser, TOKEN_RBRACKET)) {
        if (!parser_parse_constant(parser, &count, NULL)) {
            count = 1;      // already reported
        } else if (count <= 0 || count > INT_MAX) {
            error_syntax(line, column, "The size of an array must be a positive number");
            count = 1;
        }
    }
    parser_expect(parser, TOKEN_RBRACKET);
    return (int)count;
}

// ---------------------------------------------------------------------------
// Declarators: what surrounds a declared name, such as "*name[3]"
// ---------------------------------------------------------------------------

#define MAX_DECLARATOR_PARTS 32

typedef enum { NAME_NEEDED, NAME_OPTIONAL, NAME_NONE } NameRule;

typedef struct {
    enum { PART_POINTER, PART_ARRAY, PART_FUNCTION } kind;
    int count;              // the size of an array, -1 for "[]"
    ASTNode *function;      // a function with these parameters
} DeclaratorPart;

// The parts are in the order they are read out: "int *(*x[3])(void)" is an
// array of 3 pointers to functions returning a pointer to int.
typedef struct {
    DeclaratorPart parts[MAX_DECLARATOR_PARTS];
    int count;
    char *name;             // NULL when there is none
    int line, column;       // of the name
    NameRule rule;
    bool is_parameter;
} Declarator;

static ASTNode *parser_parse_parameters(Parser *parser, const char *name);

static void parser_add_part(Parser *parser, Declarator *declarator, DeclaratorPart part) {
    if (declarator->count < MAX_DECLARATOR_PARTS) {
        declarator->parts[declarator->count++] = part;
        return;
    }
    error_syntax(parser->current_token.line, parser->current_token.column, "This type is too complicated");
    ast_destroy(part.function);
}

static void parser_parse_parts(Parser *parser, Declarator *declarator) {
    int stars = 0;
    while (parser_match(parser, TOKEN_MULTIPLY)) {
        parser_advance(parser);
        parser_parse_type_qualifiers(parser);
        stars++;
    }

    // "(" starts either a declarator in parentheses or a list of parameters
    TokenType next = parser->peek_token.type;
    bool nested = parser_match(parser, TOKEN_LPAREN) &&
                  (next == TOKEN_MULTIPLY || next == TOKEN_LPAREN || next == TOKEN_LBRACKET ||
                   (next == TOKEN_IDENTIFIER && declarator->rule != NAME_NONE &&
                    (declarator->rule == NAME_NEEDED || !parser_is_typedef_name(parser, parser->peek_token))));
    if (nested) {
        parser_advance(parser);
        parser_parse_parts(parser, declarator);
        parser_expect(parser, TOKEN_RPAREN);
    } else if (parser_match(parser, TOKEN_IDENTIFIER) && declarator->rule != NAME_NONE) {
        if (parser_reject_reserved(parser)) return;
        declarator->name = strdup(parser->current_token.value);
        declarator->line = parser->current_token.line;
        declarator->column = parser->current_token.column;
        parser_advance(parser);
    }
    if (!declarator->name && declarator->rule == NAME_NEEDED) {
        if (!nested) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "Expected a name in declaration, got %s",
                         token_type_to_string(parser->current_token.type));
        }
        return;
    }

    while (true) {
        DeclaratorPart part = {0};
        if (parser_match(parser, TOKEN_LBRACKET) && declarator->is_parameter && !declarator->count) {
            // An array parameter is a pointer; its size has no effect
            parser_advance(parser);
            parser_parse_type_qualifiers(parser);
            if (!parser_match(parser, TOKEN_RBRACKET)) ast_destroy(parser_parse_expression(parser));
            parser_expect(parser, TOKEN_RBRACKET);
            part.kind = PART_ARRAY;
            part.count = -1;
        } else if (parser_match(parser, TOKEN_LBRACKET)) {
            part.kind = PART_ARRAY;
            part.count = parser_parse_array_size(parser);
        } else if (parser_match(parser, TOKEN_LPAREN)) {
            part.kind = PART_FUNCTION;
            part.function = parser_parse_parameters(parser, declarator->name ? declarator->name : "");
        } else {
            break;
        }
        parser_add_part(parser, declarator, part);
    }
    while (stars--) parser_add_part(parser, declarator, (DeclaratorPart){0});
}

static bool parser_is_function_type(TypeSpec type) {
    return type.record && type.record->kind == RECORD_FUNCTION && !type.depth && !type.array;
}

/**
 * Parses what follows a base type and returns the whole type. When it declares
 * a function, that goes in *function, if the caller wants it.
 */
static TypeSpec parser_parse_declarator_type(Parser *parser, TypeSpec type, Declarator *declarator,
                                             ASTNode **function) {
    int line = parser->current_token.line, column = parser->current_token.column;
    declarator->line = line;
    declarator->column = column;
    parser_parse_parts(parser, declarator);

    for (int i = declarator->count - 1; i >= 0; i--) {
        DeclaratorPart *part = &declarator->parts[i];
        if (part->kind == PART_POINTER) {
            if (type.array && !type_spec_size(type)) {
                error_syntax(line, column, "A pointer to an array needs the array's size");
                type.array = 0;
            }
            type = type_pointer_to(&parser->records, type);
        } else if (part->kind == PART_ARRAY) {
            if (parser_is_function_type(type)) {
                error_syntax(line, column, "An array cannot hold functions, only pointers to them");
                type.depth++;
            }
            if (type.array) {
                long size = type_spec_size(type);
                if (!size) {
                    error_syntax(line, column, type.array < 0 ? "Only the first size of an array can be left out" :
                                                                "The type of this array is not complete");
                    type.array = 1;
                } else if (size > INT_MAX || size * (part->count > 0 ? part->count : 1) > INT_MAX) {
                    error_syntax(line, column, "This array is too large");
                    type.array = 1;
                }
                type = (TypeSpec){TYPE_ARRAY, 0, 0, type_add(&parser->records, RECORD_ARRAY, type)};
            }
            type.array = part->count;
        } else {
            if (type.array || parser_is_function_type(type)) {
                error_syntax(line, column, "A function cannot return %s", type.array ? "an array" : "a function");
                type = (TypeSpec){TYPE_INT, 0, 0, NULL};
            }
            RecordType *signature = part->function->signature;
            signature->inner = type;
            part->function->data.function_decl.return_type = type.base;
            part->function->pointer_depth = type.depth;
            part->function->record = type.record;
            type = (TypeSpec){TYPE_FUNCTION_POINTER, 0, 0, signature};
            if (i == 0 && function) *function = part->function;
            else ast_destroy(part->function);
        }
    }
    return type;
}

// Parses the part of a typedef or a member after its base type. Without a name
// it reports an error and leaves *name NULL.
static TypeSpec parser_parse_named_type(Parser *parser, TypeSpec base, char **name) {
    Declarator declarator = {0};
    TypeSpec type = parser_parse_declarator_type(parser, base, &declarator, NULL);
    *name = declarator.name;
    return type;
}

// Parses the type in a cast or sizeof, which has no name
static TypeSpec parser_parse_type_name(Parser *parser) {
    parser_parse_type_qualifiers(parser);
    TypeSpec type = parser_parse_base_type(parser);
    parser_parse_type_qualifiers(parser);
    Declarator declarator = {0};
    declarator.rule = NAME_NONE;
    return parser_parse_declarator_type(parser, type, &declarator, NULL);
}

static ASTNode *parser_create_parameter(TypeSpec type, char *name) {
    ASTNode *param = ast_create_parameter(type.base, NULL);
    if (!param) error_fatal("Memory allocation failed");
    param->data.parameter.name = name;
    param->pointer_depth = type.depth;
    param->record = type.record;
    return param;
}

/** Parses "(parameters)" into a function without a body. */
static ASTNode *parser_parse_parameters(Parser *parser, const char *name) {
    ASTNode *func = parser_create_function_declaration(TYPE_INT, name);
    if (!func) error_fatal("Memory allocation failed");
    RecordType *signature = type_add(&parser->records, RECORD_FUNCTION, (TypeSpec){TYPE_INT, 0, 0, NULL});
    func->signature = signature;
    parser_expect(parser, TOKEN_LPAREN);
    TypeScope outer = parser_enter_scope(parser);

    // "(void)" and "()" both mean no parameters
    signature->has_prototype = !parser_match(parser, TOKEN_RPAREN);
    if (parser_match(parser, TOKEN_VOID) && parser->peek_token.type == TOKEN_RPAREN) {
        parser_advance(parser);
    }

    while (!parser_match(parser, TOKEN_RPAREN) && !parser_match(parser, TOKEN_EOF)) {
        if (parser_match(parser, TOKEN_DOT)) {
            for (int i = 0; i < 3; i++) parser_expect(parser, TOKEN_DOT);
            func->is_variadic = signature->is_variadic = true;
            break;
        }

        if (parser_match(parser, TOKEN_IDENTIFIER) &&
            strcmp(parser->current_token.value, "register") == 0) parser_advance(parser);
        parser_parse_type_qualifiers(parser);
        if (!parser_starts_type(parser, parser->current_token)) {
            if (!parser_reject_reserved(parser)) {
                error_syntax(parser->current_token.line, parser->current_token.column,
                             "Expected a parameter type, got %s",
                             token_type_to_string(parser->current_token.type));
            }
            // Skip to the end of the list
            while (!parser_match(parser, TOKEN_RPAREN) && !parser_match(parser, TOKEN_EOF)) {
                parser_advance(parser);
            }
            break;
        }
        TypeSpec type = parser_parse_base_type(parser);
        parser_parse_type_qualifiers(parser);
        Declarator declarator = {0};
        declarator.rule = NAME_OPTIONAL;
        declarator.is_parameter = true;
        type = parser_parse_declarator_type(parser, type, &declarator, NULL);
        if (type.array || parser_is_function_type(type)) {
            // Arrays and functions are passed as pointers
            type.array = 0;
            type.depth++;
        }
        if (type.base == TYPE_VOID && !type.depth && !type.record && !declarator.name &&
            !signature->param_count && parser_match(parser, TOKEN_RPAREN)) break;     // a typedef for void
        if (declarator.name) parser_add_variable(parser, declarator.name, type);
        Attributes ignored = {0};
        parser_parse_attributes(parser, &ignored);
        ast_add_parameter(func, parser_create_parameter(type, declarator.name));

        signature->params = realloc(signature->params,
                                    (size_t)(signature->param_count + 1) * sizeof(TypeSpec));
        if (!signature->params) error_fatal("Memory allocation failed");
        signature->params[signature->param_count++] = type;

        if (!parser_match(parser, TOKEN_COMMA)) break;
        parser_advance(parser);
    }
    parser_expect(parser, TOKEN_RPAREN);
    parser_leave_scope(parser, outer);
    return func;
}

/** Makes the function that "type name;" declares when type is a typedef for a function. */
static ASTNode *parser_create_prototype(RecordType *signature, const char *name) {
    ASTNode *func = parser_create_function_declaration(signature->inner.base, name);
    if (!func) error_fatal("Memory allocation failed");
    func->pointer_depth = signature->inner.depth;
    func->record = signature->inner.record;
    func->signature = signature;
    func->is_variadic = signature->is_variadic;
    for (int i = 0; i < signature->param_count; i++) {
        ast_add_parameter(func, parser_create_parameter(signature->params[i], NULL));
    }
    return func;
}

static void parser_parse_body(Parser *parser, ASTNode *func) {
    TypeScope outer = parser_enter_scope(parser);
    for (int i = 0; i < func->data.function_decl.parameter_count; i++) {
        ASTNode *param = func->data.function_decl.parameters[i];
        const char *name = param->data.parameter.name;
        TypeSpec type = {param->data.parameter.param_type, param->pointer_depth, 0, param->record};
        if (name) parser_add_variable(parser, name, type);
    }
    func->data.function_decl.body = parser_parse_compound_statement(parser);
    parser_leave_scope(parser, outer);
}

// Parses one declared name after its type: a variable with its initializer, or
// a function with its body. Returns NULL when there is no name.
static ASTNode *parser_parse_declarator(Parser *parser, TypeSpec type, TypeQualifier qualifiers) {
    Declarator declarator = {0};
    ASTNode *node = NULL;
    type = parser_parse_declarator_type(parser, type, &declarator, &node);
    if (!declarator.name) {
        ast_destroy(node);
        return NULL;
    }
    Attributes attributes = {0};
    bool has_parameters = node != NULL;
    parser_add_variable(parser, declarator.name, type);

    if (parser_is_function_type(type)) {
        if (!node) node = parser_create_prototype(type.record, declarator.name);
        parser_parse_attributes(parser, &attributes);
        node->is_used = attributes.used;
        if (has_parameters && parser_match(parser, TOKEN_LBRACE)) parser_parse_body(parser, node);
    } else {
        node = parser_create_variable_declaration_with_qualifiers(type.base, declarator.name, qualifiers);
        node->pointer_depth = type.depth;
        node->is_array = type.array != 0;
        node->array_size = type.array > 0 ? type.array : 0;     // or the initializer decides
        node->record = type.record;
        if (parser_match(parser, TOKEN_ASM)) {
            // The register to use when the variable is an operand of asm
            parser_advance(parser);
            parser_expect(parser, TOKEN_LPAREN);
            if (parser_match(parser, TOKEN_STRING)) node->register_name = strdup(parser->current_token.value);
            parser_expect(parser, TOKEN_STRING);
            parser_expect(parser, TOKEN_RPAREN);
        }
        parser_parse_attributes(parser, &attributes);
        node->align = attributes.align;
        if (parser_match(parser, TOKEN_ASSIGN)) {
            parser_advance(parser);
            node->data.var_decl.initializer = parser_match(parser, TOKEN_LBRACE)
                ? parser_parse_array_literal(parser) : parser_parse_expression(parser);
        }
    }
    node->is_weak = attributes.weak;
    node->section = attributes.section;
    node->line = declarator.line;
    node->column = declarator.column;
    free(declarator.name);
    return node;
}

Parser *parser_create(Lexer *lexer) {
    Parser *parser = calloc(1, sizeof(Parser));
    if (!parser) {
        error_fatal("Memory allocation failed for parser");
        return NULL;
    }

    parser->lexer = lexer;
    parser->current_token = lexer_next_token(lexer);
    parser->peek_token = lexer_next_token(lexer);
    parser->objc_mode = false; // Default to C mode
    parser_add_standard_types(parser);

    return parser;
}

void parser_destroy(Parser *parser) {
    if (parser) {
        parser_leave_scope(parser, (TypeScope){0, 0});
        type_free_all(parser->records);
        free(parser->type_names);
        free(parser);
    }
}

void parser_advance(Parser *parser) {
    parser->current_token = parser->peek_token;
    parser->peek_token = lexer_next_token(parser->lexer);
}

bool parser_match(Parser *parser, TokenType type) {
    return parser->current_token.type == type;
}

bool parser_expect(Parser *parser, TokenType type) {
    if (parser_match(parser, type)) {
        parser_advance(parser);
        return true;
    } else {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected %s, got %s",
                    token_type_to_string(type),
                    token_type_to_string(parser->current_token.type));
        return false;
    }
}

static bool parser_is_integer_word(TokenType type) {
    return type == TOKEN_INT || type == TOKEN_LONG || type == TOKEN_CHAR_KW ||
           type == TOKEN_SHORT || type == TOKEN_SIGNED || type == TOKEN_UNSIGNED;
}

bool parser_is_type_specifier(TokenType type) {
    return parser_is_integer_word(type) || type == TOKEN_VOID ||
           type == TOKEN_FLOAT || type == TOKEN_DOUBLE ||
           // Objective-C types
           type == TOKEN_ID || type == TOKEN_CLASS_KW || type == TOKEN_SEL ||
           type == TOKEN_IMP || type == TOKEN_BOOL_KW || type == TOKEN_INSTANCETYPE ||
           type == TOKEN_NSSTRING || type == TOKEN_NSARRAY ||
           type == TOKEN_NSDICTIONARY || type == TOKEN_NSOBJECT;
}

bool parser_is_objc_directive(TokenType type) {
    return type == TOKEN_AT_INTERFACE || type == TOKEN_AT_IMPLEMENTATION ||
           type == TOKEN_AT_PROTOCOL || type == TOKEN_AT_END ||
           type == TOKEN_AT_PROPERTY || type == TOKEN_AT_SYNTHESIZE ||
           type == TOKEN_AT_DYNAMIC || type == TOKEN_AT_CLASS;
}

// Reads an integer type. Its words may come in any order, as in "long unsigned
// int". long long is the same size as long, so it is treated as long.
static DataType parser_parse_integer_type(Parser *parser) {
    int line = parser->current_token.line, column = parser->current_token.column;
    int ints = 0, longs = 0, chars = 0, shorts = 0, signeds = 0, unsigneds = 0;
    while (parser_is_integer_word(parser->current_token.type)) {
        switch (parser->current_token.type) {
            case TOKEN_INT:      ints++; break;
            case TOKEN_LONG:     longs++; break;
            case TOKEN_CHAR_KW:  chars++; break;
            case TOKEN_SHORT:    shorts++; break;
            case TOKEN_SIGNED:   signeds++; break;
            default:             unsigneds++; break;
        }
        parser_advance(parser);
    }
    if (parser_match(parser, TOKEN_DOUBLE) || parser_match(parser, TOKEN_FLOAT)) {
        bool is_long = longs == 1 && !ints && !chars && !shorts && !signeds && !unsigneds &&
                       parser_match(parser, TOKEN_DOUBLE);
        error_syntax(line, column, is_long ? "'long double' is not supported" : "These words do not make a type");
        parser_advance(parser);
        return TYPE_DOUBLE;
    }
    if (ints > 1 || longs > 2 || chars > 1 || shorts > 1 || signeds + unsigneds > 1 ||
        (chars && (ints || longs || shorts)) || (shorts && longs)) {
        error_syntax(line, column, "These words do not make a type");
    }
    if (chars) return unsigneds ? TYPE_UNSIGNED_CHAR : signeds ? TYPE_SIGNED_CHAR : TYPE_CHAR;
    if (shorts) return unsigneds ? TYPE_UNSIGNED_SHORT : TYPE_SHORT;
    if (longs == 2 && pointer_size() < 8) return TYPE_LONG_LONG;
    if (longs) return unsigneds ? TYPE_UNSIGNED_LONG : TYPE_LONG;
    return unsigneds ? TYPE_UNSIGNED_INT : TYPE_INT;
}

DataType parser_parse_type_specifier(Parser *parser) {
    if (parser_is_integer_word(parser->current_token.type)) return parser_parse_integer_type(parser);

    DataType type = token_type_to_data_type(parser->current_token.type);
    if (type != TYPE_UNKNOWN) {
        parser_advance(parser);
        if ((type == TYPE_DOUBLE || type == TYPE_FLOAT) && parser_is_integer_word(parser->current_token.type)) {
            bool is_long = type == TYPE_DOUBLE && parser_match(parser, TOKEN_LONG);
            error_syntax(parser->current_token.line, parser->current_token.column,
                         is_long ? "'long double' is not supported" : "These words do not make a type");
            while (parser_is_integer_word(parser->current_token.type)) parser_advance(parser);
        }
        return type;
    }

    error_syntax(parser->current_token.line, parser->current_token.column,
                "Expected type specifier");
    return TYPE_UNKNOWN;
}

// Helper function to convert TokenType to DataType
DataType token_type_to_data_type(TokenType type) {
    switch (type) {
    case TOKEN_INT:         return TYPE_INT;
    case TOKEN_LONG:        return TYPE_LONG;
    case TOKEN_CHAR_KW:     return TYPE_CHAR;
    case TOKEN_VOID:        return TYPE_VOID;
    case TOKEN_FLOAT:       return TYPE_FLOAT;
    case TOKEN_DOUBLE:      return TYPE_DOUBLE;
    case TOKEN_BOOL_KW:     return TYPE_BOOL;
    // Objective-C types
    case TOKEN_ID:          return TYPE_ID;
    case TOKEN_CLASS_KW:    return TYPE_CLASS;
    case TOKEN_SEL:         return TYPE_SEL;
    case TOKEN_INSTANCETYPE: return TYPE_ID; // instancetype is essentially id
    default:                return TYPE_UNKNOWN;
    }
}

ASTNode *parser_parse_program(Parser *parser) {
    ASTNode *program = ast_create_program();
    int last_line = -1;
    int last_column = -1;
    int stuck_count = 0;

    while (!parser_match(parser, TOKEN_EOF)) {
        // Prevent infinite loops on same position
        if (parser->current_token.line == last_line &&
            parser->current_token.column == last_column) {
            stuck_count++;
            if (stuck_count > 10) {
                fprintf(stderr, "Error: Parser stuck at line %d, column %d with token type %d. Skipping to next line.\n",
                       parser->current_token.line, parser->current_token.column, parser->current_token.type);

                // Force advance until we get to a different line or EOF
                int current_line = parser->current_token.line;
                while (parser->current_token.line == current_line &&
                       !parser_match(parser, TOKEN_EOF)) {
                    parser_advance(parser);
                }
                stuck_count = 0;
                last_line = -1;
                last_column = -1;
                continue;
            }
        } else {
            last_line = parser->current_token.line;
            last_column = parser->current_token.column;
            stuck_count = 0;
        }

        // Skip any UNKNOWN tokens with better error reporting
        if (parser->current_token.type == TOKEN_UNKNOWN) {
            fprintf(stderr, "Warning: Skipping unknown token at line %d, column %d: '%.20s'\n",
                   parser->current_token.line, parser->current_token.column,
                   parser->current_token.value ? parser->current_token.value : "");
            parser_advance(parser);
            continue;
        }

        ASTNode *declaration = NULL;
        int errors_before = error_count();

        // Check for Objective-C directives first
        if (parser_is_objc_directive(parser->current_token.type)) {
            parser->objc_mode = true;
            declaration = parser_parse_objc_declaration(parser);
        } else {
            declaration = parser_parse_declaration_extended(parser);
            if (!declaration && error_count() == errors_before) {
                if (parser_match(parser, TOKEN_IDENTIFIER)) {
                    error_syntax(parser->current_token.line, parser->current_token.column,
                                 "Unknown type name '%s'", parser->current_token.value);
                } else {
                    error_syntax(parser->current_token.line, parser->current_token.column,
                                 "Expected a declaration, got %s",
                                 token_type_to_string(parser->current_token.type));
                }
            }
        }

        if (declaration) {
            while (declaration) {
                ASTNode *next = declaration->next_declared;
                declaration->next_declared = NULL;
                ast_add_declaration(program, declaration);
                declaration = next;
            }
        } else {
            // Skip to next potential declaration with safety check
            int skip_line = parser->current_token.line;
            int skip_column = parser->current_token.column;
            int skip_attempts = 0;

            while (!parser_match(parser, TOKEN_EOF) &&
                   !parser_is_type_specifier(parser->current_token.type) &&
                   !parser_is_objc_directive(parser->current_token.type)) {
                parser_advance(parser);
                skip_attempts++;

                // Don't get stuck skipping on the same position
                if (parser->current_token.line != skip_line ||
                    parser->current_token.column != skip_column) {
                    break;
                }

                // Safety valve - don't skip forever
                if (skip_attempts > 50) {
                    fprintf(stderr, "Warning: Excessive skipping at line %d, column %d. Moving to next line.\n",
                           skip_line, skip_column);
                    // Force move to next line
                    while (parser->current_token.line == skip_line &&
                           !parser_match(parser, TOKEN_EOF)) {
                        parser_advance(parser);
                    }
                    break;
                }
            }
        }
    }

    return program;
}

// What can come before or after the type in a declaration
typedef struct {
    bool is_static, is_extern, is_inline, is_register;
    TypeQualifier qualifiers;
    Attributes attributes;
} Specifiers;

static void parser_parse_specifiers(Parser *parser, Specifiers *specifiers) {
    while (true) {
        const char *word = parser_match(parser, TOKEN_IDENTIFIER) ? parser->current_token.value : "";
        if (parser_match(parser, TOKEN_STATIC)) {
            specifiers->is_static = true;
        } else if (parser_match(parser, TOKEN_EXTERN)) {
            specifiers->is_extern = true;
        } else if (strcmp(word, "inline") == 0 || strcmp(word, "__inline") == 0 ||
                   strcmp(word, "__inline__") == 0) {
            specifiers->is_inline = true;
        } else if (strcmp(word, "register") == 0) {
            specifiers->is_register = true;
        } else if (strcmp(word, "__attribute__") == 0 || strcmp(word, "__attribute") == 0) {
            parser_parse_attributes(parser, &specifiers->attributes);
            continue;
        } else if (parser_is_type_qualifier(parser->current_token.type)) {
            specifiers->qualifiers |= parser_parse_type_qualifiers(parser);
            continue;
        } else if (strcmp(word, "_Noreturn") != 0) {
            return;
        }
        parser_advance(parser);
    }
}

// Parses a declaration, outside a function or inside one
ASTNode *parser_parse_declaration(Parser *parser) {
    if (parser_parse_static_assert(parser)) return ast_create_struct(NULL);
    Specifiers specifiers = {0};
    int start_line = parser->current_token.line, start_column = parser->current_token.column;
    parser_parse_specifiers(parser, &specifiers);

    if (parser_match(parser, TOKEN_SEMICOLON)) {
        parser_advance(parser);     // nothing declared, as in __attribute__((fallthrough));
        return ast_create_struct(NULL);
    }
    if (!parser_starts_type(parser, parser->current_token)) {
        parser_reject_reserved(parser);
        return NULL;
    }
    TypeSpec type = parser_parse_base_type(parser);

    // They may follow the type too ("int const x")
    parser_parse_specifiers(parser, &specifiers);
    if (specifiers.is_static && specifiers.is_extern) {
        error_syntax(start_line, start_column, "A declaration cannot be both static and extern");
    }

    if (parser_match(parser, TOKEN_SEMICOLON)) {
        parser_advance(parser);     // only declares the type
        return ast_create_struct(type.record ? type.record->tag : NULL);
    }

    ASTNode *first = NULL, **link = &first;
    while (true) {
        ASTNode *node = parser_parse_declarator(parser, type, specifiers.qualifiers);
        if (!node) {
            // Skip the rest, so that it isn't read as another declaration
            if (first) parser_skip_member(parser);
            return first;
        }
        node->is_static = specifiers.is_static;
        node->is_extern = specifiers.is_extern;
        node->is_weak |= specifiers.attributes.weak;
        if (specifiers.attributes.section && !node->section) node->section = strdup(specifiers.attributes.section);
        if (node->register_name && (!specifiers.is_register || node->is_static || node->is_extern)) {
            error_syntax(node->line, node->column, "asm(\"%s\") is only supported on a register variable", node->register_name);
        }
        *link = node;
        link = &node->next_declared;
        if (node->type == AST_FUNCTION_DECLARATION) {
            node->is_used |= specifiers.attributes.used;
            node->is_inline = specifiers.is_inline;
            if (node->data.function_decl.body) return first;
        } else {
            if (specifiers.attributes.align > node->align) node->align = specifiers.attributes.align;
            if (specifiers.is_inline) error_syntax(start_line, start_column, "Only a function can be inline");
        }
        if (!parser_match(parser, TOKEN_COMMA)) break;
        parser_advance(parser);
    }
    parser_expect(parser, TOKEN_SEMICOLON);
    return first;
}

// Helper function to create variable declaration with qualifiers
ASTNode *parser_create_variable_declaration_with_qualifiers(
    DataType type, const char *name, TypeQualifier qualifiers) {

    ASTNode *node = ast_create_var_decl(type, name, NULL);
    if (node) {
        node->data.var_decl.qualifiers = qualifiers;
        node->data.var_decl.is_const = (qualifiers & QUAL_CONST) != 0;
        node->data.var_decl.is_volatile = (qualifiers & QUAL_VOLATILE) != 0;
    }
    return node;
}
// Objective-C parsing functions
ASTNode *parser_parse_objc_declaration(Parser *parser) {
    switch (parser->current_token.type) {
        case TOKEN_AT_INTERFACE:
            return parser_parse_objc_interface(parser);
        case TOKEN_AT_IMPLEMENTATION:
            return parser_parse_objc_implementation(parser);
        case TOKEN_AT_PROTOCOL:
            return parser_parse_objc_protocol(parser);
        case TOKEN_AT_PROPERTY:
            return parser_parse_objc_property(parser);
        case TOKEN_AT_SYNTHESIZE:
            return parser_parse_objc_synthesize(parser);
        case TOKEN_AT_DYNAMIC:
            return parser_parse_objc_dynamic(parser);
        case TOKEN_AT_CLASS:
            return parser_parse_objc_class_forward(parser);
        default:
            error_syntax(parser->current_token.line, parser->current_token.column,
                        "Unexpected Objective-C directive");
            return NULL;
    }
}

ASTNode *parser_parse_objc_interface(Parser *parser) {
    parser_advance(parser); // consume '@interface'

    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected class name after @interface");
        return NULL;
    }

    char *class_name = strdup(parser->current_token.value);
    parser_advance(parser);

    // Parse optional superclass
    char *superclass_name = NULL;
    if (parser_match(parser, TOKEN_COLON)) {
        parser_advance(parser);
        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            superclass_name = strdup(parser->current_token.value);
            parser_advance(parser);
        }
    }

    // Parse optional protocol list <Protocol1, Protocol2>
    ASTNode **protocols = NULL;
    int protocol_count = 0;
    parser_expect(parser, TOKEN_GREATER);
    (void)protocols; // Suppress unused warning
    if (parser_match(parser, TOKEN_LESS)) {
        parser_advance(parser);
        // Parse protocol list (simplified)
        while (!parser_match(parser, TOKEN_GREATER) && !parser_match(parser, TOKEN_EOF)) {
            if (parser_match(parser, TOKEN_IDENTIFIER)) {
                protocol_count++;
                parser_advance(parser);
            }
            if (parser_match(parser, TOKEN_COMMA)) {
                parser_advance(parser);
            }
        }
        parser_expect(parser, TOKEN_GREATER);
    }

    // Create interface node
    ASTNode *interface = ast_create_objc_interface(class_name, superclass_name);

    // Parse interface body until @end
    while (!parser_match(parser, TOKEN_AT_END) && !parser_match(parser, TOKEN_EOF)) {
        ASTNode *member = NULL;

        if (parser_match(parser, TOKEN_AT_PROPERTY)) {
            member = parser_parse_objc_property(parser);
        } else if (parser_match(parser, TOKEN_MINUS) || parser_match(parser, TOKEN_PLUS)) {
            member = parser_parse_objc_method_declaration(parser);
        } else {
            // Skip unknown tokens in interface
            parser_advance(parser);
            continue;
        }

        if (member) {
            ast_add_objc_interface_member(interface, member);
        }
    }

    parser_expect(parser, TOKEN_AT_END);

    free(class_name);
    if (superclass_name) free(superclass_name);
    return interface;
}

ASTNode *parser_parse_objc_implementation(Parser *parser) {
    parser_advance(parser); // consume '@implementation'

    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected class name after @implementation");
        return NULL;
    }

    char *class_name = strdup(parser->current_token.value);
    parser_advance(parser);

    // Parse optional category name (ClassName)
    char *category_name = NULL;
    if (parser_match(parser, TOKEN_LPAREN)) {
        parser_advance(parser);
        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            category_name = strdup(parser->current_token.value);
            parser_advance(parser);
        }
        parser_expect(parser, TOKEN_RPAREN);
    }

    // Create implementation node
    ASTNode *implementation = ast_create_objc_implementation(class_name, category_name);

    // Parse implementation body until @end
    while (!parser_match(parser, TOKEN_AT_END) && !parser_match(parser, TOKEN_EOF)) {
        ASTNode *member = NULL;

        if (parser_match(parser, TOKEN_AT_SYNTHESIZE)) {
            member = parser_parse_objc_synthesize(parser);
        } else if (parser_match(parser, TOKEN_AT_DYNAMIC)) {
            member = parser_parse_objc_dynamic(parser);
        } else if (parser_match(parser, TOKEN_MINUS) || parser_match(parser, TOKEN_PLUS)) {
            member = parser_parse_objc_method_implementation(parser);
        } else {
            // Skip unknown tokens in implementation
            parser_advance(parser);
            continue;
        }

        if (member) {
            ast_add_objc_implementation_member(implementation, member);
        }
    }

    parser_expect(parser, TOKEN_AT_END);

    free(class_name);
    if (category_name) free(category_name);
    return implementation;
}

ASTNode *parser_parse_objc_method_declaration(Parser *parser) {
    ObjCMethodType method_type = OBJC_INSTANCE_METHOD;

    if (parser_match(parser, TOKEN_PLUS)) {
        method_type = OBJC_CLASS_METHOD;
        parser_advance(parser);
    } else if (parser_match(parser, TOKEN_MINUS)) {
        method_type = OBJC_INSTANCE_METHOD;
        parser_advance(parser);
    }

    // Parse return type (returnType)
    DataType return_type = TYPE_VOID;
    if (parser_match(parser, TOKEN_LPAREN)) {
        parser_advance(parser);
        if (parser_is_type_specifier(parser->current_token.type)) {
            return_type = parser_parse_type_specifier(parser);
        }
        parser_expect(parser, TOKEN_RPAREN);
    }

    // Parse method selector and parameters
    char *selector = parser_parse_objc_method_selector(parser);

    parser_expect(parser, TOKEN_SEMICOLON);

    ASTNode *method = ast_create_objc_method(method_type, return_type, selector, NULL);
    free(selector);
    return method;
}

ASTNode *parser_parse_objc_method_implementation(Parser *parser) {
    ObjCMethodType method_type = OBJC_INSTANCE_METHOD;

    if (parser_match(parser, TOKEN_PLUS)) {
        method_type = OBJC_CLASS_METHOD;
        parser_advance(parser);
    } else if (parser_match(parser, TOKEN_MINUS)) {
        method_type = OBJC_INSTANCE_METHOD;
        parser_advance(parser);
    }

    // Parse return type (returnType)
    DataType return_type = TYPE_VOID;
    if (parser_match(parser, TOKEN_LPAREN)) {
        parser_advance(parser);
        if (parser_is_type_specifier(parser->current_token.type)) {
            return_type = parser_parse_type_specifier(parser);
        }
        parser_expect(parser, TOKEN_RPAREN);
    }

    // Parse method selector and parameters
    char *selector = parser_parse_objc_method_selector(parser);

    // Parse method body
    ASTNode *body = parser_parse_compound_statement(parser);

    ASTNode *method = ast_create_objc_method(method_type, return_type, selector, body);
    free(selector);
    return method;
}

char *parser_parse_objc_method_selector(Parser *parser) {
    char *selector = malloc(256);
    selector[0] = '\0';

    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        free(selector);
        return NULL;
    }

    // Simple method: methodName
    strcat(selector, parser->current_token.value);
    parser_advance(parser);

    // Check for parameters: methodName:(type)param withParam:(type)param2
    while (parser_match(parser, TOKEN_COLON)) {
        strcat(selector, ":");
        parser_advance(parser);

        // Skip parameter type and name
        if (parser_match(parser, TOKEN_LPAREN)) {
            parser_advance(parser);
            if (parser_is_type_specifier(parser->current_token.type)) {
                parser_advance(parser);
            }
            parser_expect(parser, TOKEN_RPAREN);
        }

        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            parser_advance(parser); // parameter name
        }

        // Additional selector parts
        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            strcat(selector, " ");
            strcat(selector, parser->current_token.value);
            parser_advance(parser);
        }
    }

    return selector;
}

ASTNode *parser_parse_objc_property(Parser *parser) {
    parser_advance(parser); // consume '@property'

    // Parse property attributes (atomic, nonatomic, retain, etc.)
    ObjCPropertyAttributes attributes = 0;
    if (parser_match(parser, TOKEN_LPAREN)) {
        parser_advance(parser);

        do {
            if (parser_match(parser, TOKEN_ATOMIC)) {
                attributes |= OBJC_PROPERTY_ATOMIC;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_NONATOMIC)) {
                attributes |= OBJC_PROPERTY_NONATOMIC;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_RETAIN)) {
                attributes |= OBJC_PROPERTY_RETAIN;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_ASSIGN_ATTR)) {
                attributes |= OBJC_PROPERTY_ASSIGN;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_COPY)) {
                attributes |= OBJC_PROPERTY_COPY;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_WEAK)) {
                attributes |= OBJC_PROPERTY_WEAK;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_STRONG)) {
                attributes |= OBJC_PROPERTY_STRONG;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_READONLY)) {
                attributes |= OBJC_PROPERTY_READONLY;
                parser_advance(parser);
            } else if (parser_match(parser, TOKEN_READWRITE)) {
                attributes |= OBJC_PROPERTY_READWRITE;
                parser_advance(parser);
            } else {
                break;
            }

            if (parser_match(parser, TOKEN_COMMA)) {
                parser_advance(parser);
            }
        } while (true);

        parser_expect(parser, TOKEN_RPAREN);
    }

    // Parse property type
    DataType property_type = TYPE_UNKNOWN;
    if (parser_is_type_specifier(parser->current_token.type)) {
        property_type = parser_parse_type_specifier(parser);
    }

    // Handle pointer types (id*, NSString*, etc.)
    while (parser_match(parser, TOKEN_MULTIPLY)) {
        property_type = TYPE_POINTER;
        parser_advance(parser);
    }

    // Parse property name
    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected property name");
        return NULL;
    }

    char *property_name = strdup(parser->current_token.value);
    parser_advance(parser);

    parser_expect(parser, TOKEN_SEMICOLON);

    ASTNode *property = ast_create_objc_property(property_type, property_name, attributes);
    free(property_name);
    return property;
}

ASTNode *parser_parse_objc_synthesize(Parser *parser) {
    parser_advance(parser); // consume '@synthesize'

    // Parse property list: @synthesize prop1, prop2 = ivar2;
    while (parser_match(parser, TOKEN_IDENTIFIER)) {
        char *property_name = strdup(parser->current_token.value);
        parser_advance(parser);

        // Optional backing ivar: property = ivar
        char *ivar_name = NULL;
        if (parser_match(parser, TOKEN_ASSIGN)) {
            parser_advance(parser);
            if (parser_match(parser, TOKEN_IDENTIFIER)) {
                ivar_name = strdup(parser->current_token.value);
                parser_advance(parser);
            }
        }

        // Keep this line:
        ast_destroy(ast_create_objc_synthesize(property_name, ivar_name));
        
        free(property_name);
        if (ivar_name) free(ivar_name);

        if (parser_match(parser, TOKEN_COMMA)) {
            parser_advance(parser);
        } else {
            break;
        }
    }

    parser_expect(parser, TOKEN_SEMICOLON);
    return NULL; // Return appropriate synthesize node
}

ASTNode *parser_parse_objc_dynamic(Parser *parser) {
    parser_advance(parser); // consume '@dynamic'

    // Parse property list: @dynamic prop1, prop2;
    while (parser_match(parser, TOKEN_IDENTIFIER)) {
        parser_advance(parser);
        if (parser_match(parser, TOKEN_COMMA)) {
            parser_advance(parser);
        } else {
            break;
        }
    }

    parser_expect(parser, TOKEN_SEMICOLON);
    return NULL; // Return appropriate dynamic node
}

ASTNode *parser_parse_objc_protocol(Parser *parser) {
    parser_advance(parser); // consume '@protocol'

    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected protocol name");
        return NULL;
    }

    char *protocol_name = strdup(parser->current_token.value);
    parser_advance(parser);

    ASTNode *protocol = ast_create_objc_protocol(protocol_name);

    // Parse protocol body until @end
    while (!parser_match(parser, TOKEN_AT_END) && !parser_match(parser, TOKEN_EOF)) {
        if (parser_match(parser, TOKEN_OPTIONAL)) {
            parser_advance(parser);
            // Methods following are optional
        } else if (parser_match(parser, TOKEN_REQUIRED)) {
            parser_advance(parser);
            // Methods following are required
        } else if (parser_match(parser, TOKEN_MINUS) || parser_match(parser, TOKEN_PLUS)) {
            ASTNode *method = parser_parse_objc_method_declaration(parser);
            if (method) {
                ast_add_objc_protocol_method(protocol, method);
            }
        } else if (parser_match(parser, TOKEN_AT_PROPERTY)) {
            ASTNode *property = parser_parse_objc_property(parser);
            if (property) {
                ast_add_objc_protocol_property(protocol, property);
            }
        } else {
            parser_advance(parser);
        }
    }

    parser_expect(parser, TOKEN_AT_END);

    free(protocol_name);
    return protocol;
}

ASTNode *parser_parse_objc_class_forward(Parser *parser) {
    parser_advance(parser); // consume '@class'

    // Parse class list: @class Class1, Class2;
    while (parser_match(parser, TOKEN_IDENTIFIER)) {
        parser_advance(parser);
        if (parser_match(parser, TOKEN_COMMA)) {
            parser_advance(parser);
        } else {
            break;
        }
    }

    parser_expect(parser, TOKEN_SEMICOLON);
    return NULL; // Return appropriate forward declaration node
}

// Enhanced primary expression parsing for Objective-C
// Makes a number node from the current token. As in C, the type is the first of
// int, unsigned int, long and unsigned long that the value fits in; a decimal
// number is only unsigned if it has a u suffix.
static ASTNode *parser_parse_number(Parser *parser) {
    const char *text = parser->current_token.value;
    char *end;
    bool hex = text[0] == '0' && (text[1] == 'x' || text[1] == 'X');
    if (strpbrk(text, hex ? ".pP" : ".eE")) {
        double number = strtod(text, &end);
        bool is_float = *end == 'f' || *end == 'F';
        if (*end == 'l' || *end == 'L') {
            error_syntax(parser->current_token.line, parser->current_token.column, "'long double' is not supported");
        } else if (end == text || end[is_float] || (hex && !strpbrk(text, "pP"))) {
            error_syntax(parser->current_token.line, parser->current_token.column, "Unsupported number '%s'", text);
        }
        return is_float ? ast_create_float_literal(strtof(text, NULL)) : ast_create_double_literal(number);
    }
    errno = 0;
    unsigned long value = strtoul(text, &end, 0);
    bool too_large = errno != 0;
    bool digits = end != text;
    bool wide = false;      // a long long on a CPU without them
    int us = 0, ls = 0;
    for (; *end && strchr("uUlL", *end); end++) {
        if (*end == 'u' || *end == 'U') {
            us++;
        } else {
            ls++;
            if (end[1] == *end) {          // LL, but not Ll
                end++;
                wide = pointer_size() < 8;
            }
        }
    }
    if (!digits || *end || us > 1 || ls > 1) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                     "Unsupported number '%s'", text);
    } else if (too_large || (value > LONG_MAX && !us && text[0] != '0')) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                     "Number '%s' is too large", text);
    }

    bool may_be_unsigned = us || text[0] == '0';
    // On a 32-bit CPU only a long long would hold it
    if (pointer_size() < 8 && !too_large && (wide || value > UINT_MAX || (value > INT_MAX && !may_be_unsigned))) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                     "Number '%s' needs a 64-bit type, which is not supported for this CPU yet", text);
    }
    DataType type;
    if (!ls && !us && value <= INT_MAX) type = TYPE_INT;
    else if (!ls && may_be_unsigned && value <= UINT_MAX) type = TYPE_UNSIGNED_INT;
    else if (!us && value <= (pointer_size() < 8 ? INT_MAX : LONG_MAX)) type = TYPE_LONG;
    else type = TYPE_UNSIGNED_LONG;
    return ast_create_number((long)value, type);
}

// Finds a member, also inside anonymous ones, and adds up its offset
static RecordField *parser_member_offset(RecordType *record, const char *name, long *offset) {
    RecordField *field = parser_find_field(record, name);
    if (!field) return NULL;
    *offset += field->offset;
    return field->name ? field : parser_member_offset(field->record, name, offset);
}

// Finds the type of a variable, or of a member or element of one. Returns false
// for any other expression; those are left to the code generator.
static bool parser_variable_type(Parser *parser, ASTNode *node, TypeSpec *type) {
    if (!node) return false;
    if (node->type == AST_IDENTIFIER) {
        TypeName *found = parser_find_name(parser, node->data.identifier.name);
        if (!found || found->is_type || found->is_constant) return false;
        *type = found->type;
        return true;
    }
    bool is_member = node->type == AST_MEMBER_ACCESS, is_arrow = is_member && node->data.binary_expr.operator == TOKEN_ARROW;
    ASTNode *base = is_member ? node->data.binary_expr.left :
                    node->type == AST_ARRAY_ACCESS ? node->data.array_access.array_expr :
                    node->type == AST_POINTER_DEREFERENCE ? node->data.pointer_deref.operand : NULL;
    if (!parser_variable_type(parser, base, type)) return false;
    if (!is_member || is_arrow) {
        if (type->array) type->array = 0;
        else if (type->depth) type->depth--;
        else return false;
        if (!type->depth && type->record && type->record->kind == RECORD_ARRAY) *type = type->record->inner;
        if (!is_member) return true;
    }
    if (type->array || type->depth || !type->record || type->record->kind != RECORD_STRUCT) return false;
    long offset = 0;
    RecordField *field = parser_member_offset(type->record, node->data.binary_expr.right->data.identifier.name, &offset);
    if (field) *type = (TypeSpec){field->base, field->depth, field->array, field->record};
    return field != NULL;
}

// Parses offsetof(type, member.member[index])
static ASTNode *parser_parse_offsetof(Parser *parser) {
    int line = parser->current_token.line, column = parser->current_token.column;
    long offset = 0;
    parser_advance(parser);
    parser_expect(parser, TOKEN_LPAREN);
    TypeSpec type = {TYPE_INT, 0, 0, NULL};
    if (parser_starts_type(parser, parser->current_token)) type = parser_parse_type_name(parser);
    parser_expect(parser, TOKEN_COMMA);
    bool first = true, failed = false;
    while (!failed && !parser_match(parser, TOKEN_RPAREN) && !parser_match(parser, TOKEN_EOF)) {
        if (!first && parser_match(parser, TOKEN_LBRACKET)) {
            long index = 0;
            parser_advance(parser);
            failed = !parser_parse_constant(parser, &index, NULL) || !type.array;
            parser_expect(parser, TOKEN_RBRACKET);
            type.array = 0;
            if (type.record && type.record->kind == RECORD_ARRAY && !type.depth) type = type.record->inner;
            offset += index * type_spec_size(type);
            continue;
        }
        if (!first) parser_expect(parser, TOKEN_DOT);
        first = false;
        bool is_record = type.record && type.record->kind == RECORD_STRUCT && !type.depth && !type.array;
        RecordField *field = is_record && parser_match(parser, TOKEN_IDENTIFIER) ?
                             parser_member_offset(type.record, parser->current_token.value, &offset) : NULL;
        failed = !field;
        if (field) type = (TypeSpec){field->base, field->depth, field->array, field->record};
        parser_advance(parser);
    }
    if (failed || first) error_syntax(line, column, "offsetof needs a struct and one of its members");
    while (failed && !parser_match(parser, TOKEN_RPAREN) && !parser_match(parser, TOKEN_EOF)) parser_advance(parser);
    parser_expect(parser, TOKEN_RPAREN);
    return ast_create_number(offset, TYPE_UNSIGNED_LONG);
}

// Parses va_arg(list, type)
static ASTNode *parser_parse_va_arg(Parser *parser) {
    ASTNode *node = calloc(1, sizeof(ASTNode));
    if (!node) error_fatal("Memory allocation failed");
    node->type = AST_VA_ARG;
    node->line = parser->current_token.line;
    node->column = parser->current_token.column;
    parser_advance(parser);
    parser_expect(parser, TOKEN_LPAREN);
    node->data.cast_expr.operand = parser_parse_expression(parser);
    parser_expect(parser, TOKEN_COMMA);
    TypeSpec type = {TYPE_INT, 0, 0, NULL};
    if (parser_starts_type(parser, parser->current_token)) type = parser_parse_type_name(parser);
    else error_syntax(parser->current_token.line, parser->current_token.column, "va_arg needs a type");
    if (type.array || parser_is_function_type(type)) {
        error_syntax(node->line, node->column, "va_arg cannot give an array or a function");
    }
    node->data.cast_expr.target_type = type.base;
    node->pointer_depth = type.depth;
    node->record = type.record;
    parser_expect(parser, TOKEN_RPAREN);
    return node;
}

ASTNode *parser_parse_primary_expression(Parser *parser) {
    ASTNode *primary = NULL;

    switch (parser->current_token.type) {
        case TOKEN_NUMBER: {
            primary = parser_parse_number(parser);
            parser_advance(parser);
            break;
        }
        case TOKEN_STRING: {
            // Adjacent literals are joined
            char *text = strdup(parser->current_token.value);
            parser_advance(parser);
            while (parser_match(parser, TOKEN_STRING)) {
                size_t size = strlen(text) + strlen(parser->current_token.value) + 1;
                text = realloc(text, size);
                strcat(text, parser->current_token.value);
                parser_advance(parser);
            }
            primary = ast_create_string(text);
            free(text);
            break;
        }
        case TOKEN_CHAR: {
            primary = ast_create_number(parser->current_token.literal.int_value, TYPE_INT);
            parser_advance(parser);
            break;
        }
        case TOKEN_NSSTRING_LITERAL: {
            primary = ast_create_objc_string(parser->current_token.value);
            parser_advance(parser);
            break;
        }
        case TOKEN_YES: {
            primary = ast_create_objc_boolean(true);
            parser_advance(parser);
            break;
        }
        case TOKEN_NO: {
            primary = ast_create_objc_boolean(false);
            parser_advance(parser);
            break;
        }
        case TOKEN_NIL: {
            primary = ast_create_objc_nil();
            parser_advance(parser);
            break;
        }
        case TOKEN_SELF: {
            primary = ast_create_objc_self();
            parser_advance(parser);
            break;
        }
        case TOKEN_SUPER: {
            primary = ast_create_objc_super();
            parser_advance(parser);
            break;
        }
        case TOKEN_IDENTIFIER: {
            parser_reject_reserved(parser);
            if (parser->peek_token.type == TOKEN_LPAREN) {
                const char *word = parser->current_token.value;
                if (strcmp(word, "__builtin_offsetof") == 0 || strcmp(word, "offsetof") == 0) {
                    return parser_parse_offsetof(parser);
                }
                if (strcmp(word, "__builtin_va_arg") == 0 || strcmp(word, "va_arg") == 0) {
                    return parser_parse_va_arg(parser);
                }
            }
            TypeName *constant = parser_find_name(parser, parser->current_token.value);
            if (constant && constant->is_constant) {
                primary = ast_create_number(constant->value, constant->type.base);
                primary->line = parser->current_token.line;
                primary->column = parser->current_token.column;
                parser_advance(parser);
                break;
            }
            primary = ast_create_identifier(parser->current_token.value);
            primary->line = parser->current_token.line;
            primary->column = parser->current_token.column;
            parser_advance(parser);
            break;
        }
        case TOKEN_LPAREN: {
            parser_advance(parser);
            primary = parser_parse_comma_expression(parser);
            parser_expect(parser, TOKEN_RPAREN);
            break;
        }
        case TOKEN_LBRACKET: {
            // Objective-C message send [receiver message]
            primary = parser_parse_objc_message_send(parser);
            break;
        }
        case TOKEN_AT_SELECTOR: {
            primary = parser_parse_objc_selector_expression(parser);
            break;
        }
        case TOKEN_AT_ENCODE: {
            primary = parser_parse_objc_encode_expression(parser);
            break;
        }
        default:
            error_syntax(parser->current_token.line, parser->current_token.column,
                        "Expected primary expression, got %s",
                        token_type_to_string(parser->current_token.type));
            // CRITICAL FIX: Advance the parser to prevent infinite loop
            parser_advance(parser);
            return NULL;
    }

    // Handle function calls and property access
    if (primary && primary->type == AST_IDENTIFIER) {
        if (parser_match(parser, TOKEN_LPAREN)) {
            primary = parser_parse_call_expression(parser, primary);
        } else if (parser->objc_mode && parser_match(parser, TOKEN_DOT)) {
            primary = parser_parse_property_access(parser, primary);
        }
    }

    return primary;
}

ASTNode *parser_parse_objc_message_send(Parser *parser) {
    parser_advance(parser); // consume '['

    // Parse receiver
    ASTNode *receiver = parser_parse_expression(parser);

    // Parse selector and arguments
    char *selector = malloc(256);
    selector[0] = '\0';

    if (parser_match(parser, TOKEN_IDENTIFIER)) {
        strcat(selector, parser->current_token.value);
        parser_advance(parser);

        // Handle method with arguments: [obj method:arg1 withArg:arg2]
        while (parser_match(parser, TOKEN_COLON)) {
            strcat(selector, ":");
            parser_advance(parser);

            // Parse argument
            ASTNode *arg = parser_parse_expression(parser);
            (void)arg; // TODO: Store argument properly

            // Additional selector parts
            if (parser_match(parser, TOKEN_IDENTIFIER)) {
                strcat(selector, " ");
                strcat(selector, parser->current_token.value);
                parser_advance(parser);
            }
        }
    }

    parser_expect(parser, TOKEN_RBRACKET);

    ASTNode *message = ast_create_objc_message_send(receiver, selector);
    free(selector);
    return message;
}

ASTNode *parser_parse_objc_selector_expression(Parser *parser) {
    parser_advance(parser); // consume '@selector'
    parser_expect(parser, TOKEN_LPAREN);

    char *selector_name = strdup(parser->current_token.value);
    parser_advance(parser);

    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *selector = ast_create_objc_selector(selector_name);
    free(selector_name);
    return selector;
}

ASTNode *parser_parse_objc_encode_expression(Parser *parser) {
    parser_advance(parser); // consume '@encode'
    parser_expect(parser, TOKEN_LPAREN);

    // Parse type to encode
    DataType type = parser_parse_type_specifier(parser);

    parser_expect(parser, TOKEN_RPAREN);

    return ast_create_objc_encode(type);
}

ASTNode *parser_parse_property_access(Parser *parser, ASTNode *object) {
    parser_advance(parser); // consume '.'

    if (!parser_match(parser, TOKEN_IDENTIFIER)) {
        error_syntax(parser->current_token.line, parser->current_token.column,
                    "Expected property name after '.'");
        return object;
    }

    char *property_name = strdup(parser->current_token.value);
    parser_advance(parser);

    ASTNode *access = ast_create_property_access(object, property_name);
    free(property_name);
    return access;
}

// Rest of the original parser functions remain the same...

ASTNode *parser_create_function_declaration(DataType return_type, const char *name) {
    // This should match your AST creation functions
    // Adjust according to your actual AST API
    return ast_create_function_decl(return_type, name, NULL, NULL);
}

// Helper function to create variable declaration
ASTNode *parser_create_variable_declaration(DataType type, const char *name) {
    // This should match your AST creation functions
    // Adjust according to your actual AST API
    return ast_create_var_decl(type, name, NULL);
}

ASTNode *parser_parse_variable_declaration(Parser *parser, DataType var_type) {
    ASTNode *initializer = NULL;

    if (parser_match(parser, TOKEN_ASSIGN)) {
        parser_advance(parser);
        initializer = parser_parse_expression(parser);
    }

    parser_expect(parser, TOKEN_SEMICOLON);

    return ast_create_var_decl(var_type, "", initializer);
}

static ASTNode *parser_create_statement(ASTNodeType type, Token at) {
    ASTNode *node = calloc(1, sizeof(ASTNode));
    if (!node) error_fatal("Memory allocation failed");
    node->type = type;
    node->line = at.line;
    node->column = at.column;
    return node;
}

// True if a declaration starts here, in a function
static bool parser_starts_declaration(Parser *parser) {
    return parser_match(parser, TOKEN_STATIC) || parser_match(parser, TOKEN_EXTERN) ||
           parser_match(parser, TOKEN_TYPEDEF) || parser_starts_type(parser, parser->current_token) ||
           (parser_match(parser, TOKEN_IDENTIFIER) &&
            (strcmp(parser->current_token.value, "__attribute__") == 0 ||
             strcmp(parser->current_token.value, "__attribute") == 0 ||
             strcmp(parser->current_token.value, "_Static_assert") == 0 ||
             strcmp(parser->current_token.value, "register") == 0));
}

// Parses the statement after "name:", "case value:" or "default:"
static ASTNode *parser_parse_labelled(Parser *parser, ASTNode *label) {
    parser_expect(parser, TOKEN_COLON);
    // Since C23 a declaration or the end of the block can follow; the block reads those
    if (!parser_match(parser, TOKEN_RBRACE) && !parser_starts_declaration(parser)) {
        label->data.label_stmt.statement = parser_parse_statement(parser);
    }
    return label;
}

// Parses the statements that start with a name: labels, and the keywords that
// the lexer has no token for. Returns NULL if it is none of them.
static ASTNode *parser_parse_named_statement(Parser *parser) {
    Token at = parser->current_token;
    const char *word = at.value;
    if (strcmp(word, "do") == 0) {
        ASTNode *node = parser_create_statement(AST_DO_STATEMENT, at);
        parser_advance(parser);
        node->data.while_stmt.body = parser_parse_statement(parser);
        parser_expect(parser, TOKEN_WHILE);
        parser_expect(parser, TOKEN_LPAREN);
        node->data.while_stmt.condition = parser_parse_comma_expression(parser);
        parser_expect(parser, TOKEN_RPAREN);
        parser_expect(parser, TOKEN_SEMICOLON);
        return node;
    }
    if (strcmp(word, "switch") == 0) {
        ASTNode *node = parser_create_statement(AST_SWITCH_BLOCK, at);
        parser_advance(parser);
        parser_expect(parser, TOKEN_LPAREN);
        node->data.while_stmt.condition = parser_parse_comma_expression(parser);
        parser_expect(parser, TOKEN_RPAREN);
        node->data.while_stmt.body = parser_parse_statement(parser);
        return node;
    }
    if (strcmp(word, "case") == 0) {
        ASTNode *node = parser_create_statement(AST_LABEL_STATEMENT, at);
        parser_advance(parser);
        node->data.label_stmt.low = parser_parse_conditional_expression(parser);
        if (parser_match(parser, TOKEN_DOT)) {
            for (int i = 0; i < 3; i++) parser_expect(parser, TOKEN_DOT);
            node->data.label_stmt.high = parser_parse_conditional_expression(parser);
        }
        return parser_parse_labelled(parser, node);
    }
    if (strcmp(word, "default") == 0) {
        ASTNode *node = parser_create_statement(AST_LABEL_STATEMENT, at);
        parser_advance(parser);
        return parser_parse_labelled(parser, node);
    }
    if (strcmp(word, "goto") == 0) {
        ASTNode *node = parser_create_statement(AST_GOTO_STATEMENT, at);
        parser_advance(parser);
        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            node->data.label_stmt.name = strdup(parser->current_token.value);
        }
        parser_expect(parser, TOKEN_IDENTIFIER);
        parser_expect(parser, TOKEN_SEMICOLON);
        return node;
    }
    if (parser->peek_token.type == TOKEN_COLON && !parser_reject_reserved(parser)) {
        ASTNode *node = parser_create_statement(AST_LABEL_STATEMENT, at);
        node->data.label_stmt.name = strdup(word);
        parser_advance(parser);
        return parser_parse_labelled(parser, node);
    }
    return NULL;
}

ASTNode *parser_parse_statement(Parser *parser) {
    if (parser_match(parser, TOKEN_IDENTIFIER)) {
        ASTNode *node = parser_parse_named_statement(parser);
        if (node) return node;
    }
    switch (parser->current_token.type) {
        case TOKEN_SEMICOLON:
            parser_advance(parser);
            return ast_create_compound_stmt();
        case TOKEN_LBRACE:
            return parser_parse_compound_statement(parser);
        case TOKEN_RETURN:
            return parser_parse_return_statement(parser);
        case TOKEN_IF:
            return parser_parse_if_statement(parser);
        case TOKEN_WHILE:
            return parser_parse_while_statement(parser);
        case TOKEN_FOR:
            return parser_parse_for_statement(parser);
        case TOKEN_ASM:
            return parser_parse_asm_statement(parser);
        case TOKEN_BREAK:
            parser_advance(parser);
            parser_expect(parser, TOKEN_SEMICOLON);
            return ast_create_break_stmt();
        case TOKEN_CONTINUE:
            parser_advance(parser);
            parser_expect(parser, TOKEN_SEMICOLON);
            return ast_create_continue_stmt();
        // Objective-C statements
        case TOKEN_AT_TRY:
            return parser_parse_objc_try_statement(parser);
        case TOKEN_AT_THROW:
            return parser_parse_objc_throw_statement(parser);
        case TOKEN_AT_SYNCHRONIZED:
            return parser_parse_objc_synchronized_statement(parser);
        case TOKEN_AUTORELEASEPOOL:
            return parser_parse_objc_autoreleasepool_statement(parser);
        default:
            return parser_parse_expression_statement(parser);
    }
}

// Objective-C statement parsing functions
ASTNode *parser_parse_objc_try_statement(Parser *parser) {
    parser_advance(parser); // consume '@try'

    ASTNode *try_body = parser_parse_compound_statement(parser);

    // Parse @catch blocks
    ASTNode **catch_blocks = NULL;
    int catch_count = 0;

    while (parser_match(parser, TOKEN_AT_CATCH)) {
        parser_advance(parser); // consume '@catch'

        parser_expect(parser, TOKEN_LPAREN);

        // Parse exception type and variable
        DataType exception_type = TYPE_ID;
        char *exception_var = NULL;

        if (parser_is_type_specifier(parser->current_token.type)) {
            exception_type = parser_parse_type_specifier(parser);
        }

        if (parser_match(parser, TOKEN_IDENTIFIER)) {
            exception_var = strdup(parser->current_token.value);
            parser_advance(parser);
        }

        parser_expect(parser, TOKEN_RPAREN);

        ASTNode *catch_body = parser_parse_compound_statement(parser);

        // Create catch block node
        ASTNode *catch_block = ast_create_objc_catch(exception_type, exception_var, catch_body);
        (void)catch_block; // TODO: Add to catch blocks array

        // Add to catch blocks array (simplified - you'd need proper array management)
        catch_count++;

        if (exception_var) free(exception_var);
    }

    // Parse optional @finally block
    ASTNode *finally_block = NULL;
    if (parser_match(parser, TOKEN_AT_FINALLY)) {
        parser_advance(parser);
        finally_block = parser_parse_compound_statement(parser);
    }

    return ast_create_objc_try(try_body, catch_blocks, catch_count, finally_block);
}

ASTNode *parser_parse_objc_throw_statement(Parser *parser) {
    parser_advance(parser); // consume '@throw'

    ASTNode *exception_expr = NULL;
    if (!parser_match(parser, TOKEN_SEMICOLON)) {
        exception_expr = parser_parse_expression(parser);
    }

    parser_expect(parser, TOKEN_SEMICOLON);

    return ast_create_objc_throw(exception_expr);
}

ASTNode *parser_parse_objc_synchronized_statement(Parser *parser) {
    parser_advance(parser); // consume '@synchronized'

    parser_expect(parser, TOKEN_LPAREN);
    ASTNode *sync_object = parser_parse_expression(parser);
    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *sync_body = parser_parse_compound_statement(parser);

    return ast_create_objc_synchronized(sync_object, sync_body);
}

ASTNode *parser_parse_objc_autoreleasepool_statement(Parser *parser) {
    parser_advance(parser); // consume '@autoreleasepool'

    ASTNode *pool_body = parser_parse_compound_statement(parser);

    return ast_create_objc_autoreleasepool(pool_body);
}

ASTNode *parser_parse_compound_statement(Parser *parser) {
    ASTNode *compound = ast_create_compound_stmt();

    parser_expect(parser, TOKEN_LBRACE);
    TypeScope outer = parser_enter_scope(parser);

    while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF)) {
        ASTNode *stmt = NULL;

        if (parser_match(parser, TOKEN_TYPEDEF)) {
            ast_destroy(parser_parse_typedef(parser));   // only the parser needs it
        } else if (parser_starts_declaration(parser) &&
                   !(parser_match(parser, TOKEN_IDENTIFIER) && parser->peek_token.type == TOKEN_COLON)) {
            ASTNode *declaration = parser_parse_declaration(parser);
            if (!declaration) parser_skip_member(parser);       // already reported
            while (declaration) {
                ASTNode *next = declaration->next_declared;
                declaration->next_declared = NULL;
                if (declaration->type == AST_STRUCT) ast_destroy(declaration);  // only declared a type
                else ast_add_statement(compound, declaration);
                declaration = next;
            }
        } else {
            stmt = parser_parse_statement(parser);
        }

        if (stmt) {
            ast_add_statement(compound, stmt);
        }
    }

    parser_expect(parser, TOKEN_RBRACE);
    parser_leave_scope(parser, outer);

    return compound;
}


ASTNode *parser_parse_expression_statement(Parser *parser) {
    ASTNode *expr = parser_parse_comma_expression(parser);
    parser_expect(parser, TOKEN_SEMICOLON);
    return ast_create_expression_stmt(expr);
}

ASTNode *parser_parse_return_statement(Parser *parser) {
    parser_advance(parser); // consume 'return'

    ASTNode *expr = NULL;
    if (!parser_match(parser, TOKEN_SEMICOLON)) {
        expr = parser_parse_comma_expression(parser);
    }

    parser_expect(parser, TOKEN_SEMICOLON);

    return ast_create_return_stmt(expr);
}

ASTNode *parser_parse_if_statement(Parser *parser) {
    parser_advance(parser); // consume 'if'

    parser_expect(parser, TOKEN_LPAREN);
    ASTNode *condition = parser_parse_comma_expression(parser);
    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *then_stmt = parser_parse_statement(parser);

    ASTNode *else_stmt = NULL;
    if (parser_match(parser, TOKEN_ELSE)) {
        parser_advance(parser);
        else_stmt = parser_parse_statement(parser);
    }

    return ast_create_if_stmt(condition, then_stmt, else_stmt);
}


// Parses "a, b" as well, where a comma doesn't separate arguments or values
static ASTNode *parser_parse_comma_expression(Parser *parser) {
    ASTNode *left = parser_parse_expression(parser);
    while (left && parser_match(parser, TOKEN_COMMA)) {
        int line = parser->current_token.line, column = parser->current_token.column;
        parser_advance(parser);
        left = ast_create_binary_expr(TOKEN_COMMA, left, parser_parse_expression(parser));
        if (!left) error_fatal("Memory allocation failed");
        left->line = line;
        left->column = column;
    }
    return left;
}

ASTNode *parser_parse_expression(Parser *parser) {
    return parser_parse_assignment_expression(parser);
}

// Builds target = value, or target op= value when op is not TOKEN_UNKNOWN
static ASTNode *parser_create_assignment(ASTNode *target, TokenType op, ASTNode *value, bool is_postfix) {
    if (!target || (target->type != AST_IDENTIFIER && target->type != AST_ARRAY_ACCESS &&
                    target->type != AST_POINTER_DEREFERENCE &&
                    target->type != AST_MEMBER_ACCESS)) {
        error_syntax(target ? target->line : 0, target ? target->column : 0,
                     "Invalid left-hand side in assignment");
        ast_destroy(target);
        ast_destroy(value);
        return NULL;
    }
    ASTNode *node = ast_create_assignment(
        target->type == AST_IDENTIFIER ? target->data.identifier.name : "", value);
    node->line = target->line;
    node->column = target->column;
    node->data.assignment.target = target;
    node->data.assignment.op = op;
    node->data.assignment.is_postfix = is_postfix;
    return node;
}

static ASTNode *parser_parse_shift_expression(Parser *parser) {
    ASTNode *left = parser_parse_additive_expression(parser);

    while (parser_match(parser, TOKEN_LEFT_SHIFT) || parser_match(parser, TOKEN_RIGHT_SHIFT)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_additive_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

// Bitwise operators, loosest first: | then ^ then &
static ASTNode *parser_parse_bitwise_expression(Parser *parser, int level) {
    static const TokenType ops[] = {TOKEN_PIPE, TOKEN_BITWISE_XOR, TOKEN_AMPERSAND};
    if (level == 3) return parser_parse_equality_expression(parser);

    ASTNode *left = parser_parse_bitwise_expression(parser, level + 1);
    while (parser_match(parser, ops[level])) {
        parser_advance(parser);
        ASTNode *right = parser_parse_bitwise_expression(parser, level + 1);
        left = ast_create_binary_expr(ops[level], left, right);
    }

    return left;
}

static ASTNode *parser_parse_conditional_expression(Parser *parser) {
    ASTNode *condition = parser_parse_logical_or_expression(parser);
    if (!parser_match(parser, TOKEN_QUESTION)) return condition;

    parser_advance(parser);
    ASTNode *then_expr = parser_parse_comma_expression(parser);
    parser_expect(parser, TOKEN_COLON);
    ASTNode *else_expr = parser_parse_conditional_expression(parser);
    return ast_create_ternary(condition, then_expr, else_expr);
}

ASTNode *parser_parse_logical_or_expression(Parser *parser) {
    ASTNode *left = parser_parse_logical_and_expression(parser);

    while (parser_match(parser, TOKEN_OR)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_logical_and_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

ASTNode *parser_parse_logical_and_expression(Parser *parser) {
    ASTNode *left = parser_parse_bitwise_expression(parser, 0);

    while (parser_match(parser, TOKEN_AND)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_bitwise_expression(parser, 0);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

ASTNode *parser_parse_equality_expression(Parser *parser) {
    ASTNode *left = parser_parse_relational_expression(parser);

    while (parser_match(parser, TOKEN_EQUAL) || parser_match(parser, TOKEN_NOT_EQUAL)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_relational_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

ASTNode *parser_parse_relational_expression(Parser *parser) {
    ASTNode *left = parser_parse_shift_expression(parser);

    while (parser_match(parser, TOKEN_LESS) || parser_match(parser, TOKEN_LESS_EQUAL) ||
           parser_match(parser, TOKEN_GREATER) || parser_match(parser, TOKEN_GREATER_EQUAL)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_shift_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

ASTNode *parser_parse_additive_expression(Parser *parser) {
    ASTNode *left = parser_parse_multiplicative_expression(parser);

    while (parser_match(parser, TOKEN_PLUS) || parser_match(parser, TOKEN_MINUS)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_multiplicative_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}


// Extended type specifier checking
bool parser_is_type_specifier_extended(TokenType type) {
    return parser_is_type_specifier(type) ||
           type == TOKEN_STRUCT ||
           type == TOKEN_UNION ||
           type == TOKEN_ENUM ||
           type == TOKEN_TYPEDEF;
}

// Skips the rest of a struct or union member that could not be parsed, up to
// and including its ';'. Always gets past it, so the caller's loop ends.
static void parser_skip_member(Parser *parser) {
    int depth = 0;
    while (!parser_match(parser, TOKEN_EOF)) {
        if (depth == 0 && parser_match(parser, TOKEN_RBRACE)) return;
        if (parser_match(parser, TOKEN_LBRACE)) depth++;
        if (parser_match(parser, TOKEN_RBRACE)) depth--;
        bool end = depth == 0 && parser_match(parser, TOKEN_SEMICOLON);
        parser_advance(parser);
        if (end) return;
    }
}

// Parses a typedef. Its names are recorded even if kcc can't use the type yet,
// such as a struct or a function pointer: the error comes where one is used.
ASTNode *parser_parse_typedef(Parser *parser) {
    parser_advance(parser); // consume 'typedef'
    parser_parse_type_qualifiers(parser);

    ASTNode *base_node = NULL;
    TypeSpec base = {TYPE_UNKNOWN, 0, 0, NULL};
    if (parser_starts_type(parser, parser->current_token)) {
        base = parser_parse_base_type(parser);
        base_node = ast_create_basic_type(base.base);
    } else {
        if (!parser_reject_reserved(parser)) {
            error_syntax(parser->current_token.line, parser->current_token.column,
                         "Expected a type after typedef");
        }
        parser_skip_member(parser);
        return NULL;
    }
    parser_parse_type_qualifiers(parser);

    char *name = NULL;
    while (true) {
        free(name);
        name = NULL;
        int line = parser->current_token.line, column = parser->current_token.column;
        TypeSpec type = parser_parse_named_type(parser, base, &name);
        if (!name) {
            parser_skip_member(parser);
            ast_destroy(base_node);
            return NULL;
        }
        if (type.array < 0) error_syntax(line, column, "An array type needs a size");
        Attributes attributes = {0};
        parser_parse_attributes(parser, &attributes);
        if (attributes.align) {
            error_syntax(line, column, "An alignment is not supported on a typedef; put it after the '}'");
        }
        if (attributes.packed) {
            fprintf(stderr, "Warning at line %d: 'packed' has no effect after the name '%s'\n", line, name);
        }
        parser_add_name(parser, name, type, true);

        if (!parser_match(parser, TOKEN_COMMA)) break;
        parser_advance(parser);
    }
    parser_expect(parser, TOKEN_SEMICOLON);

    ASTNode *typedef_node = ast_create_typedef(base_node, name);
    free(name);
    return typedef_node;
}

// Updated declaration parser to handle new types
ASTNode *parser_parse_declaration_extended(Parser *parser) {
    // Check for typedef first
    if (parser_match(parser, TOKEN_TYPEDEF)) {
        return parser_parse_typedef(parser);
    }

    // Fall back to original declaration parsing for basic types
    return parser_parse_declaration(parser);
}

// Add these missing functions to your parser.c file

ASTNode *parser_parse_assignment_expression(Parser *parser) {
    ASTNode *left = parser_parse_conditional_expression(parser);

    TokenType op;
    switch (parser->current_token.type) {
        case TOKEN_ASSIGN:          op = TOKEN_UNKNOWN; break;
        case TOKEN_PLUS_ASSIGN:     op = TOKEN_PLUS; break;
        case TOKEN_MINUS_ASSIGN:    op = TOKEN_MINUS; break;
        case TOKEN_MULTIPLY_ASSIGN: op = TOKEN_MULTIPLY; break;
        case TOKEN_DIVIDE_ASSIGN:   op = TOKEN_DIVIDE; break;
        case TOKEN_MODULO_ASSIGN:   op = TOKEN_MODULO; break;
        case TOKEN_AND_ASSIGN:      op = TOKEN_AMPERSAND; break;
        case TOKEN_OR_ASSIGN:       op = TOKEN_PIPE; break;
        case TOKEN_XOR_ASSIGN:      op = TOKEN_BITWISE_XOR; break;
        case TOKEN_LEFT_SHIFT_ASSIGN:  op = TOKEN_LEFT_SHIFT; break;
        case TOKEN_RIGHT_SHIFT_ASSIGN: op = TOKEN_RIGHT_SHIFT; break;
        default: return left;
    }
    parser_advance(parser);
    ASTNode *right = parser_parse_assignment_expression(parser);
    return parser_create_assignment(left, op, right, false);
}

ASTNode *parser_parse_multiplicative_expression(Parser *parser) {
    ASTNode *left = parser_parse_unary_expression(parser);

    while (parser_match(parser, TOKEN_MULTIPLY) || parser_match(parser, TOKEN_DIVIDE) ||
           parser_match(parser, TOKEN_MODULO)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *right = parser_parse_unary_expression(parser);
        left = ast_create_binary_expr(op, left, right);
    }

    return left;
}

ASTNode *parser_parse_unary_expression(Parser *parser) {
    if (parser_match(parser, TOKEN_AMPERSAND)) return parser_parse_address_of(parser);
    if (parser_match(parser, TOKEN_MULTIPLY)) return parser_parse_pointer_dereference(parser);

    if (parser_match(parser, TOKEN_INCREMENT) || parser_match(parser, TOKEN_DECREMENT)) {
        TokenType op = parser_match(parser, TOKEN_INCREMENT) ? TOKEN_PLUS : TOKEN_MINUS;
        parser_advance(parser);
        ASTNode *operand = parser_parse_unary_expression(parser);
        return parser_create_assignment(operand, op, ast_create_number(1, TYPE_INT), false);
    }

    if (parser_match(parser, TOKEN_SIZEOF)) {
        int line = parser->current_token.line, column = parser->current_token.column;
        parser_advance(parser);
        if (!parser_match(parser, TOKEN_LPAREN) || !parser_starts_type(parser, parser->peek_token)) {
            ASTNode *node = calloc(1, sizeof(ASTNode));
            if (!node) error_fatal("Memory allocation failed");
            node->type = AST_SIZEOF_EXPR;
            node->line = line;
            node->column = column;
            node->data.sizeof_expr.operand = parser_parse_unary_expression(parser);
            // Known already, so that it can be the size of an array
            TypeSpec type;
            long size = parser_variable_type(parser, node->data.sizeof_expr.operand, &type) ? type_spec_size(type) : 0;
            if (!size) return node;
            ast_destroy(node);
            return ast_create_number(size, TYPE_UNSIGNED_LONG);
        }
        parser_advance(parser);
        TypeSpec type = parser_parse_type_name(parser);
        parser_expect(parser, TOKEN_RPAREN);
        long size = type_spec_size(type);
        if (!size) error_syntax(line, column, "sizeof is not supported for this type");
        return ast_create_number(size, TYPE_UNSIGNED_LONG);
    }

    // (type)expression
    if (parser_match(parser, TOKEN_LPAREN) && parser_starts_type(parser, parser->peek_token)) {
        ASTNode *cast = calloc(1, sizeof(ASTNode));
        if (!cast) return NULL;
        cast->type = AST_CAST_EXPR;
        cast->line = parser->current_token.line;
        cast->column = parser->current_token.column;
        parser_advance(parser);
        TypeSpec type = parser_parse_type_name(parser);
        cast->record = type.record;
        cast->data.cast_expr.target_type = type.base;
        cast->pointer_depth = type.depth;
        parser_expect(parser, TOKEN_RPAREN);
        if (parser_match(parser, TOKEN_LBRACE)) {
            // (type){...} makes an object, which can be used like a variable
            cast->type = AST_COMPOUND_LITERAL;
            cast->is_array = type.array != 0;
            cast->array_size = type.array > 0 ? type.array : 0;
            cast->data.cast_expr.operand = parser_parse_array_literal(parser);
            return parser_parse_postfix(parser, cast);
        }
        if (type.array || parser_is_function_type(type)) {
            error_syntax(cast->line, cast->column, "Cannot cast to %s type", type.array ? "an array" : "a function");
        }
        cast->data.cast_expr.operand = parser_parse_unary_expression(parser);
        return cast;
    }

    if (parser_match(parser, TOKEN_PLUS)) {
        parser_advance(parser);
        return parser_parse_unary_expression(parser);
    }

    if (parser_match(parser, TOKEN_MINUS) || parser_match(parser, TOKEN_NOT) ||
        parser_match(parser, TOKEN_BITWISE_NOT)) {
        TokenType op = parser->current_token.type;
        parser_advance(parser);
        ASTNode *operand = parser_parse_unary_expression(parser);
        return ast_create_unary_expr(op, operand);
    }

    return parser_parse_primary_expression_with_arrays(parser);
}

ASTNode *parser_parse_while_statement(Parser *parser) {
    parser_advance(parser); // consume 'while'

    parser_expect(parser, TOKEN_LPAREN);
    ASTNode *condition = parser_parse_comma_expression(parser);
    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *body = parser_parse_statement(parser);

    return ast_create_while_stmt(condition, body);
}

// asm("..."), optionally with volatile. Of the extended form only a list of
// changed registers is accepted: no value is kept in a register between
// statements, so it can be ignored. Operands can't, so they are an error.
// Parses strings that stand next to each other
static char *parser_parse_strings(Parser *parser, const char *place) {
    char *text = strdup("");
    if (!text) error_fatal("Memory allocation failed");
    if (!parser_match(parser, TOKEN_STRING)) {
        error_syntax(parser->current_token.line, parser->current_token.column, "Expected a string in %s", place);
    }
    while (parser_match(parser, TOKEN_STRING)) {
        const char *more = parser->current_token.value;
        text = realloc(text, strlen(text) + strlen(more) + 1);
        if (!text) error_fatal("Memory allocation failed");
        strcat(text, more);
        parser_advance(parser);
    }
    return text;
}

// Parses: asm("code" : outputs : inputs : "changed registers");
ASTNode *parser_parse_asm_statement(Parser *parser) {
    int line = parser->current_token.line, column = parser->current_token.column;
    parser_advance(parser);
    parser_parse_type_qualifiers(parser);
    if (!parser_match(parser, TOKEN_LPAREN)) {
        error_syntax(line, column, "Only volatile can follow asm");
        parser_skip_member(parser);
        return NULL;
    }
    parser_advance(parser);

    char *code = parser_parse_strings(parser, "asm");
    ASTNode *node = ast_create_asm_stmt(code);
    free(code);
    if (!node) error_fatal("Memory allocation failed");
    node->line = line;
    node->column = column;

    for (int part = 0; part < 3 && parser_match(parser, TOKEN_COLON); part++) {
        parser_advance(parser);
        node->data.asm_stmt.has_operands = true;
        while (parser_match(parser, TOKEN_STRING) || (part < 2 && parser_match(parser, TOKEN_LBRACKET))) {
            if (part == 2) {
                int count = node->data.asm_stmt.clobber_count++;
                node->data.asm_stmt.clobbers = realloc(node->data.asm_stmt.clobbers, (size_t)(count + 1) * sizeof(char *));
                if (!node->data.asm_stmt.clobbers) error_fatal("Memory allocation failed");
                node->data.asm_stmt.clobbers[count] = parser_parse_strings(parser, "asm");
            } else {
                AsmOperand operand = {0};
                if (parser_match(parser, TOKEN_LBRACKET)) {
                    parser_advance(parser);
                    if (parser_match(parser, TOKEN_IDENTIFIER)) operand.name = strdup(parser->current_token.value);
                    parser_expect(parser, TOKEN_IDENTIFIER);
                    parser_expect(parser, TOKEN_RBRACKET);
                }
                operand.constraint = parser_parse_strings(parser, "asm");
                parser_expect(parser, TOKEN_LPAREN);
                operand.value = parser_parse_comma_expression(parser);
                parser_expect(parser, TOKEN_RPAREN);
                int count = node->data.asm_stmt.operand_count++;
                node->data.asm_stmt.operands = realloc(node->data.asm_stmt.operands, (size_t)(count + 1) * sizeof(AsmOperand));
                if (!node->data.asm_stmt.operands) error_fatal("Memory allocation failed");
                node->data.asm_stmt.operands[count] = operand;
                if (part == 0) node->data.asm_stmt.output_count++;
            }
            if (!parser_match(parser, TOKEN_COMMA)) break;
            parser_advance(parser);
        }
    }
    parser_expect(parser, TOKEN_RPAREN);
    parser_expect(parser, TOKEN_SEMICOLON);
    return node;
}

ASTNode *parser_parse_for_statement(Parser *parser) {
    parser_advance(parser); // consume 'for'
    TypeScope outer = parser_enter_scope(parser);

    parser_expect(parser, TOKEN_LPAREN);

    ASTNode *init = NULL;
    if (parser_starts_declaration(parser)) {
        init = parser_parse_declaration(parser);        // up to the ';'
    } else {
        if (!parser_match(parser, TOKEN_SEMICOLON)) init = parser_parse_comma_expression(parser);
        parser_expect(parser, TOKEN_SEMICOLON);
    }

    ASTNode *condition = NULL;
    if (!parser_match(parser, TOKEN_SEMICOLON)) {
        condition = parser_parse_comma_expression(parser);
    }
    parser_expect(parser, TOKEN_SEMICOLON);

    ASTNode *update = NULL;
    if (!parser_match(parser, TOKEN_RPAREN)) {
        update = parser_parse_comma_expression(parser);
    }
    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *body = parser_parse_statement(parser);
    parser_leave_scope(parser, outer);

    return ast_create_for_stmt(init, condition, update, body);
}


static void parser_parse_arguments(Parser *parser, ASTNode *call) {
    parser_advance(parser); // consume '('

    if (!parser_match(parser, TOKEN_RPAREN)) {
        do {
            ASTNode *arg = parser_parse_expression(parser);
            if (arg) {
                ast_add_argument(call, arg);
            }

            if (parser_match(parser, TOKEN_COMMA)) {
                parser_advance(parser);
            } else {
                break;
            }
        } while (true);
    }

    parser_expect(parser, TOKEN_RPAREN);
}

ASTNode *parser_parse_call_expression(Parser *parser, ASTNode *primary) {
    if (!primary || primary->type != AST_IDENTIFIER) {
        return primary;
    }

    ASTNode *call = ast_create_call_expr(primary->data.identifier.name);
    call->line = primary->line;
    call->column = primary->column;

    parser_parse_arguments(parser, call);

    // Clean up the original identifier node
    ast_destroy(primary);

    return call;
}


/* ============================================
 * PARSER UPDATES (parser.h and parser.c)
 * ============================================ */

/* ============================================
 * FIXED ARRAY PARSING FUNCTIONS - Replace the broken ones at the end of parser.c
 * ============================================ */

// Parse array declaration
ASTNode* parser_parse_array_declaration(Parser* parser, ASTNode* element_type) {
    if (!parser_match(parser, TOKEN_LBRACKET)) {
        return NULL;
    }

    int line = parser->current_token.line;   // Fixed: use . instead of ->
    int column = parser->current_token.column;

    parser_advance(parser); // consume '['

    ASTNode* size_expr = NULL;
    int is_dynamic = 0;

    // Check for empty brackets (dynamic array or unsized)
    if (!parser_match(parser, TOKEN_RBRACKET)) {
        if (parser_match(parser, TOKEN_IDENTIFIER) &&
            strcmp(parser->current_token.value, "dynamic") == 0) {
            is_dynamic = 1;
            parser_advance(parser);
            parser_expect(parser, TOKEN_RBRACKET);
        } else {
            // Parse size expression
            size_expr = parser_parse_expression(parser);  // Fixed: use correct function name
            parser_expect(parser, TOKEN_RBRACKET);
        }
    } else {
        parser_advance(parser); // consume ']'
    }

    return ast_create_array_declaration(element_type, size_expr, is_dynamic, line, column);
}

// Parse multidimensional array declaration
ASTNode* parser_parse_multidim_array_declaration(Parser* parser, ASTNode* element_type) {
    ASTNode** dimensions = malloc(sizeof(ASTNode*) * 10); // Max 10 dimensions
    int dim_count = 0;
    int line = parser->current_token.line;   // Fixed: use . instead of ->
    int column = parser->current_token.column;

    while (parser_match(parser, TOKEN_LBRACKET)) {
        parser_advance(parser); // consume '['

        if (parser_match(parser, TOKEN_RBRACKET)) {
            dimensions[dim_count++] = NULL; // Unsized dimension
        } else {
            dimensions[dim_count++] = parser_parse_expression(parser);  // Fixed: use correct function name
        }
        parser_expect(parser, TOKEN_RBRACKET);
    }

    return ast_create_multidim_array_declaration(element_type, dimensions, dim_count, line, column);
}

// Parse array access
ASTNode* parser_parse_array_access(Parser* parser, ASTNode* primary) {
    while (parser_match(parser, TOKEN_LBRACKET)) {
        int line = parser->current_token.line;   // Fixed: use . instead of ->
        int column = parser->current_token.column;

        parser_advance(parser); // consume '['

        ASTNode* index = parser_parse_comma_expression(parser);  // Fixed: use correct function name
        parser_expect(parser, TOKEN_RBRACKET);

        primary = ast_create_array_access(primary, index, line, column);
    }

    return primary;
}

// Parse array literal
ASTNode* parser_parse_array_literal(Parser* parser) {
    if (!parser_match(parser, TOKEN_LBRACE)) {
        return NULL;
    }

    int line = parser->current_token.line;   // Fixed: use . instead of ->
    int column = parser->current_token.column;

    parser_advance(parser); // consume '{'

    ASTNode** elements = NULL;
    int element_count = 0;

    if (!parser_match(parser, TOKEN_RBRACE)) {
        do {
            if (element_count % 64 == 0) {
                elements = realloc(elements, sizeof(ASTNode*) * (element_count + 64));
            }
            int line_of_element = parser->current_token.line;
            int column_of_element = parser->current_token.column;
            char *field = NULL;
            long index = -1;
            if (parser_match(parser, TOKEN_DOT)) {
                parser_advance(parser);
                if (parser_match(parser, TOKEN_IDENTIFIER)) field = strdup(parser->current_token.value);
                parser_expect(parser, TOKEN_IDENTIFIER);
            } else if (parser_match(parser, TOKEN_LBRACKET)) {
                int index_line = parser->current_token.line, index_column = parser->current_token.column;
                parser_advance(parser);
                if (parser_parse_constant(parser, &index, NULL) && (index < 0 || index >= INT_MAX)) {
                    error_syntax(index_line, index_column, "This array index is out of range");
                    index = -1;
                }
                parser_expect(parser, TOKEN_RBRACKET);
            }
            if (field || index >= 0) {
                if (parser_match(parser, TOKEN_DOT) || parser_match(parser, TOKEN_LBRACKET)) {
                    error_syntax(parser->current_token.line, parser->current_token.column,
                                 "Only one .member or [index] is supported before '='");
                }
                parser_expect(parser, TOKEN_ASSIGN);
            }
            ASTNode *element = parser_match(parser, TOKEN_LBRACE)
                ? parser_parse_array_literal(parser) : parser_parse_expression(parser);
            if (!element) {
                free(field);
                break;          // already reported
            }
            if (!element->line) {
                element->line = line_of_element;
                element->column = column_of_element;
            }
            element->init_field = field;
            element->init_index = (int)index + 1;
            elements[element_count++] = element;

            if (parser_match(parser, TOKEN_COMMA)) {
                parser_advance(parser);
            } else {
                break;
            }
        } while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF));
    }

    parser_expect(parser, TOKEN_RBRACE);

    return ast_create_array_literal(elements, element_count, line, column);
}

// Parse address-of operator
ASTNode* parser_parse_address_of(Parser* parser) {
    if (!parser_match(parser, TOKEN_AMPERSAND)) {
        return NULL;
    }

    int line = parser->current_token.line;   // Fixed: use . instead of ->
    int column = parser->current_token.column;

    parser_advance(parser); // consume '&'

    ASTNode* operand = parser_parse_unary_expression(parser);  // Fixed: use existing function
    return ast_create_address_of(operand, line, column);
}

// Parse pointer dereference
ASTNode* parser_parse_pointer_dereference(Parser* parser) {
    if (!parser_match(parser, TOKEN_MULTIPLY)) {
        return NULL;
    }

    int line = parser->current_token.line;   // Fixed: use . instead of ->
    int column = parser->current_token.column;

    parser_advance(parser); // consume '*'

    ASTNode* operand = parser_parse_unary_expression(parser);  // Fixed: use existing function
    return ast_create_pointer_dereference(operand, line, column);
}

// Enhanced primary expression parsing to include arrays
// Parses what can follow an expression: [index], .member, ->member, ++ and --
static ASTNode *parser_parse_postfix(Parser *parser, ASTNode *primary) {
    while (primary) {
        int line = parser->current_token.line, column = parser->current_token.column;
        if (parser_match(parser, TOKEN_LBRACKET)) {
            primary = parser_parse_array_access(parser, primary);
        } else if (parser_match(parser, TOKEN_DOT) && parser->peek_token.type == TOKEN_DOT) {
            break;      // the "..." in "case 1 ... 5:"
        } else if (parser_match(parser, TOKEN_DOT) || parser_match(parser, TOKEN_ARROW)) {
            TokenType op = parser->current_token.type;
            parser_advance(parser);
            if (!parser_match(parser, TOKEN_IDENTIFIER)) {
                error_syntax(line, column, "Expected the name of a member");
                break;
            }
            primary = ast_create_property_access(primary, parser->current_token.value);
            primary->data.binary_expr.operator = op;
            primary->line = line;
            primary->column = column;
            parser_advance(parser);
        } else if (parser_match(parser, TOKEN_INCREMENT) || parser_match(parser, TOKEN_DECREMENT)) {
            TokenType op = parser_match(parser, TOKEN_INCREMENT) ? TOKEN_PLUS : TOKEN_MINUS;
            parser_advance(parser);
            primary = parser_create_assignment(primary, op, ast_create_number(1, TYPE_INT), true);
        } else if (parser_match(parser, TOKEN_LPAREN)) {
            ASTNode *call = ast_create_call_expr("");
            if (!call) error_fatal("Memory allocation failed");
            call->line = line;
            call->column = column;
            call->data.call_expr.callee = primary;
            parser_parse_arguments(parser, call);
            primary = call;
        } else {
            break;
        }
    }
    return primary;
}

ASTNode *parser_parse_primary_expression_with_arrays(Parser *parser) {
    return parser_parse_postfix(parser, parser_parse_primary_expression(parser));
}

// Update unary expression parsing to include address-of and dereference
ASTNode *parser_parse_unary_expression_with_pointers(Parser *parser) {
    // Check for address-of operator
    if (parser_match(parser, TOKEN_AMPERSAND)) {
        return parser_parse_address_of(parser);
    }

    // Check for dereference operator
    if (parser_match(parser, TOKEN_MULTIPLY)) {
        return parser_parse_pointer_dereference(parser);
    }

    // Fall back to existing unary expression parsing
    return parser_parse_unary_expression(parser);
}

ASTNode *parser_parse_switch_statement(Parser *parser) {
    parser_advance(parser); // consume 'switch'

    parser_expect(parser, TOKEN_LPAREN);
    ASTNode *expression = parser_parse_expression(parser);
    parser_expect(parser, TOKEN_RPAREN);

    ASTNode *switch_stmt = ast_create_switch_stmt(expression);

    parser_expect(parser, TOKEN_LBRACE);

    ASTNode *current_case = NULL;

    while (!parser_match(parser, TOKEN_RBRACE) && !parser_match(parser, TOKEN_EOF)) {
        if (parser_match(parser, TOKEN_CASE)) {
            parser_advance(parser);
            ASTNode *case_value = parser_parse_expression(parser);
            parser_expect(parser, TOKEN_COLON);

            current_case = ast_create_case_stmt(case_value, false);
            ast_add_case_to_switch(switch_stmt, current_case);

        } else if (parser_match(parser, TOKEN_DEFAULT)) {
            parser_advance(parser);
            parser_expect(parser, TOKEN_COLON);

            current_case = ast_create_case_stmt(NULL, true);
            ast_add_case_to_switch(switch_stmt, current_case);

        } else if (current_case) {
            // Parse statement for current case
            ASTNode *stmt = parser_parse_statement(parser);
            if (stmt) {
                ast_add_statement_to_case(current_case, stmt);
            }
        } else {
            error_syntax(parser->current_token.line, parser->current_token.column,
                        "Statement before any case label");
            parser_advance(parser);
        }
    }

    parser_expect(parser, TOKEN_RBRACE);

    return switch_stmt;
}

// Parse type qualifiers (const, volatile, restrict)
TypeQualifier parser_parse_type_qualifiers(Parser *parser) {
    TypeQualifier qualifiers = QUAL_NONE;

    while (true) {
        if (parser_match(parser, TOKEN_CONST)) {
            qualifiers |= QUAL_CONST;
            parser_advance(parser);
        } else if (parser_match(parser, TOKEN_VOLATILE)) {
            qualifiers |= QUAL_VOLATILE;
            parser_advance(parser);
        } else if (parser_match(parser, TOKEN_RESTRICT)) {
            qualifiers |= QUAL_RESTRICT;
            parser_advance(parser);
        } else {
            break;
        }
    }

    return qualifiers;
}

// Check if token is a type qualifier
bool parser_is_type_qualifier(TokenType type) {
    return type == TOKEN_CONST ||
           type == TOKEN_VOLATILE ||
           type == TOKEN_RESTRICT;
}



