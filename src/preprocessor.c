#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdarg.h>
#include <ctype.h>
#include <time.h>

#include "preprocessor.h"
#include "kcc.h"

Preprocessor *preprocessor_create(void) {
    Preprocessor *pp = malloc(sizeof(Preprocessor));
    if (!pp) {
        error_fatal("Memory allocation failed for preprocessor");
        return NULL;
    }

    memset(pp, 0, sizeof(Preprocessor));

    pp->output_capacity = 4096;
    pp->output = malloc(pp->output_capacity);
    if (!pp->output) {
        free(pp);
        error_fatal("Memory allocation failed for preprocessor output");
        return NULL;
    }

    pp->output[0] = '\0';
    pp->output_size = 0;
    pp->current_line = 1;
    pp->skip_lines = false;

    // Add predefined macros
    preprocessor_add_predefined_macros(pp);

    return pp;
}

void preprocessor_destroy(Preprocessor *pp) {
    if (!pp) return;

    // Free macro file_defined strings (if they exist in the struct)
    // Note: Currently commented out due to missing field in header
    // for (int i = 0; i < pp->macro_count; i++) {
    //     if (pp->macros[i].file_defined) {
    //         free(pp->macros[i].file_defined);
    //     }
    // }

    free(pp->output);
    free(pp->current_file);
    free(pp);
}

void preprocessor_add_predefined_macros(Preprocessor *pp) {
    // Standard predefined macros
    preprocessor_define_macro(pp, "__KCC__", "1");
    preprocessor_define_macro(pp, "__VERSION__", "\"1.0.0\"");

    // Date and time
    time_t now = time(NULL);
    struct tm *tm_info = localtime(&now);

    char date_str[32];
    char time_str[32];
    strftime(date_str, sizeof(date_str), "\"%b %d %Y\"", tm_info);
    strftime(time_str, sizeof(time_str), "\"%H:%M:%S\"", tm_info);

    preprocessor_define_macro(pp, "__DATE__", date_str);
    preprocessor_define_macro(pp, "__TIME__", time_str);

    preprocessor_define_macro(pp, "__unix__", "1");

    // C standard
    preprocessor_define_macro(pp, "__STDC__", "1");
    preprocessor_define_macro(pp, "__STDC_VERSION__", "201112L");

    // Mark predefined macros
    for (int i = 0; i < pp->macro_count; i++) {
        pp->macros[i].is_predefined = true;
    }
}

void preprocessor_set_target(Preprocessor *pp, KccTarget target) {
    int first = pp->macro_count;
    if (target.arch == KCC_ARCH_ARM64) {
        preprocessor_define_macro(pp, "__aarch64__", "1");
        if (target.platform == KCC_PLATFORM_MACOS) preprocessor_define_macro(pp, "__arm64__", "1");
    } else if (target.arch == KCC_ARCH_SH2) {
        preprocessor_define_macro(pp, "__sh__", "1");
        preprocessor_define_macro(pp, "__sh2__", "1");
        preprocessor_define_macro(pp, "__SH2__", "1");
        preprocessor_define_macro(pp, "__BIG_ENDIAN__", "1");
        preprocessor_define_macro(pp, "__ORDER_LITTLE_ENDIAN__", "1234");
        preprocessor_define_macro(pp, "__ORDER_BIG_ENDIAN__", "4321");
        preprocessor_define_macro(pp, "__BYTE_ORDER__", "4321");
    } else {
        preprocessor_define_macro(pp, "__x86_64__", "1");
        preprocessor_define_macro(pp, "__amd64__", "1");
    }
    if (target.platform == KCC_PLATFORM_MACOS) {
        preprocessor_define_macro(pp, "__APPLE__", "1");
        preprocessor_define_macro(pp, "__MACH__", "1");
    } else if (target.platform == KCC_PLATFORM_LINUX) {
        preprocessor_define_macro(pp, "__linux__", "1");
    }
    if (target.arch != KCC_ARCH_SH2) preprocessor_define_macro(pp, "__LP64__", "1");
    if (codegen_char_is_unsigned(target)) preprocessor_define_macro(pp, "__CHAR_UNSIGNED__", "1");
    for (int i = first; i < pp->macro_count; i++) pp->macros[i].is_predefined = true;
}

// Replaces comments with a space and joins lines ending in a backslash.
// Newlines are kept (moved after a joined line), so line numbers stay right.
static char *clean_source(const char *source) {
    char *result = malloc(strlen(source) + 1);
    if (!result) return NULL;
    char *out = result;
    char quote = 0;
    int joined = 0;

    for (const char *in = source; *in; in++) {
        if (in[0] == '\\' && (in[1] == '\n' || (in[1] == '\r' && in[2] == '\n'))) {
            in += in[1] == '\r' ? 2 : 1;
            joined++;
        } else if (*in == '\n') {
            for (; joined; joined--) *out++ = '\n';
            *out++ = '\n';
            quote = 0;
        } else if (quote) {
            *out++ = *in;
            if (*in == '\\' && in[1]) *out++ = *++in;
            else if (*in == quote) quote = 0;
        } else if (in[0] == '/' && in[1] == '/') {
            while (in[1] && in[1] != '\n') in++;
        } else if (in[0] == '/' && in[1] == '*') {
            in += 2;
            while (*in && !(in[0] == '*' && in[1] == '/')) {
                if (*in == '\n') joined++;
                in++;
            }
            if (!*in) break;
            in++;
            *out++ = ' ';
        } else {
            if (*in == '"' || *in == '\'') quote = *in;
            *out++ = *in;
        }
    }
    *out = '\0';
    return result;
}

// Preprocesses one file's text, appending to pp->output
static void process_source(Preprocessor *pp, const char *source, const char *filename) {
    char *saved_file = pp->current_file;
    int saved_line = pp->current_line;
    int saved_depth = pp->cond_stack_depth;
    char *text = clean_source(source);
    if (!text) {
        error_fatal("Memory allocation failed for preprocessor");
        return;
    }

    pp->current_file = strdup(filename);
    pp->current_line = 1;

    char *line = text;
    while (*line) {
        char *end = strchr(line, '\n');
        if (end) *end = '\0';

        if (preprocessor_is_directive(line)) {
            preprocessor_process_directive(pp, line);
        } else if (!preprocessor_should_skip_line(pp)) {
            char *expanded = preprocessor_expand_macros(pp, line);
            preprocessor_append_output(pp, expanded);
            free(expanded);
        }
        preprocessor_append_output(pp, "\n");
        pp->current_line++;

        if (!end) break;
        line = end + 1;
    }

    if (pp->cond_stack_depth != saved_depth) {
        preprocessor_error(pp, "#if without #endif");
        pp->cond_stack_depth = saved_depth;
    }
    free(text);
    free(pp->current_file);
    pp->current_file = saved_file;
    pp->current_line = saved_line;
}

char* preprocessor_process_file(Preprocessor* pp, const char* filename) {
    char* content = read_file(filename);
    if (!content) {
        return NULL;
    }
    char *result = preprocessor_process_string(pp, content, filename);
    free(content);
    return result;
}

char* preprocessor_process_string(Preprocessor* pp, const char* source, const char* filename) {
    pp->output_size = 0;
    pp->output[0] = '\0';
    pp->has_errors = false;
    process_source(pp, source, filename);
    return pp->has_errors ? NULL : strdup(pp->output);
}

bool preprocessor_define_macro(Preprocessor *pp, const char *name, const char *body) {
    if (!pp || !name || !body) {
        return false;
    }

    // Check for empty name
    if (strlen(name) == 0) {
        return false;
    }

    // A new definition replaces the old one
    preprocessor_undefine_macro(pp, name);

    // Check if we have space for more macros
    if (pp->macro_count >= MAX_MACROS) {
        preprocessor_error(pp, "Too many macros defined");
        return false;
    }

    // Get pointer to the macro structure in the array
    void *macro_ptr = &pp->macros[pp->macro_count++];

    // Access the macro struct directly - assuming standard macro structure
    Macro *macro = (Macro *)macro_ptr;

    // Use safe string copying with bounds checking
    if (!safe_strcpy(macro->name, sizeof(macro->name), name)) {
        pp->macro_count--; // Revert the increment
        preprocessor_error(pp, "Macro name too long: %.50s", name);
        return false;
    }

    // Check if body fits in fixed array
    if (!safe_strcpy(macro->body, sizeof(macro->body), body)) {
        pp->macro_count--; // Revert the increment
        preprocessor_error(pp, "Macro body too long: %.50s", name);
        return false;
    }

    macro->type = MACRO_OBJECT;
    macro->param_count = 0;
    macro->is_predefined = false;
    macro->line_defined = pp->current_line;
    // Note: file_defined field removed due to missing field in header

    return true;
}

bool preprocessor_define_function_macro(Preprocessor *pp, const char *name,
                                      const char *params[], int param_count, const char *body) {
    if (pp->macro_count >= MAX_MACROS) {
        preprocessor_error(pp, "Too many macros defined");
        return false;
    }

    if (param_count > MAX_MACRO_PARAMS) {
        preprocessor_error(pp, "Too many macro parameters");
        return false;
    }

    void *macro_ptr = &pp->macros[pp->macro_count++];

    Macro *macro = (Macro *)macro_ptr;

    strncpy(macro->name, name, sizeof(macro->name) - 1);
    macro->name[sizeof(macro->name) - 1] = '\0';

    strncpy(macro->body, body, sizeof(macro->body) - 1);
    macro->body[sizeof(macro->body) - 1] = '\0';

    macro->type = MACRO_FUNCTION;
    macro->param_count = param_count;
    macro->is_predefined = false;
    macro->line_defined = pp->current_line;
    // Note: file_defined field removed due to missing field in header

    for (int i = 0; i < param_count; i++) {
        strncpy(macro->params[i].name, params[i], sizeof(macro->params[i].name) - 1);
        macro->params[i].name[sizeof(macro->params[i].name) - 1] = '\0';
    }

    return true;
}

bool preprocessor_undefine_macro(Preprocessor *pp, const char *name) {
    for (int i = 0; i < pp->macro_count; i++) {
        if (strcmp(pp->macros[i].name, name) == 0) {
            if (pp->macros[i].is_predefined) {
                preprocessor_warning(pp, "Replacing predefined macro '%s'", name);
            }
            memmove(&pp->macros[i], &pp->macros[i + 1],
                    sizeof(Macro) * (size_t)(pp->macro_count - i - 1));
            pp->macro_count--;
            return true;
        }
    }
    return false;
}

Macro *preprocessor_find_macro(Preprocessor *pp, const char *name) {
    for (int i = 0; i < pp->macro_count; i++) {
        Macro *macro = &pp->macros[i];
        if (strcmp(macro->name, name) == 0) {
            return macro;
        }
    }
    return NULL;
}

bool preprocessor_is_macro_defined(Preprocessor *pp, const char *name) {
    return preprocessor_find_macro(pp, name) != NULL;
}

typedef struct {
    char *data;
    size_t size, capacity;
} Text;

static void text_append(Text *text, const char *data, size_t size) {
    if (text->size + size + 1 > text->capacity) {
        text->capacity = (text->size + size + 1) * 2;
        text->data = realloc(text->data, text->capacity);
        if (!text->data) error_fatal("Memory allocation failed for preprocessor");
    }
    memcpy(text->data + text->size, data, size);
    text->size += size;
    text->data[text->size] = '\0';
}

// Expands macros in a line. A macro is not expanded inside its own expansion:
// `busy` lists the ones being expanded.
static void expand_into(Preprocessor *pp, Text *out, const char *in, const Macro **busy, int depth) {
    while (*in) {
        const char *start = in;
        if (*in == '"' || *in == '\'') {
            char quote = *in++;
            while (*in && *in != quote) {
                if (*in == '\\' && in[1]) in++;
                in++;
            }
            if (*in) in++;
            text_append(out, start, (size_t)(in - start));
            continue;
        }
        bool is_number = isdigit((unsigned char)*in) || (*in == '.' && isdigit((unsigned char)in[1]));
        if (!isalnum((unsigned char)*in) && *in != '_' && !is_number) {
            text_append(out, in++, 1);
            continue;
        }

        // In 1.e5f, neither e5f nor f is a name
        bool is_name = !is_number;
        while (isalnum((unsigned char)*in) || *in == '_' || (is_number && *in == '.')) in++;
        size_t length = (size_t)(in - start);

        char name[256];
        Macro *macro = NULL;
        if (is_name && length < sizeof(name)) {
            memcpy(name, start, length);
            name[length] = '\0';
            if (strcmp(name, "__LINE__") == 0) {
                char number[16];
                snprintf(number, sizeof(number), "%d", pp->current_line);
                text_append(out, number, strlen(number));
                continue;
            }
            macro = preprocessor_find_macro(pp, name);
            for (int i = 0; macro && i < depth; i++) {
                if (busy[i] == macro) macro = NULL;
            }
        }
        if (macro && macro->type == MACRO_FUNCTION) {
            const char *next = in;
            while (isspace((unsigned char)*next)) next++;
            if (*next == '(') {
                preprocessor_error(pp, "Macros with parameters are not supported ('%s')", name);
            }
            macro = NULL;
        }
        if (macro && depth < MAX_MACRO_PARAMS) {
            busy[depth] = macro;
            expand_into(pp, out, macro->body, busy, depth + 1);
        } else {
            text_append(out, start, length);
        }
    }
}

char *preprocessor_expand_macros(Preprocessor *pp, const char *line) {
    const Macro *busy[MAX_MACRO_PARAMS];
    Text out = {0};
    text_append(&out, "", 0);
    expand_into(pp, &out, line, busy, 0);
    return out.data;
}

// ---- #if expressions: || && == != < <= > >= ! defined() integers ----

typedef struct {
    Preprocessor *pp;
    const char *pos;
    bool failed;
} Condition;

static long cond_or(Condition *c);

static bool cond_accept(Condition *c, const char *text) {
    while (isspace((unsigned char)*c->pos)) c->pos++;
    if (strncmp(c->pos, text, strlen(text)) != 0) return false;
    c->pos += strlen(text);
    return true;
}

static bool cond_name(Condition *c, char *name, size_t size) {
    while (isspace((unsigned char)*c->pos)) c->pos++;
    size_t length = 0;
    if (!isalpha((unsigned char)*c->pos) && *c->pos != '_') return false;
    while (isalnum((unsigned char)*c->pos) || *c->pos == '_') {
        if (length + 1 < size) name[length++] = *c->pos;
        c->pos++;
    }
    name[length] = '\0';
    return true;
}

static long cond_primary(Condition *c) {
    char name[256];
    if (cond_accept(c, "!")) return !cond_primary(c);
    if (cond_accept(c, "-")) return -cond_primary(c);
    if (cond_accept(c, "(")) {
        long value = cond_or(c);
        if (!cond_accept(c, ")")) c->failed = true;
        return value;
    }
    if (cond_name(c, name, sizeof(name))) {
        if (strcmp(name, "defined") == 0) {
            bool paren = cond_accept(c, "(");
            if (!cond_name(c, name, sizeof(name))) c->failed = true;
            if (paren && !cond_accept(c, ")")) c->failed = true;
            return !c->failed && preprocessor_is_macro_defined(c->pp, name);
        }
        char *value = preprocessor_expand_macros(c->pp, name);
        char *end;
        long number = strtol(value, &end, 0);
        while (*end && strchr("uUlL \t", *end)) end++;
        // A name that is not a macro counts as 0
        if (*end && strcmp(value, name) != 0) c->failed = true;
        free(value);
        return number;
    }
    if (isdigit((unsigned char)*c->pos)) {
        char *end;
        long number = strtol(c->pos, &end, 0);
        while (*end && strchr("uUlL", *end)) end++;
        c->pos = end;
        return number;
    }
    c->failed = true;
    return 0;
}

static long cond_compare(Condition *c) {
    long left = cond_primary(c);
    if (cond_accept(c, "==")) return left == cond_primary(c);
    if (cond_accept(c, "!=")) return left != cond_primary(c);
    if (cond_accept(c, "<=")) return left <= cond_primary(c);
    if (cond_accept(c, ">=")) return left >= cond_primary(c);
    if (cond_accept(c, "<")) return left < cond_primary(c);
    if (cond_accept(c, ">")) return left > cond_primary(c);
    return left;
}

static long cond_and(Condition *c) {
    long value = cond_compare(c);
    while (cond_accept(c, "&&")) {
        long right = cond_compare(c);
        value = value && right;
    }
    return value;
}

static long cond_or(Condition *c) {
    long value = cond_and(c);
    while (cond_accept(c, "||")) {
        long right = cond_and(c);
        value = value || right;
    }
    return value;
}

bool preprocessor_evaluate_condition(Preprocessor *pp, const char *condition) {
    Condition c = {pp, condition, false};
    long value = cond_or(&c);
    while (isspace((unsigned char)*c.pos)) c.pos++;
    if (c.failed || *c.pos) {
        preprocessor_error(pp, "Unsupported #if expression: %s", condition);
        return false;
    }
    return value != 0;
}

bool preprocessor_process_directive(Preprocessor *pp, const char *line) {
    char *directive = preprocessor_get_directive_name(line);
    if (!directive) return true;    // a lone '#' does nothing
    char *args = preprocessor_get_directive_args(line);

    bool result = true;
    bool skipping = preprocessor_should_skip_line(pp);
    ConditionalState *cond = pp->cond_stack_depth ? &pp->cond_stack[pp->cond_stack_depth - 1] : NULL;

    if (strcmp(directive, "if") == 0) {
        preprocessor_push_conditional(pp, COND_IF, !skipping && preprocessor_evaluate_condition(pp, args));
    } else if (strcmp(directive, "ifdef") == 0 || strcmp(directive, "ifndef") == 0) {
        bool want = strcmp(directive, "ifdef") == 0;
        char *name = strtok(args, " \t\r");
        if (!name && !skipping) preprocessor_error(pp, "Missing name in #%s", directive);
        preprocessor_push_conditional(pp, want ? COND_IFDEF : COND_IFNDEF,
                                      name && preprocessor_is_macro_defined(pp, name) == want);
    } else if (strcmp(directive, "elif") == 0 || strcmp(directive, "else") == 0) {
        bool is_else = strcmp(directive, "else") == 0;
        if (!cond || cond->else_taken) {
            preprocessor_error(pp, "#%s without #if", directive);
            result = false;
        } else {
            // Evaluate #elif only if it could be taken
            cond->active = true;
            bool outer_skipping = preprocessor_should_skip_line(pp);
            cond->active = !cond->condition_met && !outer_skipping &&
                           (is_else || preprocessor_evaluate_condition(pp, args));
            if (cond->active) cond->condition_met = true;
            cond->else_taken = is_else;
        }
    } else if (strcmp(directive, "endif") == 0) {
        result = preprocessor_pop_conditional(pp);
        if (!result) preprocessor_error(pp, "#endif without #if");
    } else if (skipping) {
        // Nothing else matters in a branch that is not compiled
    } else if (strcmp(directive, "define") == 0) {
        result = preprocessor_handle_define(pp, line);
    } else if (strcmp(directive, "undef") == 0) {
        result = preprocessor_handle_undef(pp, line);
    } else if (strcmp(directive, "include") == 0 || strcmp(directive, "import") == 0) {
        result = preprocessor_handle_include(pp, line);
    } else if (strcmp(directive, "error") == 0) {
        preprocessor_error(pp, "#error %s", args);
        result = false;
    } else if (strcmp(directive, "warning") == 0) {
        preprocessor_warning(pp, "#warning %s", args);
    } else if (strcmp(directive, "pragma") == 0) {
        // It has to stay where it is, so leave it to the lexer
        if (args && strncmp(args, "pack", 4) == 0) {
            preprocessor_append_output(pp, "#pragma ");
            preprocessor_append_output(pp, args);
        }
    } else {
        preprocessor_error(pp, "Unknown directive: #%s", directive);
        result = false;
    }

    free(args);
    free(directive);
    return result;
}

bool preprocessor_handle_define(Preprocessor *pp, const char *directive) {
    char *args = preprocessor_get_directive_args(directive);
    if (!args) {
        preprocessor_error(pp, "Invalid #define directive");
        return false;
    }

    char *name = args;
    char *end = name;
    while (isalnum((unsigned char)*end) || *end == '_') end++;
    if (end == name || isdigit((unsigned char)*name)) {
        free(args);
        preprocessor_error(pp, "Missing macro name in #define");
        return false;
    }

    if (*end == '(') {
        // Recorded so that using it is reported; see expand_into()
        *end = '\0';
        const char *params[1] = {NULL};
        preprocessor_undefine_macro(pp, name);
        bool result = preprocessor_define_function_macro(pp, name, params, 0, "");
        free(args);
        return result;
    }

    char *body = end;
    if (*body) *body++ = '\0';
    bool result = preprocessor_define_macro(pp, name, preprocessor_trim_whitespace(body));
    free(args);
    return result;
}

bool preprocessor_handle_undef(Preprocessor *pp, const char *directive) {
    char *args = preprocessor_get_directive_args(directive);
    if (!args) {
        preprocessor_error(pp, "Invalid #undef directive");
        return false;
    }

    char *name = strtok(args, " \t\n");
    if (!name) {
        free(args);
        preprocessor_error(pp, "Missing macro name in #undef");
        return false;
    }

    bool result = preprocessor_undefine_macro(pp, name);
    free(args);
    return result;
}

static char *join_path(const char *dir, size_t dir_length, const char *name) {
    char *path = malloc(dir_length + strlen(name) + 2);
    if (!path) return NULL;
    memcpy(path, dir, dir_length);
    sprintf(path + dir_length, "%s%s", dir_length ? "/" : "", name);
    return path;
}

static bool can_read(const char *path) {
    FILE *file = path ? fopen(path, "r") : NULL;
    if (!file) return false;
    fclose(file);
    return true;
}

// "name.h" is looked up next to the including file, then in the -I
// directories. <name.h> is looked up in the -I directories only; when it is
// not there it is a system header, which kcc skips: the common C library
// functions are built in (see builtins.c).
bool preprocessor_handle_include(Preprocessor *pp, const char *directive) {
    char *args = preprocessor_get_directive_args(directive);
    char close = args[0] == '"' ? '"' : args[0] == '<' ? '>' : 0;
    char *end = close ? strchr(args + 1, close) : NULL;
    if (!end) {
        preprocessor_error(pp, "Expected \"file\" or <file> after #include");
        free(args);
        return false;
    }
    *end = '\0';
    const char *name = args + 1;

    char *path = NULL;
    if (close == '"') {
        const char *slash = name[0] == '/' ? NULL : strrchr(pp->current_file, '/');
        path = join_path(pp->current_file, slash ? (size_t)(slash - pp->current_file) : 0, name);
        if (slash == pp->current_file) {    // the including file is in "/"
            free(path);
            path = join_path("/.", 2, name);
        }
    }
    for (int i = 0; !can_read(path) && i < pp->include_dir_count; i++) {
        free(path);
        path = join_path(pp->include_dirs[i], strlen(pp->include_dirs[i]), name);
    }

    bool result = true;
    if (can_read(path)) {
        if (pp->include_depth >= MAX_INCLUDE_DEPTH) {
            preprocessor_error(pp, "#include nested too deeply");
            result = false;
        } else {
            char *content = read_file(path);
            char marker[32];
            pp->include_depth++;
            if (content) process_source(pp, content, path);
            pp->include_depth--;
            free(content);
            // Tells the lexer to go back to this file's line numbers
            snprintf(marker, sizeof(marker), "#line %d", pp->current_line);
            preprocessor_append_output(pp, marker);
        }
    } else if (close == '"') {
        preprocessor_error(pp, "Cannot find include file '%s'", name);
        result = false;
    }
    free(path);
    free(args);
    return result;
}

bool preprocessor_is_directive(const char *line) {
    const char *ptr = line;
    while (*ptr && isspace(*ptr)) ptr++;
    return *ptr == '#';
}

char *preprocessor_get_directive_name(const char *line) {
    const char *ptr = line;
    while (*ptr && isspace(*ptr)) ptr++;
    if (*ptr != '#') return NULL;

    ptr++; // skip '#'
    while (*ptr && isspace(*ptr)) ptr++;

    const char *start = ptr;
    while (*ptr && (isalnum(*ptr) || *ptr == '_')) ptr++;

    if (ptr == start) return NULL;

    char *name = malloc(ptr - start + 1);
    strncpy(name, start, ptr - start);
    name[ptr - start] = '\0';

    return name;
}

char *preprocessor_get_directive_args(const char *line) {
    const char *ptr = line;
    while (*ptr && isspace(*ptr)) ptr++;
    if (*ptr != '#') return NULL;

    ptr++; // skip '#'
    while (*ptr && isspace(*ptr)) ptr++;

    // Skip directive name
    while (*ptr && (isalnum(*ptr) || *ptr == '_')) ptr++;
    while (*ptr && isspace(*ptr)) ptr++;

    return strdup(ptr);
}

char *preprocessor_trim_whitespace(char *str) {
    // Trim leading whitespace
    while (*str && isspace(*str)) str++;

    // Trim trailing whitespace
    char *end = str + strlen(str) - 1;
    while (end > str && isspace(*end)) {
        *end = '\0';
        end--;
    }

    return str;
}

char *preprocessor_stringify(const char *text) {
    size_t len = strlen(text);
    char *result = malloc(len * 2 + 3); // Worst case: every char needs escaping + quotes
    char *ptr = result;

    *ptr++ = '"';

    for (size_t i = 0; i < len; i++) {
        if (text[i] == '"' || text[i] == '\\') {
            *ptr++ = '\\';
        }
        *ptr++ = text[i];
    }

    *ptr++ = '"';
    *ptr = '\0';

    return result;
}

void preprocessor_append_output(Preprocessor *pp, const char *text) {
    size_t text_len = strlen(text);
    size_t needed = pp->output_size + text_len + 1;

    if (needed > pp->output_capacity) {
        pp->output_capacity = needed * 2;
        pp->output = realloc(pp->output, pp->output_capacity);
        if (!pp->output) {
            error_fatal("Memory allocation failed for preprocessor output");
            return;
        }
    }

    strcpy(pp->output + pp->output_size, text);
    pp->output_size += text_len;
}

bool preprocessor_should_skip_line(Preprocessor *pp) {
    for (int i = 0; i < pp->cond_stack_depth; i++) {
        if (!pp->cond_stack[i].active) return true;
    }
    return false;
}

void preprocessor_push_conditional(Preprocessor *pp, ConditionalType type, bool condition) {
    if (pp->cond_stack_depth >= 32) {
        error_fatal("Conditional nesting too deep");
        return;
    }

    ConditionalState *cond = &pp->cond_stack[pp->cond_stack_depth++];
    cond->type = type;
    cond->condition_met = condition;
    cond->active = condition;
    cond->else_taken = false;
    cond->line_number = pp->current_line;
}

bool preprocessor_pop_conditional(Preprocessor *pp) {
    if (pp->cond_stack_depth == 0) {
        return false;
    }

    pp->cond_stack_depth--;
    return true;
}

int preprocessor_error(Preprocessor* pp, const char* format, ...) {
    pp->has_errors = true;
    fprintf(stderr, "Preprocessor error in %s:%d: ",
            pp->current_file ? pp->current_file : "unknown", pp->current_line);

    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);

    fprintf(stderr, "\n");

    return 0;
}

int preprocessor_warning(Preprocessor* pp, const char* format, ...) {
    fprintf(stderr, "Preprocessor warning in %s:%d: ",
            pp->current_file ? pp->current_file : "unknown", pp->current_line);

    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);

    fprintf(stderr, "\n");

    return 0;
}