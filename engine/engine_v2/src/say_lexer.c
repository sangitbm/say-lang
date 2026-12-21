#include "say_lexer.h"
#include <ctype.h>

const char *say_token_kind_name(TokenKind kind) {
    switch (kind) {
        case TOK_EOF:          return "EOF";
        case TOK_NEWLINE:      return "NEWLINE";
        case TOK_INDENT:       return "INDENT";
        case TOK_DEDENT:       return "DEDENT";
        case TOK_NUMBER:       return "NUMBER";
        case TOK_STRING:       return "STRING";
        case TOK_STR_PART:     return "STR_PART";
        case TOK_INTERP_START: return "INTERP_START";
        case TOK_INTERP_END:   return "INTERP_END";
        case TOK_IDENT:        return "IDENT";
        case TOK_KW_SET:       return "KW_SET";
        case TOK_KW_KEEP:      return "KW_KEEP";
        case TOK_KW_SHOW:      return "KW_SHOW";
        case TOK_KW_IF:        return "KW_IF";
        case TOK_KW_OTHERWISE: return "KW_OTHERWISE";
        case TOK_KW_REPEAT:    return "KW_REPEAT";
        case TOK_KW_WHILE:     return "KW_WHILE";
        case TOK_KW_FOR:       return "KW_FOR";
        case TOK_KW_DEFINE:    return "KW_DEFINE";
        case TOK_KW_GIVE:      return "KW_GIVE";
        case TOK_KW_TRY:       return "KW_TRY";
        case TOK_KW_USE:       return "KW_USE";
        case TOK_KW_CHECK:     return "KW_CHECK";
        case TOK_KW_ADD:       return "KW_ADD";
        case TOK_KW_REMOVE:    return "KW_REMOVE";
        case TOK_KW_STOP:      return "KW_STOP";
        case TOK_KW_SKIP:      return "KW_SKIP";
        case TOK_KW_AND:       return "KW_AND";
        case TOK_KW_OR:        return "KW_OR";
        case TOK_KW_NOT:       return "KW_NOT";
        case TOK_KW_YES:       return "KW_YES";
        case TOK_KW_NO:        return "KW_NO";
        case TOK_KW_NOTHING:   return "KW_NOTHING";
        case TOK_LPAREN:       return "LPAREN";
        case TOK_RPAREN:       return "RPAREN";
        case TOK_LBRACKET:     return "LBRACKET";
        case TOK_RBRACKET:     return "RBRACKET";
        case TOK_LBRACE:       return "LBRACE";
        case TOK_RBRACE:       return "RBRACE";
        case TOK_COLON:        return "COLON";
        case TOK_COMMA:        return "COMMA";
        case TOK_DOT:          return "DOT";
        case TOK_DOTDOT:       return "DOTDOT";
        case TOK_ARROW:        return "ARROW";
        case TOK_PLUS:         return "PLUS";
        case TOK_MINUS:        return "MINUS";
        case TOK_STAR:         return "STAR";
        case TOK_SLASH:        return "SLASH";
        case TOK_EQ:           return "EQ";
        case TOK_PLUSEQ:       return "PLUSEQ";
        case TOK_MINUSEQ:      return "MINUSEQ";
        case TOK_STAREQ:       return "STAREQ";
        case TOK_SLASHEQ:      return "SLASHEQ";
        case TOK_AMP:          return "AMP";
        case TOK_PIPE:         return "PIPE";
        case TOK_CARET:        return "CARET";
        case TOK_TILDE:        return "TILDE";
        case TOK_LSHIFT:       return "LSHIFT";
        case TOK_RSHIFT:       return "RSHIFT";
    }
    return "UNKNOWN";
}

void say_tokens_free(TokenList *list) {
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i].text);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static void push_token(TokenList *out, Token tok) {
    if (out->count == out->cap) {
        size_t new_cap = out->cap ? out->cap * 2 : 64;
        out->items = (Token *)say_xrealloc(out->items, new_cap * sizeof(Token));
        out->cap = new_cap;
    }
    out->items[out->count++] = tok;
}

/* Trojan Source defense: reject bidirectional and invisible Unicode format controls */
static bool check_trojan_source(ErrorContext *err, uint16_t file_id, const char *src, size_t len) {
    uint32_t line = 1;
    uint32_t col = 1;
    size_t i = 0;
    /* Allow standard UTF-8 BOM at byte 0 only */
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        i = 3;
    }
    while (i < len) {
        unsigned char b0 = (unsigned char)src[i];
        if (b0 == '\n') {
            line++;
            col = 1;
            i++;
            continue;
        }
        if (b0 < 0x80) {
            i++;
            col++;
            continue;
        }
        /* Decode 2- or 3-byte UTF-8 sequences to check code points */
        uint32_t cp = 0;
        size_t adv = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < len) {
            unsigned char b1 = (unsigned char)src[i + 1];
            if ((b1 & 0xC0) == 0x80) {
                cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
                adv = 2;
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < len) {
            unsigned char b1 = (unsigned char)src[i + 1];
            unsigned char b2 = (unsigned char)src[i + 2];
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                cp = ((uint32_t)(b0 & 0x0F) << 12) | ((uint32_t)(b1 & 0x3F) << 6) | (uint32_t)(b2 & 0x3F);
                adv = 3;
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < len) {
            unsigned char b1 = (unsigned char)src[i + 1];
            unsigned char b2 = (unsigned char)src[i + 2];
            unsigned char b3 = (unsigned char)src[i + 3];
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
                cp = ((uint32_t)(b0 & 0x07) << 18) | ((uint32_t)(b1 & 0x3F) << 12) |
                     ((uint32_t)(b2 & 0x3F) << 6) | (uint32_t)(b3 & 0x3F);
                adv = 4;
            }
        }

        bool forbidden =
            (cp >= 0x202A && cp <= 0x202E) || /* LRE, RLE, PDF, LRO, RLO */
            (cp >= 0x2066 && cp <= 0x2069) || /* LRI, RLI, FSI, PDI */
            (cp == 0x200E || cp == 0x200F) || /* LRM, RLM */
            (cp == 0x061C)                 || /* ALM */
            (cp >= 0x200B && cp <= 0x200D) || /* ZWSP, ZWNJ, ZWJ */
            (cp == 0xFEFF);                   /* Mid-file BOM / ZWNBSP */

        if (forbidden) {
            char msg[128];
            snprintf(msg, sizeof(msg),
                     "Disallowed bidirectional or invisible Unicode character (U+%04X) in source.",
                     cp);
            SourceSpan sp = { file_id, line, col, (uint32_t)adv };
            say_err_report(err, sp, msg, "Remove hidden Unicode control characters (Trojan Source protection).");
            return false;
        }
        i += adv;
        col += (uint32_t)adv;
    }
    return true;
}

typedef struct {
    const char *word;
    TokenKind   kind;
} KwEntry;

/* Strictly ONLY the 23 approved reserved keywords */
static const KwEntry kKeywords[] = {
    { "set",       TOK_KW_SET },
    { "keep",      TOK_KW_KEEP },
    { "show",      TOK_KW_SHOW },
    { "if",        TOK_KW_IF },
    { "otherwise", TOK_KW_OTHERWISE },
    { "repeat",    TOK_KW_REPEAT },
    { "while",     TOK_KW_WHILE },
    { "for",       TOK_KW_FOR },
    { "define",    TOK_KW_DEFINE },
    { "give",      TOK_KW_GIVE },
    { "try",       TOK_KW_TRY },
    { "use",       TOK_KW_USE },
    { "check",     TOK_KW_CHECK },
    { "add",       TOK_KW_ADD },
    { "remove",    TOK_KW_REMOVE },
    { "stop",      TOK_KW_STOP },
    { "skip",      TOK_KW_SKIP },
    { "and",       TOK_KW_AND },
    { "or",        TOK_KW_OR },
    { "not",       TOK_KW_NOT },
    { "yes",       TOK_KW_YES },
    { "no",        TOK_KW_NO },
    { "nothing",   TOK_KW_NOTHING },
    { NULL,        TOK_IDENT }
};

static TokenKind classify_ident(const char *s, size_t len) {
    for (size_t i = 0; kKeywords[i].word != NULL; i++) {
        if (strlen(kKeywords[i].word) == len && memcmp(s, kKeywords[i].word, len) == 0) {
            return kKeywords[i].kind;
        }
    }
    return TOK_IDENT;
}

typedef struct {
    ErrorContext *err;
    uint16_t      file_id;
    const char   *src;
    size_t        len;
    size_t        pos;
    uint32_t      line;
    uint32_t      col;
    int           group_depth; /* (), [], {} nesting suppresses INDENT/DEDENT/NEWLINE */
    bool          at_line_start;
    int          *indents;
    size_t        indent_count;
    size_t        indent_cap;
    TokenList    *out;
} Lexer;

static void lex_push_indent(Lexer *L, int val) {
    if (L->indent_count == L->indent_cap) {
        size_t nc = L->indent_cap ? L->indent_cap * 2 : 16;
        L->indents = (int *)say_xrealloc(L->indents, nc * sizeof(int));
        L->indent_cap = nc;
    }
    L->indents[L->indent_count++] = val;
}

static char lex_peek(const Lexer *L) {
    return (L->pos < L->len) ? L->src[L->pos] : '\0';
}

static char lex_peek_next(const Lexer *L) {
    return (L->pos + 1 < L->len) ? L->src[L->pos + 1] : '\0';
}

static char lex_advance(Lexer *L) {
    if (L->pos >= L->len) return '\0';
    char c = L->src[L->pos++];
    if (c == '\n') {
        L->line++;
        L->col = 1;
    } else {
        L->col++;
    }
    return c;
}

static void emit_simple(Lexer *L, TokenKind kind, const char *start, uint32_t len, uint32_t line, uint32_t col) {
    Token t;
    memset(&t, 0, sizeof(t));
    t.kind = kind;
    t.start = start;
    t.len = len;
    t.span.file_id = L->file_id;
    t.span.line = line;
    t.span.col = col;
    t.span.len = len ? len : 1;
    push_token(L->out, t);
}

static void emit_str_tok(Lexer *L, TokenKind kind, const char *start, uint32_t raw_len,
                         const StrBuf *sb, uint32_t line, uint32_t col) {
    Token t;
    memset(&t, 0, sizeof(t));
    t.kind = kind;
    t.start = start;
    t.len = raw_len;
    t.text = (char *)say_xmalloc(sb->len + 1);
    if (sb->len > 0) memcpy(t.text, sb->data, sb->len);
    t.text[sb->len] = '\0';
    t.text_len = (uint32_t)sb->len;
    t.span.file_id = L->file_id;
    t.span.line = line;
    t.span.col = col;
    t.span.len = raw_len ? raw_len : 1;
    push_token(L->out, t);
}

static bool lex_one_token(Lexer *L, bool in_interp);

static bool lex_string(Lexer *L, char quote) {
    uint32_t start_line = L->line;
    uint32_t start_col = L->col;
    const char *raw_start = L->src + L->pos;
    lex_advance(L); /* consume opening quote */

    StrBuf sb;
    sb_init(&sb);
    bool has_interp = false;
    uint32_t part_line = L->line;
    uint32_t part_col = L->col;
    const char *part_start = L->src + L->pos;

    while (L->pos < L->len) {
        char c = lex_peek(L);
        if (c == '\n') {
            sb_free(&sb);
            SourceSpan sp = { L->file_id, start_line, start_col, 1 };
            say_err_report(L->err, sp, "Unterminated string literal.", "Close the string with a matching quote.");
            return false;
        }
        if (c == quote) {
            lex_advance(L);
            uint32_t rlen = (uint32_t)((L->src + L->pos) - (has_interp ? part_start : raw_start));
            emit_str_tok(L, has_interp ? TOK_STR_PART : TOK_STRING,
                         has_interp ? part_start : raw_start,
                         rlen, &sb,
                         has_interp ? part_line : start_line,
                         has_interp ? part_col : start_col);
            sb_free(&sb);
            return true;
        }
        if (quote == '"' && c == '\\' && L->pos + 1 < L->len) {
            char nxt = lex_peek_next(L);
            if (nxt == '"') {
                lex_advance(L);
                lex_advance(L);
                sb_append_c(&sb, '"');
                continue;
            }
            /* Preserve other escapes like \d+ for regex compatibility */
            sb_append_c(&sb, lex_advance(L));
            if (L->pos < L->len && lex_peek(L) != '\n') {
                sb_append_c(&sb, lex_advance(L));
            }
            continue;
        }
        if (quote == '\'' && c == '\\' && L->pos + 1 < L->len && lex_peek_next(L) == '\'') {
            lex_advance(L);
            lex_advance(L);
            sb_append_c(&sb, '\'');
            continue;
        }
        if (quote == '"' && c == '{') {
            /* Emit text accumulated before '{' */
            has_interp = true;
            uint32_t plen = (uint32_t)((L->src + L->pos) - part_start);
            emit_str_tok(L, TOK_STR_PART, part_start, plen, &sb, part_line, part_col);
            sb.len = 0;
            if (sb.data) sb.data[0] = '\0';

            uint32_t il = L->line, ic = L->col;
            const char *is = L->src + L->pos;
            lex_advance(L); /* consume '{' */
            emit_simple(L, TOK_INTERP_START, is, 1, il, ic);

            /* Scan inner expression tokens until matching '}' */
            int brace_depth = 0;
            int saved_group = L->group_depth;
            L->group_depth++;
            while (L->pos < L->len) {
                while (L->pos < L->len && (lex_peek(L) == ' ' || lex_peek(L) == '\t' || lex_peek(L) == '\r')) {
                    lex_advance(L);
                }
                if (L->pos >= L->len || lex_peek(L) == '\n') {
                    L->group_depth = saved_group;
                    sb_free(&sb);
                    SourceSpan sp = { L->file_id, il, ic, 1 };
                    say_err_report(L->err, sp, "Unclosed '{' in string interpolation.", "Add a matching '}' before the end of the string.");
                    return false;
                }
                if (lex_peek(L) == '}' && brace_depth == 0) {
                    uint32_t el = L->line, ec = L->col;
                    const char *es = L->src + L->pos;
                    lex_advance(L);
                    emit_simple(L, TOK_INTERP_END, es, 1, el, ec);
                    break;
                }
                if (lex_peek(L) == '{') brace_depth++;
                else if (lex_peek(L) == '}') brace_depth--;
                if (!lex_one_token(L, true)) {
                    L->group_depth = saved_group;
                    sb_free(&sb);
                    return false;
                }
            }
            L->group_depth = saved_group;
            part_line = L->line;
            part_col = L->col;
            part_start = L->src + L->pos;
            continue;
        }
        sb_append_c(&sb, lex_advance(L));
    }

    sb_free(&sb);
    SourceSpan sp = { L->file_id, start_line, start_col, 1 };
    say_err_report(L->err, sp, "Unterminated string literal.", "Close the string with a matching quote.");
    return false;
}

static bool lex_one_token(Lexer *L, bool in_interp) {
    char c = lex_peek(L);
    uint32_t line = L->line;
    uint32_t col = L->col;
    const char *start = L->src + L->pos;

    if (c == '"' || c == '\'') {
        return lex_string(L, c);
    }

    if (isdigit((unsigned char)c)) {
        while (isdigit((unsigned char)lex_peek(L))) lex_advance(L);
        if (lex_peek(L) == '.' && isdigit((unsigned char)lex_peek_next(L))) {
            lex_advance(L);
            while (isdigit((unsigned char)lex_peek(L))) lex_advance(L);
        }
        uint32_t nlen = (uint32_t)((L->src + L->pos) - start);
        char nbuf[64];
        size_t copy_len = nlen < sizeof(nbuf) - 1 ? nlen : sizeof(nbuf) - 1;
        memcpy(nbuf, start, copy_len);
        nbuf[copy_len] = '\0';
        Token t;
        memset(&t, 0, sizeof(t));
        t.kind = TOK_NUMBER;
        t.start = start;
        t.len = nlen;
        t.num_val = strtod(nbuf, NULL);
        t.span.file_id = L->file_id;
        t.span.line = line;
        t.span.col = col;
        t.span.len = nlen;
        push_token(L->out, t);
        return true;
    }

    if (isalpha((unsigned char)c) || c == '_') {
        while (isalnum((unsigned char)lex_peek(L)) || lex_peek(L) == '_') lex_advance(L);
        uint32_t ilen = (uint32_t)((L->src + L->pos) - start);
        TokenKind kw = classify_ident(start, ilen);
        emit_simple(L, kw, start, ilen, line, col);
        return true;
    }

    lex_advance(L);
    switch (c) {
        case '(': L->group_depth++; emit_simple(L, TOK_LPAREN, start, 1, line, col); return true;
        case ')': if (L->group_depth > 0) L->group_depth--; emit_simple(L, TOK_RPAREN, start, 1, line, col); return true;
        case '[': L->group_depth++; emit_simple(L, TOK_LBRACKET, start, 1, line, col); return true;
        case ']': if (L->group_depth > 0) L->group_depth--; emit_simple(L, TOK_RBRACKET, start, 1, line, col); return true;
        case '{': L->group_depth++; emit_simple(L, TOK_LBRACE, start, 1, line, col); return true;
        case '}': if (!in_interp && L->group_depth > 0) L->group_depth--; emit_simple(L, TOK_RBRACE, start, 1, line, col); return true;
        case ':': emit_simple(L, TOK_COLON, start, 1, line, col); return true;
        case ',': emit_simple(L, TOK_COMMA, start, 1, line, col); return true;
        case '~': emit_simple(L, TOK_TILDE, start, 1, line, col); return true;
        case '&': emit_simple(L, TOK_AMP, start, 1, line, col); return true;
        case '|': emit_simple(L, TOK_PIPE, start, 1, line, col); return true;
        case '^': emit_simple(L, TOK_CARET, start, 1, line, col); return true;
        case '=': emit_simple(L, TOK_EQ, start, 1, line, col); return true;
        case '.':
            if (lex_peek(L) == '.') { lex_advance(L); emit_simple(L, TOK_DOTDOT, start, 2, line, col); }
            else { emit_simple(L, TOK_DOT, start, 1, line, col); }
            return true;
        case '+':
            if (lex_peek(L) == '=') { lex_advance(L); emit_simple(L, TOK_PLUSEQ, start, 2, line, col); }
            else { emit_simple(L, TOK_PLUS, start, 1, line, col); }
            return true;
        case '-':
            if (lex_peek(L) == '>') { lex_advance(L); emit_simple(L, TOK_ARROW, start, 2, line, col); }
            else if (lex_peek(L) == '=') { lex_advance(L); emit_simple(L, TOK_MINUSEQ, start, 2, line, col); }
            else { emit_simple(L, TOK_MINUS, start, 1, line, col); }
            return true;
        case '*':
            if (lex_peek(L) == '=') { lex_advance(L); emit_simple(L, TOK_STAREQ, start, 2, line, col); }
            else { emit_simple(L, TOK_STAR, start, 1, line, col); }
            return true;
        case '/':
            if (lex_peek(L) == '=') { lex_advance(L); emit_simple(L, TOK_SLASHEQ, start, 2, line, col); }
            else { emit_simple(L, TOK_SLASH, start, 1, line, col); }
            return true;
        case '<':
            if (lex_peek(L) == '<') { lex_advance(L); emit_simple(L, TOK_LSHIFT, start, 2, line, col); return true; }
            break;
        case '>':
            if (lex_peek(L) == '>') { lex_advance(L); emit_simple(L, TOK_RSHIFT, start, 2, line, col); return true; }
            break;
        default:
            break;
    }

    char msg[96];
    if (isprint((unsigned char)c)) {
        snprintf(msg, sizeof(msg), "Unexpected character '%c'.", c);
    } else {
        snprintf(msg, sizeof(msg), "Unexpected byte 0x%02X.", (unsigned char)c);
    }
    SourceSpan sp = { L->file_id, line, col, 1 };
    say_err_report(L->err, sp, msg, "Check for typos or unsupported symbols.");
    return false;
}

bool say_lex(ErrorContext *err, uint16_t file_id, const char *src, size_t len, TokenList *out) {
    memset(out, 0, sizeof(*out));
    if (!check_trojan_source(err, file_id, src, len)) {
        return false;
    }

    Lexer L;
    memset(&L, 0, sizeof(L));
    L.err = err;
    L.file_id = file_id;
    L.src = src;
    L.len = len;
    L.line = 1;
    L.col = 1;
    L.at_line_start = true;
    L.out = out;
    lex_push_indent(&L, 0);

    /* Skip leading UTF-8 BOM if present */
    if (len >= 3 && (unsigned char)src[0] == 0xEF && (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        L.pos = 3;
    }

    bool ok = true;
    while (L.pos < L.len && ok) {
        if (L.at_line_start && L.group_depth == 0) {
            int indent = 0;
            size_t scan = L.pos;
            while (scan < L.len && (src[scan] == ' ' || src[scan] == '\t' || src[scan] == '\r')) {
                if (src[scan] == ' ') indent += 1;
                else if (src[scan] == '\t') indent += 4;
                scan++;
            }
            /* Skip blank lines and comment-only lines without emitting INDENT/DEDENT */
            if (scan >= L.len || src[scan] == '\n' || src[scan] == '#') {
                while (L.pos < L.len && lex_peek(&L) != '\n') lex_advance(&L);
                if (L.pos < L.len && lex_peek(&L) == '\n') lex_advance(&L);
                continue;
            }
            /* Consume leading indentation */
            while (L.pos < scan) lex_advance(&L);
            L.at_line_start = false;

            int top = L.indents[L.indent_count - 1];
            if (indent > top) {
                lex_push_indent(&L, indent);
                emit_simple(&L, TOK_INDENT, L.src + L.pos, 0, L.line, L.col);
            } else if (indent < top) {
                while (L.indent_count > 1 && L.indents[L.indent_count - 1] > indent) {
                    L.indent_count--;
                    emit_simple(&L, TOK_DEDENT, L.src + L.pos, 0, L.line, L.col);
                }
                if (L.indents[L.indent_count - 1] != indent) {
                    SourceSpan sp = { L.file_id, L.line, 1, (uint32_t)(indent ? indent : 1) };
                    say_err_report(L.err, sp, "Inconsistent indentation.", "Align blocks using 4 spaces per level.");
                    ok = false;
                    break;
                }
            }
            continue;
        }

        char c = lex_peek(&L);
        if (c == ' ' || c == '\t' || c == '\r') {
            lex_advance(&L);
            continue;
        }
        if (c == '#') {
            while (L.pos < L.len && lex_peek(&L) != '\n') lex_advance(&L);
            continue;
        }
        if (c == '\n') {
            uint32_t nl = L.line, nc = L.col;
            const char *ns = L.src + L.pos;
            lex_advance(&L);
            if (L.group_depth == 0) {
                if (out->count > 0 && out->items[out->count - 1].kind != TOK_NEWLINE &&
                    out->items[out->count - 1].kind != TOK_INDENT &&
                    out->items[out->count - 1].kind != TOK_DEDENT) {
                    emit_simple(&L, TOK_NEWLINE, ns, 1, nl, nc);
                }
                L.at_line_start = true;
            }
            continue;
        }

        ok = lex_one_token(&L, false);
    }

    if (ok) {
        if (out->count > 0 && out->items[out->count - 1].kind != TOK_NEWLINE &&
            out->items[out->count - 1].kind != TOK_DEDENT) {
            emit_simple(&L, TOK_NEWLINE, L.src + L.pos, 0, L.line, L.col);
        }
        while (L.indent_count > 1) {
            L.indent_count--;
            emit_simple(&L, TOK_DEDENT, L.src + L.pos, 0, L.line, L.col);
        }
        emit_simple(&L, TOK_EOF, L.src + L.pos, 0, L.line, L.col);
    }

    free(L.indents);
    if (!ok) say_tokens_free(out);
    return ok;
}
