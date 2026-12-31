#ifndef CODEGEN_H
#define CODEGEN_H

#include "types.h"
#include <stdio.h>
#include <stdbool.h>

// Code generator lifecycle functions
CodeGenerator *codegen_create(const char *output_filename, KccTarget target);
void codegen_destroy(CodeGenerator *codegen);

// Main code generation functions
bool codegen_generate(CodeGenerator *codegen, ASTNode *ast);
void codegen_emit(CodeGenerator *codegen, const char *format, ...);
char *codegen_new_label(CodeGenerator *codegen);
char *codegen_new_temp(CodeGenerator *codegen);

// The machine kcc itself was built for, used when no target is given
KccTarget codegen_host_target(void);

// Decodes the escapes in a string literal; returns the decoded length
bool codegen_char_is_unsigned(KccTarget target);
bool codegen_const_value(ASTNode *node, bool char_unsigned, long *value, DataType *type);
int codegen_decode_string(const char *text, char *out);

// Array code generation functions
void codegen_array_declaration(CodeGenerator *codegen, ASTNode *node);
void codegen_array_access(CodeGenerator *codegen, ASTNode *node);
void codegen_array_literal(CodeGenerator *codegen, ASTNode *node);
void codegen_address_of(CodeGenerator *codegen, ASTNode *node);
void codegen_pointer_dereference(CodeGenerator *codegen, ASTNode *node);
void codegen_generate_array_runtime_includes(CodeGenerator *codegen);
void codegen_generate_with_arrays(CodeGenerator *codegen, ASTNode *ast);

// Add these to codegen.h (before any existing declarations)
void codegen_generate_type_declaration(CodeGenerator* codegen, DataType type);
void codegen_function_pointer(CodeGenerator* codegen, ASTNode* node);
void codegen_sizeof_expr(CodeGenerator* codegen, ASTNode* node);
void codegen_cast_expr(CodeGenerator* codegen, ASTNode* node);
void codegen_char_literal(CodeGenerator* codegen, ASTNode* node);
void codegen_float_literal(CodeGenerator* codegen, ASTNode* node);
void codegen_double_literal(CodeGenerator* codegen, ASTNode* node);
void codegen_long_literal(CodeGenerator* codegen, ASTNode* node);
void codegen_ulong_literal(CodeGenerator* codegen, ASTNode* node);


#endif // CODEGEN_H