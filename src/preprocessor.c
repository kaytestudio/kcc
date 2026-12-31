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

static void release_macro(Macro *macro) {
    free(macro->body);
    for (int i = 0; i < macro->param_count; i++) free(macro->params[i]);
}

void preprocessor_destroy(Preprocessor *pp) {
    if (!pp) return;

    while (pp->macro_count) release_macro(&pp->macros[--pp->macro_count]);
    free(pp->macros);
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

    // From <stddef.h> and others, which are skipped. A program can define it itself.
    preprocessor_define_macro(pp, "NULL", "((void *)0)");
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
// Expands a line, together with the next ones if a macro's arguments go on
// there. *end is the end of the last line, or NULL at the end of the file.
static char *expand_call(Preprocessor *pp, char *line, char **end, int *lines) {
    char *expanded = preprocessor_expand_macros(pp, line);
    while (pp->call_is_open && *end) {
        char *next = *end + 1;
        while (isspace((unsigned char)*next)) next++;
        // Only a "(" makes a call of a name at the end of a line
        if (*next == '#' || !*next || (pp->call_is_name && *next != '(')) break;
        char *next_end = strchr(next, '\n');
        if (next_end) *next_end = '\0';
        int skipped = 1;
        for (char *c = *end + 1; c < next; c++) skipped += *c == '\n';
        for (char *c = *end; c < next; c++) *c = ' ';
        free(expanded);
        expanded = preprocessor_expand_macros(pp, line);
        *lines += skipped;
        *end = next_end;
    }
    if (pp->call_is_open && !pp->call_is_name) {
        preprocessor_error(pp, "The arguments of a macro have no end");
    }
    return expanded;
}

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
            int lines = 0;
            char *expanded = expand_call(pp, line, &end, &lines);
            preprocessor_append_output(pp, expanded);
            free(expanded);
            for (; lines; lines--) {
                preprocessor_append_output(pp, "\n");
                pp->current_line++;
            }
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

static Macro *add_macro(Preprocessor *pp, const char *name, const char *body) {
    if (strlen(name) >= sizeof(pp->macros->name)) {
        preprocessor_error(pp, "Macro name too long: %.50s", name);
        return NULL;
    }
    // A new definition replaces the old one
    preprocessor_undefine_macro(pp, name);

    if (pp->macro_count == pp->macro_capacity) {
        pp->macro_capacity = pp->macro_capacity ? pp->macro_capacity * 2 : 64;
        pp->macros = realloc(pp->macros, (size_t)pp->macro_capacity * sizeof(Macro));
        if (!pp->macros) error_fatal("Memory allocation failed for preprocessor");
    }
    Macro *macro = &pp->macros[pp->macro_count++];
    memset(macro, 0, sizeof(*macro));
    strcpy(macro->name, name);
    macro->body = strdup(body);
    macro->line_defined = pp->current_line;
    return macro;
}

bool preprocessor_define_macro(Preprocessor *pp, const char *name, const char *body) {
    return pp && name && *name && body && add_macro(pp, name, body);
}

bool preprocessor_define_function_macro(Preprocessor *pp, const char *name,
                                      const char *params[], int param_count, bool is_variadic, const char *body) {
    Macro *macro = add_macro(pp, name, body);
    if (!macro) return false;
    macro->type = MACRO_FUNCTION;
    macro->is_variadic = is_variadic;
    for (int i = 0; i < param_count; i++) macro->params[macro->param_count++] = strdup(params[i]);
    return true;
}

bool preprocessor_undefine_macro(Preprocessor *pp, const char *name) {
    for (int i = 0; i < pp->macro_count; i++) {
        if (strcmp(pp->macros[i].name, name) == 0) {
            if (pp->macros[i].is_predefined) {
                preprocessor_warning(pp, "Replacing predefined macro '%s'", name);
            }
            release_macro(&pp->macros[i]);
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

// ---- Macro expansion ----

// Marks a name that was found inside its own macro's expansion, which stays as it is
#define PAINTED '\001'

// The macros that text comes from, which are not expanded in it
typedef struct {
    const Macro *macro;
    size_t left;        // it ends where this many characters are left of the text
} Active;

typedef struct {
    Active *items;
    int count, capacity;
} ActiveList;

static void active_push(ActiveList *list, const Macro *macro, size_t left) {
    if (list->count == list->capacity) {
        list->capacity = list->capacity * 2 + 8;
        list->items = realloc(list->items, (size_t)list->capacity * sizeof(Active));
        if (!list->items) error_fatal("Memory allocation failed for preprocessor");
    }
    list->items[list->count++] = (Active){macro, left};
}

static bool is_name_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

// The end of the string, number, name or single character at `in`
static const char *token_end(const char *in) {
    if (*in == '"' || *in == '\'') {
        char quote = *in++;
        while (*in && *in != quote) {
            if (*in == '\\' && in[1]) in++;
            in++;
        }
        return *in ? in + 1 : in;
    }
    // In 1.e5f, neither e5f nor f is a name
    bool is_number = isdigit((unsigned char)*in) || (*in == '.' && isdigit((unsigned char)in[1]));
    if (!is_number && !is_name_char(*in)) return in + 1;
    while (is_name_char(*in) || (is_number && *in == '.')) in++;
    return in;
}

static bool is_name_start(const char *in) { return is_name_char(*in) && !isdigit((unsigned char)*in); }

// Appends text that must not become one token with what is before it, as in "-" and "-1"
static void append_apart(Text *out, const char *data, size_t size) {
    static const char operators[] = "+-*/%&|^<>=!#.:";
    char last = out->size ? out->data[out->size - 1] : ' ', first = size ? data[0] : ' ';
    if (first == PAINTED && size > 1) first = data[1];
    if ((is_name_char(last) && is_name_char(first)) || (strchr(operators, last) && strchr(operators, first))) {
        text_append(out, " ", 1);
    }
    text_append(out, data, size);
}

static void trim_end(Text *text) {
    while (text->size && isspace((unsigned char)text->data[text->size - 1])) text->data[--text->size] = '\0';
}

// Makes a string of an argument: spaces between tokens become one, and those in strings stay
static void append_string(Text *out, const char *in) {
    text_append(out, "\"", 1);
    while (*in) {
        if (isspace((unsigned char)*in)) {
            while (isspace((unsigned char)*in)) in++;
            if (*in) text_append(out, " ", 1);
            continue;
        }
        const char *end = token_end(in);
        bool quoted = *in == '"' || *in == '\'';
        for (; in < end; in++) {
            if (*in == PAINTED) continue;
            if (quoted && (*in == '"' || *in == '\\')) text_append(out, "\\", 1);
            text_append(out, in, 1);
        }
    }
    text_append(out, "\"", 1);
}

// Splits what is between the parentheses of a macro's call into arguments.
// Returns their number and the text after the call, or -1 if it doesn't end here.
static int split_arguments(const Macro *macro, const char **text, char **args) {
    const char *in = *text, *start = in;
    int count = 0, depth = 0;
    while (*in) {
        bool splits = *in == ',' && !depth && !(macro->is_variadic && count >= macro->param_count - 1);
        if (splits || (*in == ')' && !depth)) {
            const char *end = in;
            while (start < end && isspace((unsigned char)*start)) start++;
            while (end > start && isspace((unsigned char)end[-1])) end--;
            if (count < MAX_MACRO_PARAMS) args[count] = strndup(start, (size_t)(end - start));
            count++;
            start = in + 1;
            if (!splits) {
                *text = start;
                return count;
            }
        }
        depth += (*in == '(') - (*in == ')');
        in = token_end(in);
    }
    for (int i = 0; i < count && i < MAX_MACRO_PARAMS; i++) free(args[i]);
    return -1;
}

static void expand_text(Preprocessor *pp, Text *out, const char *in, const ActiveList *outer);

static int find_param(const Macro *macro, const char *name, size_t length) {
    for (int i = 0; i < macro->param_count; i++) {
        if (strlen(macro->params[i]) == length && strncmp(macro->params[i], name, length) == 0) return i;
    }
    return -1;
}

// Appends a macro's body with its arguments in place of the parameters
static void substitute(Preprocessor *pp, Text *out, const Macro *macro, char **args, const ActiveList *active) {
    const char *in = macro->body;
    bool pastes = false, after_argument = false;        // the last token was ## or an expanded argument
    while (*in) {
        const char *next = in, *end = token_end(in);
        if (in[0] == '#' && in[1] == '#') {
            trim_end(out);
            in += 2;
            while (isspace((unsigned char)*in)) in++;
            pastes = true;
            continue;
        }
        if (*in == '#' && macro->type == MACRO_FUNCTION) {
            while (isspace((unsigned char)*++next)) ;
            end = token_end(next);
            int param = find_param(macro, next, (size_t)(end - next));
            if (param < 0) preprocessor_error(pp, "'#' needs a parameter after it in macro '%s'", macro->name);
            else append_string(out, args[param]);
            in = param < 0 ? in + 1 : end;
            pastes = false;
            continue;
        }
        int param = find_param(macro, in, (size_t)(end - in));
        while (isspace((unsigned char)*end)) end++;
        bool before_paste = end[0] == '#' && end[1] == '#';
        end = token_end(in);
        if (param < 0) {
            if (after_argument) append_apart(out, in, (size_t)(end - in));
            else text_append(out, in, (size_t)(end - in));
        } else if (pastes || before_paste) {
            // In ", ##__VA_ARGS__" the comma goes away with the arguments
            bool is_rest = macro->is_variadic && param == macro->param_count - 1;
            bool after_comma = pastes && is_rest && out->size && out->data[out->size - 1] == ',';
            if (after_comma && !*args[param]) out->data[--out->size] = '\0';
            if (after_comma) expand_text(pp, out, args[param], active);
            for (const char *c = after_comma ? "" : args[param]; *c; c++) {
                if (*c != PAINTED) text_append(out, c, 1);
            }
        } else {
            Text expanded = {0};
            text_append(&expanded, "", 0);
            expand_text(pp, &expanded, args[param], active);
            append_apart(out, expanded.data, expanded.size);
            free(expanded.data);
            after_argument = true;
            pastes = false;
            in = end;
            continue;
        }
        pastes = after_argument = false;
        in = end;
    }
}

// Expands the macros in a text. A macro's expansion replaces its name in the
// text and is then read again, together with what follows it.
static void expand_text(Preprocessor *pp, Text *out, const char *in, const ActiveList *outer) {
    char *text = strdup(in);
    size_t left = strlen(text);
    const char *at = text;
    ActiveList active = {0};
    // All of an argument is inside the macros that are being expanded around it
    for (int i = 0; outer && i < outer->count; i++) active_push(&active, outer->items[i].macro, 0);
    int always = active.count;

    while (*at) {
        while (active.count > always && active.items[active.count - 1].left >= left) active.count--;
        const char *end = token_end(at);
        char name[256];
        size_t length = (size_t)(end - at);
        Macro *macro = NULL;
        if (*at == PAINTED) {
            end = token_end(at + 1);
        } else if (is_name_start(at) && length < sizeof(name)) {
            memcpy(name, at, length);
            name[length] = '\0';
            if (strcmp(name, "__LINE__") == 0) {
                char number[16];
                snprintf(number, sizeof(number), "%d", pp->current_line);
                text_append(out, number, strlen(number));
                left -= length;
                at = end;
                continue;
            }
            macro = preprocessor_find_macro(pp, name);
        }
        for (int i = 0; macro && i < active.count; i++) {
            if (active.items[i].macro != macro) continue;
            char mark = PAINTED;
            text_append(out, &mark, 1);
            macro = NULL;
        }

        char *args[MAX_MACRO_PARAMS] = {NULL};
        int count = 0;
        if (macro && macro->type == MACRO_FUNCTION) {
            const char *next = end;
            while (isspace((unsigned char)*next)) next++;
            if (*next != '(') {
                if (!*next && !outer) pp->call_is_open = pp->call_is_name = true;
                macro = NULL;           // only a name
            } else {
                next++;
                count = split_arguments(macro, &next, args);
                if (count < 0) {
                    if (outer) preprocessor_error(pp, "The arguments of macro '%s' have no end", name);
                    else pp->call_is_open = true, pp->call_is_name = false;
                    macro = NULL;
                    count = 0;
                } else {
                    end = next;
                    if (macro->is_variadic && count == macro->param_count - 1) args[count++] = strdup("");
                    if (count != macro->param_count && !(count == 1 && !macro->param_count && !*args[0])) {
                        preprocessor_error(pp, "Macro '%s' takes %d argument%s, not %d", name, macro->param_count,
                                           macro->param_count == 1 ? "" : "s", count);
                        for (int i = 0; i < count && i < MAX_MACRO_PARAMS; i++) free(args[i]);
                        left -= (size_t)(end - at);
                        at = end;
                        continue;
                    }
                }
            }
        }
        if (!macro) {
            text_append(out, at, (size_t)(end - at));
            left -= (size_t)(end - at);
            at = end;
            continue;
        }

        size_t rest = strlen(end);
        Text next = {0};
        // The last character that was written keeps the two apart
        if (out->size) text_append(&next, out->data + out->size - 1, 1);
        size_t before = next.size;
        Text body = {0};
        text_append(&body, "", 0);
        substitute(pp, &body, macro, args, &active);
        append_apart(&next, body.data, body.size);
        append_apart(&next, end, rest);
        free(body.data);
        for (int i = 0; i < count && i < MAX_MACRO_PARAMS; i++) free(args[i]);
        memmove(next.data, next.data + before, next.size - before + 1);
        free(text);
        text = next.data;
        at = text;
        left = strlen(text);
        active_push(&active, macro, rest);
    }
    free(text);
    free(active.items);
}

char *preprocessor_expand_macros(Preprocessor *pp, const char *line) {
    Text out = {0};
    text_append(&out, "", 0);
    pp->call_is_open = false;
    expand_text(pp, &out, line, NULL);
    char *to = out.data;
    for (const char *from = out.data; *from; from++) {
        if (*from != PAINTED) *to++ = *from;
    }
    *to = '\0';
    return out.data;
}

// ---- #if expressions ----

typedef struct {
    Preprocessor *pp;
    const char *pos;
    bool failed;
    int depth;      // of macros in macros
    int skips;      // more than 0 where the value is not used
} Condition;

static long cond_value(Condition *c);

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
    if (cond_accept(c, "-")) return (long)(0 - (unsigned long)cond_primary(c));
    if (cond_accept(c, "+")) return cond_primary(c);
    if (cond_accept(c, "~")) return ~cond_primary(c);
    if (cond_accept(c, "(")) {
        long value = cond_value(c);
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
        Macro *macro = preprocessor_find_macro(c->pp, name);
        // A name that is not a macro counts as 0
        if (!macro) return 0;
        const char *start = c->pos - strlen(name);
        if (macro->type == MACRO_FUNCTION && cond_accept(c, "(")) {
            for (int depth = 1; depth && *c->pos; c->pos++) depth += (*c->pos == '(') - (*c->pos == ')');
        }
        char *call = strndup(start, (size_t)(c->pos - start));
        char *value = preprocessor_expand_macros(c->pp, call);
        long number = 0;
        if (strcmp(value, call) != 0) {
            Condition inner = {c->pp, value, c->depth > 50, c->depth + 1, c->skips};
            if (!inner.failed) number = cond_value(&inner);
            while (isspace((unsigned char)*inner.pos)) inner.pos++;
            if (inner.failed || *inner.pos) c->failed = true;
        }
        free(call);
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

// The operators with two sides, longest first so that "<" is not found in "<<"
static const struct { const char *text; int level; } cond_operators[] = {
    {"||", 1}, {"&&", 2}, {"==", 6}, {"!=", 6}, {"<=", 7}, {">=", 7}, {"<<", 8}, {">>", 8}, {"|", 3}, {"^", 4},
    {"&", 5}, {"<", 7}, {">", 7}, {"+", 9}, {"-", 9}, {"*", 10}, {"/", 10}, {"%", 10},
};

static long cond_apply(Condition *c, const char *op, long a, long b) {
    unsigned long x = (unsigned long)a, y = (unsigned long)b;
    switch (op[0]) {
        case '=': return a == b;
        case '!': return a != b;
        case '+': return (long)(x + y);
        case '-': return (long)(x - y);
        case '*': return (long)(x * y);
        case '^': return a ^ b;
        case '|': return op[1] ? a || b : a | b;
        case '&': return op[1] ? a && b : a & b;
        case '<': return op[1] == '<' ? (long)(x << (y & 63)) : op[1] ? a <= b : a < b;
        case '>': return op[1] == '>' ? a >> (y & 63) : op[1] ? a >= b : a > b;
        default: break;
    }
    if (!b) {
        // Only a division that counts is wrong, unlike in "defined(N) && 8 / N"
        if (!c->skips) c->failed = true;
        return 0;
    }
    if (b == -1) return op[0] == '/' ? (long)(0 - x) : 0;
    return op[0] == '/' ? a / b : a % b;
}

static long cond_binary(Condition *c, int level) {
    long value = cond_primary(c);
    for (;;) {
        const char *op = NULL;
        int found = 0;
        for (size_t i = 0; !op && i < sizeof(cond_operators) / sizeof(cond_operators[0]); i++) {
            const char *before = c->pos;
            if (!cond_accept(c, cond_operators[i].text)) continue;
            op = cond_operators[i].text;
            found = cond_operators[i].level;
            if (found < level) c->pos = before;
        }
        if (!op || found < level) return value;
        bool skips = (found == 1 && value) || (found == 2 && !value);
        c->skips += skips;
        long right = cond_binary(c, found + 1);
        c->skips -= skips;
        value = cond_apply(c, op, value, right);
    }
}

static long cond_value(Condition *c) {
    long value = cond_binary(c, 1);
    if (!cond_accept(c, "?")) return value;
    c->skips += !value;
    long yes = cond_value(c);
    c->skips -= !value;
    if (!cond_accept(c, ":")) c->failed = true;
    c->skips += !!value;
    long no = cond_value(c);
    c->skips -= !!value;
    return value ? yes : no;
}

bool preprocessor_evaluate_condition(Preprocessor *pp, const char *condition) {
    Condition c = {pp, condition, false, 0, 0};
    long value = cond_value(&c);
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
        *end++ = '\0';
        const char *params[MAX_MACRO_PARAMS];
        int count = 0;
        bool is_variadic = false, valid = true;
        while (isspace((unsigned char)*end)) end++;
        if (*end == ')') end++;
        else for (bool more = true; more && valid;) {
            while (isspace((unsigned char)*end)) end++;
            char *param = end;
            if (strncmp(end, "...", 3) == 0) {
                is_variadic = true;
                param = "__VA_ARGS__";
                end += 3;
            } else {
                while (is_name_char(*end)) end++;
            }
            valid = count < MAX_MACRO_PARAMS && !isdigit((unsigned char)*param) && (is_variadic || end > param);
            char *param_end = end;
            while (isspace((unsigned char)*end)) end++;
            valid = valid && (*end == ')' || (*end == ',' && !is_variadic));
            more = *end == ',';
            if (*end) end++;
            if (!is_variadic) *param_end = '\0';
            if (valid) params[count++] = param;
        }
        bool result = valid && preprocessor_define_function_macro(pp, name, params, count, is_variadic,
                                                                  preprocessor_trim_whitespace(end));
        if (!valid) preprocessor_error(pp, "The parameters of macro '%s' are not valid", name);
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