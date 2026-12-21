#ifndef SAY_LEXER_H
#define SAY_LEXER_H

#include "say_common.h"
#include "say_error.h"

typedef enum {
    /* Structural */
    TOK_EOF = 0,
    TOK_NEWLINE,
    TOK_INDENT,
    TOK_DEDENT,

    /* Literals & identifiers */
    TOK_NUMBER,
    TOK_STRING,       /* uninterpolated string (single- or double-quoted) */
    TOK_STR_PART,     /* piece of an interpolated double-quoted string */
    TOK_INTERP_START, /* '{' opening an interpolation inside "..." */
    TOK_INTERP_END,   /* '}' closing an interpolation inside "..." */
    TOK_IDENT,

    /* Reserved keywords (ONLY the 23 approved words) */
    TOK_KW_SET,
    TOK_KW_KEEP,
    TOK_KW_SHOW,
    TOK_KW_IF,
    TOK_KW_OTHERWISE,
    TOK_KW_REPEAT,
    TOK_KW_WHILE,
    TOK_KW_FOR,
    TOK_KW_DEFINE,
    TOK_KW_GIVE,
    TOK_KW_TRY,
    TOK_KW_USE,
    TOK_KW_CHECK,
    TOK_KW_ADD,
    TOK_KW_REMOVE,
    TOK_KW_STOP,
    TOK_KW_SKIP,
    TOK_KW_AND,
    TOK_KW_OR,
    TOK_KW_NOT,
    TOK_KW_YES,
    TOK_KW_NO,
    TOK_KW_NOTHING,

    /* Punctuation & operators */
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_LBRACE,
    TOK_RBRACE,
    TOK_COLON,
    TOK_COMMA,
    TOK_DOT,
    TOK_DOTDOT,
    TOK_ARROW,
    TOK_PLUS,
    TOK_MINUS,
    TOK_STAR,
    TOK_SLASH,
    TOK_EQ,
    TOK_PLUSEQ,
    TOK_MINUSEQ,
    TOK_STAREQ,
    TOK_SLASHEQ,
    TOK_AMP,
    TOK_PIPE,
    TOK_CARET,
    TOK_TILDE,
    TOK_LSHIFT,
    TOK_RSHIFT
} TokenKind;

typedef struct {
    TokenKind   kind;
    const char *start; /* slice into registered SourceFile (or owned text for strings) */
    uint32_t    len;
    char       *text;  /* owned unescaped string for TOK_STRING/TOK_STR_PART, else NULL */
    uint32_t    text_len;
    double      num_val;
    SourceSpan  span;
} Token;

typedef struct {
    Token  *items;
    size_t  count;
    size_t  cap;
} TokenList;

const char *say_token_kind_name(TokenKind kind);
bool        say_lex(ErrorContext *err, uint16_t file_id, const char *src, size_t len, TokenList *out);
void        say_tokens_free(TokenList *list);

#endif /* SAY_LEXER_H */
