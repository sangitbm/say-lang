#ifndef SAY_PARSER_H
#define SAY_PARSER_H

#include "say_ast.h"
#include "say_error.h"
#include "say_lexer.h"

#define SAY_DEFAULT_MAX_PARSE_DEPTH 64

typedef struct {
    int max_depth; /* 0 uses SAY_DEFAULT_MAX_PARSE_DEPTH */
} SayParserOptions;

bool say_parse(ErrorContext *err, const TokenList *tokens, const SayParserOptions *opts, AstProgram *out);

#endif /* SAY_PARSER_H */
