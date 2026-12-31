#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <ctype.h>
#include "kcc.h"
#include "lexer.h"

// Keywords table
static const struct {
    const char *keyword;
    TokenType type;
} keywords[] = {
    {"int", TOKEN_INT},
    {"char", TOKEN_CHAR_KW},
    {"void", TOKEN_VOID},
    {"if", TOKEN_IF},
    {"else", TOKEN_ELSE},
    {"while", TOKEN_WHILE},
    {"_Bool", TOKEN_BOOL_KW},
    {"for", TOKEN_FOR},
    {"return", TOKEN_RETURN},
    {"break", TOKEN_BREAK},
    {"continue", TOKEN_CONTINUE},
    {"id", TOKEN_ID},
    {"YES", TOKEN_YES},
    {"NO", TOKEN_NO},
    {"nil", TOKEN_NIL},
    {"self", TOKEN_SELF},
    {"super", TOKEN_SUPER},
    {"typedef", TOKEN_TYPEDEF},
    {"struct", TOKEN_STRUCT},
    {"union", TOKEN_UNION},
    {"enum", TOKEN_ENUM},
    {"long", TOKEN_LONG},
    {"float", TOKEN_FLOAT},
    {"double", TOKEN_DOUBLE},
    {"short", TOKEN_SHORT},
    {"signed", TOKEN_SIGNED},
    {"unsigned", TOKEN_UNSIGNED},
    {"sizeof", TOKEN_SIZEOF},
    {"const", TOKEN_CONST},
    {"volatile", TOKEN_VOLATILE},
    {"static", TOKEN_STATIC},
    {"extern", TOKEN_EXTERN},
    {"asm", TOKEN_ASM},
    {"__asm__", TOKEN_ASM},
    {"__asm", TOKEN_ASM},
    {NULL, TOKEN_UNKNOWN}
};

Lexer *lexer_create(const char *input, const char *filename) {
    if (!input) return NULL;
    
    Lexer *lexer = malloc(sizeof(Lexer));
    if (!lexer) return NULL;
    
    memset(lexer, 0, sizeof(Lexer));
    lexer->input_length = strlen(input);
    lexer->input = strdup(input);
    lexer->source = lexer->input;
    lexer->pos = 0;
    lexer->position = 0;
    lexer->current = 0;
    lexer->line = 1;
    lexer->column = 1;
    lexer->has_error = false;
    const char *extension = filename ? strrchr(filename, '.') : NULL;
    lexer->objc_mode = extension && strcmp(extension, ".m") == 0;
    
    return lexer;
}

void lexer_destroy(Lexer *lexer) {
    if (lexer) {
        free(lexer->input);
        free(lexer->error_message);
        free(lexer);
    }
}

static char current_char(Lexer *lexer) {
    if (lexer->pos >= lexer->input_length) return '\0';
    return lexer->input[lexer->pos];
}

static char peek_char(Lexer *lexer) {
    if (lexer->pos + 1 >= lexer->input_length) return '\0';
    return lexer->input[lexer->pos + 1];
}

static void advance(Lexer *lexer) {
    if (lexer->pos < lexer->input_length) {
        if (lexer->input[lexer->pos] == '\n') {
            lexer->line++;
            lexer->column = 1;
        } else {
            lexer->column++;
        }
        lexer->pos++;
        lexer->position = lexer->pos;
        lexer->current = lexer->pos;
    }
}

static void skip_whitespace(Lexer *lexer) {
    while (isspace(current_char(lexer))) {
        advance(lexer);
    }
}

// Words that only Objective-C reserves; "id" and "self" are common names in C
static bool is_objc_word(TokenType type) {
    return type == TOKEN_ID || type == TOKEN_YES || type == TOKEN_NO || type == TOKEN_NIL ||
           type == TOKEN_SELF || type == TOKEN_SUPER;
}

bool is_keyword(const char *str, TokenType *type) {
    for (int i = 0; keywords[i].keyword != NULL; i++) {
        if (strcmp(str, keywords[i].keyword) == 0) {
            *type = keywords[i].type;
            return true;
        }
    }
    return false;
}

static Token read_identifier(Lexer *lexer) {
    Token token;
    memset(&token, 0, sizeof(Token));
    token.line = lexer->line;
    token.column = lexer->column;
    
    char buffer[256];
    int i = 0;
    
    while ((isalnum(current_char(lexer)) || current_char(lexer) == '_') && i < 255) {
        buffer[i++] = current_char(lexer);
        advance(lexer);
    }
    buffer[i] = '\0';
    
    token.value = strdup(buffer);
    
    if (!is_keyword(buffer, &token.type) || (is_objc_word(token.type) && !lexer->objc_mode)) {
        token.type = TOKEN_IDENTIFIER;
    }
    
    return token;
}

static Token read_number(Lexer *lexer) {
    Token token;
    memset(&token, 0, sizeof(Token));
    token.type = TOKEN_NUMBER;
    token.line = lexer->line;
    token.column = lexer->column;
    
    // Letters are kept so that 0x1F works and 12abc is reported by the parser
    size_t start = lexer->pos;
    bool hex = current_char(lexer) == '0' && tolower((unsigned char)peek_char(lexer)) == 'x';
    while (isalnum((unsigned char)current_char(lexer)) ||
           (current_char(lexer) == '.' && peek_char(lexer) != '.')) {
        char c = (char)tolower((unsigned char)current_char(lexer));
        advance(lexer);
        // The sign in 1e-5 and 0x1p-5 belongs to the number
        if (c == (hex ? 'p' : 'e') && (current_char(lexer) == '+' || current_char(lexer) == '-')) advance(lexer);
    }
    
    token.value = strndup(lexer->input + start, lexer->pos - start);
    token.literal.int_value = atoi(token.value);
    
    return token;
}

static Token read_string(Lexer *lexer) {
    Token token;
    memset(&token, 0, sizeof(Token));
    token.type = TOKEN_STRING;
    token.line = lexer->line;
    token.column = lexer->column;
    
    advance(lexer); // skip opening quote
    
    // The raw text is kept; escapes are decoded when code is generated.
    size_t start = lexer->pos;
    while (current_char(lexer) != '"' && current_char(lexer) != '\n' && current_char(lexer) != '\0') {
        if (current_char(lexer) == '\\') advance(lexer);
        advance(lexer);
    }
    token.value = strndup(lexer->input + start, lexer->pos - start);

    if (current_char(lexer) == '"') {
        advance(lexer); // skip closing quote
    } else {
        token.type = TOKEN_UNKNOWN; // unterminated
    }
    return token;
}

// Reads a character constant; the value is in literal.int_value
static Token read_char(Lexer *lexer) {
    Token token;
    memset(&token, 0, sizeof(Token));
    token.type = TOKEN_UNKNOWN;
    token.line = lexer->line;
    token.column = lexer->column;

    char text[16], decoded[16];
    int i = 0;
    advance(lexer); // skip opening quote
    while (current_char(lexer) != '\'' && current_char(lexer) != '\n' &&
           current_char(lexer) != '\0' && i < 15) {
        if (current_char(lexer) == '\\' && i < 14) {
            text[i++] = '\\';
            advance(lexer);
        }
        text[i++] = current_char(lexer);
        advance(lexer);
    }
    text[i] = '\0';
    token.value = strdup(text);
    if (current_char(lexer) == '\'' && codegen_decode_string(text, decoded) == 1) {
        advance(lexer); // skip closing quote
        token.type = TOKEN_CHAR;
        token.literal.int_value = lexer->char_unsigned ? (unsigned char)decoded[0] : (signed char)decoded[0];
    }
    return token;
}

static const struct {
    const char *text;
    TokenType type;
} operators[] = {
    // Longer ones first: "<<=" starts with "<<"
    {"<<=", TOKEN_LEFT_SHIFT_ASSIGN}, {">>=", TOKEN_RIGHT_SHIFT_ASSIGN},
    {"==", TOKEN_EQUAL},         {"!=", TOKEN_NOT_EQUAL},
    {"<=", TOKEN_LESS_EQUAL},    {">=", TOKEN_GREATER_EQUAL},
    {"&&", TOKEN_AND},           {"||", TOKEN_OR},
    {"<<", TOKEN_LEFT_SHIFT},    {">>", TOKEN_RIGHT_SHIFT},
    {"++", TOKEN_INCREMENT},     {"--", TOKEN_DECREMENT},
    {"+=", TOKEN_PLUS_ASSIGN},   {"-=", TOKEN_MINUS_ASSIGN},
    {"*=", TOKEN_MULTIPLY_ASSIGN}, {"/=", TOKEN_DIVIDE_ASSIGN},
    {"%=", TOKEN_MODULO_ASSIGN}, {"&=", TOKEN_AND_ASSIGN},
    {"|=", TOKEN_OR_ASSIGN},     {"^=", TOKEN_XOR_ASSIGN},
    {"->", TOKEN_ARROW},
};

/** Reads what follows "#pragma pack": (), (n), (push), (push, n), (pop) or (show). */
static void lexer_read_pack(Lexer *lexer, const char *text) {
    char inside[64], word[8] = "", rest = 0;
    int size = -1;
    bool valid = sscanf(text, " ( %63[^)]", inside) == 1;
    if (!valid) {
        // "()" goes back to the normal layout
        while (isspace((unsigned char)*text)) text++;
        if (*text == '(') text++;
        while (isspace((unsigned char)*text)) text++;
        valid = *text == ')';
        size = 0;
    } else if (sscanf(inside, "%d %c", &size, &rest) != 1) {
        size = -1;
        rest = 0;
        int found = sscanf(inside, "%7[a-z] %c", word, &rest);
        if (found == 2) valid = rest == ',' && sscanf(strchr(inside, ',') + 1, "%d %c", &size, &rest) == 1;
        if (strcmp(word, "show") == 0) return;
        if (strcmp(word, "push") != 0 && strcmp(word, "pop") != 0) valid = false;
    }
    if (!valid || (size != -1 && size != 0 && size != 1 && size != 2 && size != 4 && size != 8 && size != 16)) {
        error_syntax(lexer->line, 1, "This #pragma pack is not supported");
        return;
    }
    if (strcmp(word, "push") == 0) {
        if (lexer->pack_depth == 32) {
            error_syntax(lexer->line, 1, "Too many #pragma pack(push)");
            return;
        }
        lexer->pack_stack[lexer->pack_depth++] = lexer->pack;
    } else if (strcmp(word, "pop") == 0) {
        if (lexer->pack_depth) lexer->pack = lexer->pack_stack[--lexer->pack_depth];
        else fprintf(stderr, "Warning at line %d: #pragma pack(pop) without a push\n", lexer->line);
    }
    if (size >= 0) lexer->pack = size;
}

static Token lexer_read_token(Lexer *lexer);

Token lexer_next_token(Lexer *lexer) {
    Token token = lexer_read_token(lexer);
    token.pack = lexer->pack;
    return token;
}

static Token lexer_read_token(Lexer *lexer) {
    Token token;
    memset(&token, 0, sizeof(Token));




    while (current_char(lexer) != '\0') {
        skip_whitespace(lexer);
        
        token.line = lexer->line;
        token.column = lexer->column;
        
        char c = current_char(lexer);

        if (c == '\0') break;

        // "#line N" from the preprocessor: the next line is N + 1
        if (c == '#' && lexer->column == 1 && strncmp(lexer->input + lexer->pos, "#line ", 6) == 0) {
            int line = atoi(lexer->input + lexer->pos + 6);
            while (current_char(lexer) != '\0' && current_char(lexer) != '\n') {
                advance(lexer);
            }
            lexer->line = line;
            continue;
        }

        // Other pragmas have no effect
        if (c == '#' && lexer->column == 1 && strncmp(lexer->input + lexer->pos, "#pragma", 7) == 0) {
            const char *text = lexer->input + lexer->pos + 7;
            while (*text == ' ' || *text == '\t') text++;
            if (strncmp(text, "pack", 4) == 0 && !isalnum((unsigned char)text[4]) && text[4] != '_') {
                lexer_read_pack(lexer, text + 4);
            }
            while (current_char(lexer) != '\0' && current_char(lexer) != '\n') {
                advance(lexer);
            }
            continue;
        }

        // Handle single-line comments
        if (c == '/' && peek_char(lexer) == '/') {
            while (current_char(lexer) != '\0' && current_char(lexer) != '\n') {
                advance(lexer);
            }
            continue;
        }

        // Handle multi-line comments
        if (c == '/' && peek_char(lexer) == '*') {
            advance(lexer); // skip '/'
            advance(lexer); // skip '*'
            while (current_char(lexer) != '\0') {
                if (current_char(lexer) == '*') {
                    advance(lexer);
                    if (current_char(lexer) == '/') {
                        advance(lexer);
                        break;
                    }
                } else {
                    advance(lexer);
                }
            }
            continue;
        }

        
        if (c == '@') {
            advance(lexer);
            if (isalpha(current_char(lexer))) {
                Token id_token = read_identifier(lexer);
                // Handle @interface, @implementation, etc.
                if (strcmp(id_token.value, "interface") == 0) {
                    token.type = TOKEN_AT_INTERFACE;
                } else if (strcmp(id_token.value, "implementation") == 0) {
                    token.type = TOKEN_AT_IMPLEMENTATION;
                } else if (strcmp(id_token.value, "protocol") == 0) {
                    token.type = TOKEN_AT_PROTOCOL;
                } else if (strcmp(id_token.value, "property") == 0) {
                    token.type = TOKEN_AT_PROPERTY;
                } else if (strcmp(id_token.value, "end") == 0) {
                    token.type = TOKEN_AT_END;
                } else {
                    token.type = TOKEN_AT_IDENTIFIER;
                }
                token.value = malloc(strlen(id_token.value) + 2);
                sprintf(token.value, "@%s", id_token.value);
                free(id_token.value);
                return token;
            } else if (c == '"') {
                token = read_string(lexer);
                token.type = TOKEN_NSSTRING_LITERAL;
                return token;
            } else {
                token.type = TOKEN_AT;
                token.value = strdup("@");
                return token;
            }
        }
        
        if (isalpha(c) || c == '_') {
            return read_identifier(lexer);
        }
        
        if (isdigit(c) || (c == '.' && isdigit((unsigned char)peek_char(lexer)))) {
            return read_number(lexer);
        }
        
        if (c == '"') {
            return read_string(lexer);
        }

        if (c == '\'') {
            return read_char(lexer);
        }

        // Operators of two or three characters
        for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); i++) {
            size_t length = strlen(operators[i].text);
            if (strncmp(lexer->input + lexer->pos, operators[i].text, length) == 0) {
                while (length--) advance(lexer);
                token.type = operators[i].type;
                token.value = strdup(operators[i].text);
                return token;
            }
        }

        advance(lexer);
        token.value = malloc(2);
        token.value[0] = c;
        token.value[1] = '\0';
        
        switch (c) {
            case '+': token.type = TOKEN_PLUS; break;
            case '-': token.type = TOKEN_MINUS; break;
            case '*': token.type = TOKEN_MULTIPLY; break;
            case '/': token.type = TOKEN_DIVIDE; break;
            case '=': token.type = TOKEN_ASSIGN; break;
            case ';': token.type = TOKEN_SEMICOLON; break;
            case ',': token.type = TOKEN_COMMA; break;
            case '(': token.type = TOKEN_LPAREN; break;
            case ')': token.type = TOKEN_RPAREN; break;
            case '{': token.type = TOKEN_LBRACE; break;
            case '}': token.type = TOKEN_RBRACE; break;
            case '[': token.type = TOKEN_LBRACKET; break;
            case ']': token.type = TOKEN_RBRACKET; break;
            case ':': token.type = TOKEN_COLON; break;
            case '.': token.type = TOKEN_DOT; break;
            // Add this case to your switch statement in lexer_next_token function
            // Add it right before the default case:

            case '#': token.type = TOKEN_HASH; break;
            case '?': token.type = TOKEN_QUESTION; break;
            case '~': token.type = TOKEN_BITWISE_NOT; break;
            case '^': token.type = TOKEN_BITWISE_XOR; break;
            case '<': token.type = TOKEN_LESS; break;
            case '>': token.type = TOKEN_GREATER; break;
            case '!': token.type = TOKEN_NOT; break;
            case '&': token.type = TOKEN_AMPERSAND; break;
            case '|': token.type = TOKEN_PIPE; break;
            case '%': token.type = TOKEN_MODULO; break;
            default: token.type = TOKEN_UNKNOWN; break;
        }

        return token;
    }

    token.type = TOKEN_EOF;
    token.value = strdup("EOF");
    token.line = lexer->line;
    token.column = lexer->column;

    return token;
}

const char *token_type_to_string(TokenType type) {
    switch (type) {
        case TOKEN_EOF: return "EOF";
        case TOKEN_IDENTIFIER: return "IDENTIFIER";
        case TOKEN_NUMBER: return "NUMBER";
        case TOKEN_STRING: return "STRING";
        case TOKEN_INT: return "INT";
        case TOKEN_CHAR_KW: return "CHAR_KW";
        case TOKEN_VOID: return "VOID";
        case TOKEN_IF: return "IF";
        case TOKEN_ELSE: return "ELSE";
        case TOKEN_WHILE: return "WHILE";
        case TOKEN_FOR: return "FOR";
        case TOKEN_RETURN: return "RETURN";
        case TOKEN_BREAK: return "BREAK";
        case TOKEN_CONTINUE: return "CONTINUE";
        case TOKEN_PLUS: return "PLUS";
        case TOKEN_MINUS: return "MINUS";
        case TOKEN_MULTIPLY: return "MULTIPLY";
        case TOKEN_DIVIDE: return "DIVIDE";
        case TOKEN_ASSIGN: return "ASSIGN";
        case TOKEN_SEMICOLON: return "SEMICOLON";
        case TOKEN_COMMA: return "COMMA";
        case TOKEN_LPAREN: return "LPAREN";
        case TOKEN_RPAREN: return "RPAREN";
        case TOKEN_LBRACE: return "LBRACE";
        case TOKEN_RBRACE: return "RBRACE";
        case TOKEN_LBRACKET: return "LBRACKET";
        case TOKEN_RBRACKET: return "RBRACKET";
        case TOKEN_COLON: return "COLON";
        case TOKEN_DOT: return "DOT";
        case TOKEN_AT: return "AT";
        case TOKEN_AT_INTERFACE: return "AT_INTERFACE";
        case TOKEN_AT_IMPLEMENTATION: return "AT_IMPLEMENTATION";
        case TOKEN_AT_PROTOCOL: return "AT_PROTOCOL";
        case TOKEN_AT_PROPERTY: return "AT_PROPERTY";
        case TOKEN_AT_END: return "AT_END";
        case TOKEN_AT_IDENTIFIER: return "AT_IDENTIFIER";
        case TOKEN_NSSTRING_LITERAL: return "NSSTRING_LITERAL";
        case TOKEN_ID: return "ID";
        case TOKEN_YES: return "YES";
        case TOKEN_NO: return "NO";
        case TOKEN_NIL: return "NIL";
        case TOKEN_SELF: return "SELF";
        case TOKEN_SUPER: return "SUPER";
        case TOKEN_HASH: return "HASH";
        case TOKEN_QUESTION: return "QUESTION";
        case TOKEN_BITWISE_NOT: return "BITWISE_NOT";
        case TOKEN_BITWISE_XOR: return "BITWISE_XOR";
        case TOKEN_TYPEDEF: return "TYPEDEF";
        case TOKEN_STRUCT: return "STRUCT";
        case TOKEN_UNION: return "UNION";
        case TOKEN_ENUM: return "ENUM";
        case TOKEN_LESS: return "LESS";
        case TOKEN_GREATER: return "GREATER";
        case TOKEN_EQUAL: return "EQUAL";
        case TOKEN_AND: return "AND";
        case TOKEN_OR: return "OR";
        case TOKEN_NOT: return "NOT";
        case TOKEN_AMPERSAND: return "AMPERSAND";
        case TOKEN_PIPE: return "PIPE";
        case TOKEN_LEFT_SHIFT: return "LEFT_SHIFT";
        case TOKEN_RIGHT_SHIFT: return "RIGHT_SHIFT";
        case TOKEN_INCREMENT: return "INCREMENT";
        case TOKEN_DECREMENT: return "DECREMENT";
        case TOKEN_PLUS_ASSIGN: return "PLUS_ASSIGN";
        case TOKEN_MINUS_ASSIGN: return "MINUS_ASSIGN";
        case TOKEN_MULTIPLY_ASSIGN: return "MULTIPLY_ASSIGN";
        case TOKEN_DIVIDE_ASSIGN: return "DIVIDE_ASSIGN";
        case TOKEN_MODULO_ASSIGN: return "MODULO_ASSIGN";
        case TOKEN_AND_ASSIGN: return "AND_ASSIGN";
        case TOKEN_OR_ASSIGN: return "OR_ASSIGN";
        case TOKEN_XOR_ASSIGN: return "XOR_ASSIGN";
        case TOKEN_LEFT_SHIFT_ASSIGN: return "LEFT_SHIFT_ASSIGN";
        case TOKEN_RIGHT_SHIFT_ASSIGN: return "RIGHT_SHIFT_ASSIGN";
        case TOKEN_ARROW: return "ARROW";
        case TOKEN_CHAR: return "CHAR";
        case TOKEN_STATIC: return "static";
        case TOKEN_EXTERN: return "extern";
        case TOKEN_LESS_EQUAL: return "LESS_EQUAL";
        case TOKEN_GREATER_EQUAL: return "GREATER_EQUAL";
        case TOKEN_NOT_EQUAL: return "NOT_EQUAL";
        case TOKEN_MODULO: return "MODULO";
        case TOKEN_BRIDGE: return "BRIDGE";
        case TOKEN_BRIDGE_RETAINED: return "BRIDGE_RETAINED";
        case TOKEN_BRIDGE_TRANSFER: return "BRIDGE_TRANSFER";
        case TOKEN_LONG: return "LONG";
        case TOKEN_SHORT: return "SHORT";
        case TOKEN_UNSIGNED: return "UNSIGNED";
        case TOKEN_SIGNED: return "SIGNED";
        case TOKEN_SIZEOF: return "SIZEOF";
        case TOKEN_SWITCH: return "switch";
        case TOKEN_CASE: return "case";
        case TOKEN_DEFAULT: return "default";
        case TOKEN_CONST: return "const";
        case TOKEN_VOLATILE: return "volatile";
        case TOKEN_ASM: return "asm";
        case TOKEN_RESTRICT: return "restrict";
        default: return "UNKNOWN";
    }
}

