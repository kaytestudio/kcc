#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <sys/wait.h>
#include <unistd.h>

// Project-specific includes
#include "kcc.h"

void print_usage(const char *program_name) {
    printf("KCC - Kayte C Compiler v%s\n\n", KCC_VERSION);
    printf("Usage: %s [options] <input_file>\n\n", program_name);
    printf("Options:\n");
    printf("  -o <file>     Specify output file\n");
    printf("  -arch <cpu>   Generate code for arm64, x86_64 or sh2 (default: this machine)\n");
    printf("                sh2, for the Sega Saturn, is not complete yet; use with -S\n");
    printf("  --target=<t>  arm64-macos, x86_64-macos, arm64-linux, x86_64-linux or sh2\n");
    printf("  --bare-metal  Generate ELF assembly for no operating system; use with -S\n");
    printf("  -I <dir>      Search a directory for include files\n");
    printf("  -L <dir>      Search a directory for libraries\n");
    printf("  -l <name>     Link with a library\n");
    printf("  -c            Compile to an object file, don't link\n");
    printf("  -S            Stop after generating assembly (<output>.s)\n");
    printf("  -E            Run preprocessor only\n");
    printf("  --no-preprocess Skip preprocessing step\n");
    printf("  -O            Accepted, but has no effect yet\n");
    printf("  -v, --verbose Enable verbose output\n");
    printf("  -d, --debug   Enable debug mode\n");
    printf("  -h, --help    Show this help message\n");
    printf("  --version     Show version information\n");
    printf("\nExamples:\n");
    printf("  %s hello.c\n", program_name);
    printf("  %s -o hello hello.c\n", program_name);
    printf("  %s -arch x86_64 -o hello hello.c\n", program_name);
    printf("  %s -E macros.c > preprocessed.c\n", program_name);
    printf("  %s -arch arm64 --bare-metal -S kernel.c\n", program_name);
}

void print_version(void) {
    printf("KCC (Kayte C Compiler) version %s\n", KCC_VERSION);
    printf("Copyright (c) 2025 KCC Contributors\n");
    printf("This is free software; see the source for copying conditions.\n");
}

static const char *arch_name(KccTarget target) {
    return target.arch == KCC_ARCH_ARM64 ? "arm64" : target.arch == KCC_ARCH_SH2 ? "sh2" : "x86_64";
}

static bool parse_arch(const char *name, KccArch *arch) {
    if (strcmp(name, "arm64") == 0 || strcmp(name, "aarch64") == 0) {
        *arch = KCC_ARCH_ARM64;
    } else if (strcmp(name, "x86_64") == 0 || strcmp(name, "amd64") == 0 || strcmp(name, "intel") == 0) {
        *arch = KCC_ARCH_X86_64;
    } else if (strcmp(name, "sh2") == 0) {
        *arch = KCC_ARCH_SH2;
    } else {
        fprintf(stderr, "Error: Unknown architecture '%s' (use arm64, x86_64 or sh2)\n", name);
        return false;
    }
    return true;
}

// Parses "<arch>" or "<arch>-<platform>"
static bool parse_target(const char *text, KccTarget *target) {
    char arch[32];
    const char *dash = strchr(text, '-');
    size_t length = dash ? (size_t)(dash - text) : strlen(text);
    if (length >= sizeof(arch)) length = sizeof(arch) - 1;
    memcpy(arch, text, length);
    arch[length] = '\0';
    if (!parse_arch(arch, &target->arch)) return false;

    if (!dash) return true;
    if (target->arch == KCC_ARCH_SH2) {
        fprintf(stderr, "Error: sh2 has no operating system; use only --target=sh2\n");
        return false;
    }
    if (strcmp(dash + 1, "macos") == 0) {
        target->platform = KCC_PLATFORM_MACOS;
    } else if (strcmp(dash + 1, "linux") == 0) {
        target->platform = KCC_PLATFORM_LINUX;
    } else {
        fprintf(stderr, "Error: Unknown platform '%s' (use macos or linux)\n", dash + 1);
        return false;
    }
    return true;
}

// Runs a program without going through a shell, so any file name is safe
static bool run_command(char *const argv[], bool verbose) {
    if (verbose) {
        for (int i = 0; argv[i]; i++) printf("%s%s", i ? " " : "Running: ", argv[i]);
        printf("\n");
    }
    fflush(stdout);
    pid_t pid = fork();
    if (pid < 0) {
        perror("Error: Cannot start a new process");
        return false;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "Error: Cannot run %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static char *with_suffix(const char *path, const char *suffix) {
    size_t size = strlen(path) + strlen(suffix) + 1;
    char *result = malloc(size);
    if (!result) error_fatal("Memory allocation failed");
    snprintf(result, size, "%s%s", path, suffix);
    return result;
}

// Assembles, and links unless -c was given. clang does both on macOS and can
// do so for either CPU; on Linux the system compiler handles its own CPU.
static bool assemble_and_link(const char *asm_file, const char *output, const CompilerOptions *opts) {
    KccTarget host = codegen_host_target();
    if (opts->target.platform != host.platform ||
        (host.platform == KCC_PLATFORM_LINUX && opts->target.arch != host.arch)) {
        fprintf(stderr, "Error: Only assembly can be generated for this target here; add -S\n");
        return false;
    }

    char **argv = calloc((size_t)opts->link_arg_count + 10, sizeof(char *));
    if (!argv) error_fatal("Memory allocation failed");
    int count = 0;
    argv[count++] = host.platform == KCC_PLATFORM_MACOS ? "clang" : "cc";
    if (host.platform == KCC_PLATFORM_MACOS) {
        argv[count++] = "-arch";
        argv[count++] = (char *)arch_name(opts->target);
    }
    if (opts->compile_only) argv[count++] = "-c";
    argv[count++] = (char *)asm_file;
    argv[count++] = "-o";
    argv[count++] = (char *)output;
    if (!opts->compile_only) {
        for (int i = 0; i < opts->link_arg_count; i++) argv[count++] = opts->link_args[i];
    }
    bool ok = run_command(argv, opts->verbose);
    free(argv);
    return ok;
}

static void debug_print_tokens(const char *source, const char *filename) {
    Lexer *lexer = lexer_create(source, filename);
    if (!lexer) return;
    while (true) {
        Token token = lexer_next_token(lexer);
        printf("%d:%d %s '%s'\n", token.line, token.column,
               token_type_to_string(token.type), token.value ? token.value : "");
        free(token.value);
        if (token.type == TOKEN_EOF) break;
    }
    lexer_destroy(lexer);
}

int compile_file(const char *input_file, const char *output_file, CompilerOptions *opts) {
    int result = 1;
    Preprocessor *preprocessor = NULL;
    char *source = NULL;
    Lexer *lexer = NULL;
    Parser *parser = NULL;
    ASTNode *ast = NULL;
    CodeGenerator *codegen = NULL;
    char *asm_file = NULL;

    error_reset();
    data_model_set(opts->target);

    if (opts->no_preprocess) {
        source = read_file(input_file);
    } else {
        preprocessor = preprocessor_create();
        if (!preprocessor) goto cleanup;
        preprocessor_set_target(preprocessor, opts->target);
        preprocessor->include_dirs = (const char **)opts->include_dirs;
        preprocessor->include_dir_count = opts->include_dir_count;
        source = preprocessor_process_file(preprocessor, input_file);
    }
    if (!source) {
        fprintf(stderr, "Error: Cannot preprocess '%s'\n", input_file);
        goto cleanup;
    }
    if (opts->preprocess_only) {
        fputs(source, stdout);
        result = 0;
        goto cleanup;
    }
    if (opts->debug) debug_print_tokens(source, input_file);

    lexer = lexer_create(source, input_file);
    if (lexer) {
        lexer->char_unsigned = codegen_char_is_unsigned(opts->target);
        lexer->va_list_kind = opts->target.arch == KCC_ARCH_SH2 ? 0 : opts->target.arch != KCC_ARCH_ARM64 ? 1 :
                              opts->target.platform == KCC_PLATFORM_MACOS ? 0 : 2;
    }
    parser = lexer ? parser_create(lexer) : NULL;
    if (!parser) goto cleanup;
    ast = parser_parse_program(parser);
    if (ast && (opts->verbose || opts->debug)) {
        printf("AST:\n");
        ast_print(ast, 0);
    }
    if (!ast || error_has_errors()) {
        fprintf(stderr, "Error: %s has syntax errors\n", input_file);
        goto cleanup;
    }

    asm_file = with_suffix(output_file, ".s");
    codegen = codegen_create(asm_file, opts->target);
    if (!codegen) {
        fprintf(stderr, "Error: Cannot write '%s'\n", asm_file);
        goto cleanup;
    }
    bool generated = codegen_generate(codegen, ast);
    codegen_destroy(codegen);
    if (!generated) {
        fprintf(stderr, "Error: Cannot generate code for %s\n", input_file);
        remove(asm_file);
        goto cleanup;
    }

    if (opts->keep_asm) {
        printf("Assembly file generated: %s\n", asm_file);
        result = 0;
        goto cleanup;
    }

    bool built = assemble_and_link(asm_file, output_file, opts);
    remove(asm_file);
    if (!built) {
        fprintf(stderr, "Error: %s '%s' failed\n", opts->compile_only ? "Assembling" : "Linking", output_file);
        goto cleanup;
    }
    printf("Compilation successful: %s -> %s (%s)\n", input_file, output_file, arch_name(opts->target));
    result = 0;

cleanup:
    free(asm_file);
    ast_destroy(ast);
    parser_destroy(parser);
    lexer_destroy(lexer);
    free(source);
    preprocessor_destroy(preprocessor);
    return result;
}

int main(int argc, char *argv[]) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    CompilerOptions opts = {0};
    opts.target = codegen_host_target();
    // Neither list can be longer than the command line
    opts.include_dirs = calloc((size_t)argc, sizeof(char *));
    opts.link_args = calloc((size_t)argc, sizeof(char *));
    if (!opts.include_dirs || !opts.link_args) error_fatal("Memory allocation failed");

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        bool has_value = i + 1 < argc;
        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else if (strcmp(arg, "--version") == 0) {
            print_version();
            return 0;
        } else if (strcmp(arg, "-v") == 0 || strcmp(arg, "--verbose") == 0) {
            opts.verbose = true;
        } else if (strcmp(arg, "-d") == 0 || strcmp(arg, "--debug") == 0) {
            opts.debug = true;
        } else if (strcmp(arg, "-O") == 0) {
            opts.optimize = true;
        } else if (strcmp(arg, "-S") == 0) {
            opts.keep_asm = true;
        } else if (strcmp(arg, "-c") == 0) {
            opts.compile_only = true;
        } else if (strcmp(arg, "-E") == 0) {
            opts.preprocess_only = true;
        } else if (strcmp(arg, "--bare-metal") == 0) {
            opts.bare_metal = true;
        } else if (strcmp(arg, "--no-preprocess") == 0) {
            opts.no_preprocess = true;
        } else if (strncmp(arg, "--target=", 9) == 0) {
            if (!parse_target(arg + 9, &opts.target)) return 1;
        } else if (strncmp(arg, "-I", 2) == 0 && (arg[2] || has_value)) {
            opts.include_dirs[opts.include_dir_count++] = arg[2] ? argv[i] + 2 : argv[++i];
        } else if ((strncmp(arg, "-L", 2) == 0 || strncmp(arg, "-l", 2) == 0) && (arg[2] || has_value)) {
            opts.link_args[opts.link_arg_count++] = argv[i];
            if (!arg[2]) opts.link_args[opts.link_arg_count++] = argv[++i];
        } else if (strcmp(arg, "-arch") == 0 || strcmp(arg, "-o") == 0) {
            if (!has_value) {
                fprintf(stderr, "Error: %s requires a value\n", arg);
                return 1;
            }
            i++;
            if (strcmp(arg, "-o") == 0) opts.output_file = argv[i];
            else if (!parse_arch(argv[i], &opts.target.arch)) return 1;
        } else if (arg[0] == '-') {
            fprintf(stderr, "Error: Unknown option '%s'\n", arg);
            print_usage(argv[0]);
            return 1;
        } else {
            if (opts.input_file) {
                fprintf(stderr, "Error: Multiple input files specified\n");
                return 1;
            }
            opts.input_file = argv[i];
        }
    }

    if (!opts.input_file) {
        fprintf(stderr, "Error: No input file specified\n");
        print_usage(argv[0]);
        return 1;
    }
    if (opts.bare_metal || opts.target.arch == KCC_ARCH_SH2) opts.target.platform = KCC_PLATFORM_NONE;
    if (!opts.output_file) opts.output_file = opts.compile_only ? "a.o" : "a.out";

    int result = compile_file(opts.input_file, opts.output_file, &opts);
    free(opts.include_dirs);
    free(opts.link_args);
    return result;
}
