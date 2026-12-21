#include "say_parser.h"

typedef struct {
    ErrorContext    *err;
    const TokenList *tokens;
    size_t           pos;
    int              depth;
    int              max_depth;
    SayArena        *arena;
} Parser;

/* Dynamic temporary pointer array (freed after copying into arena) */
typedef struct {
    void **items;
    size_t count;
    size_t cap;
} PtrVec;

static void pv_push(PtrVec *v, void *p) {
    if (v->count == v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 8;
        v->items = (void **)say_xrealloc(v->items, nc * sizeof(void *));
        v->cap = nc;
    }
    v->items[v->count++] = p;
}

static void pv_free(PtrVec *v) {
    free(v->items);
    v->items = NULL;
    v->count = 0;
    v->cap = 0;
}

static Expr **pv_to_exprs(SayArena *a, PtrVec *v) {
    if (v->count == 0) { pv_free(v); return NULL; }
    Expr **arr = (Expr **)say_arena_alloc(a, v->count * sizeof(Expr *));
    memcpy(arr, v->items, v->count * sizeof(Expr *));
    pv_free(v);
    return arr;
}

static Stmt **pv_to_stmts(SayArena *a, PtrVec *v) {
    if (v->count == 0) { pv_free(v); return NULL; }
    Stmt **arr = (Stmt **)say_arena_alloc(a, v->count * sizeof(Stmt *));
    memcpy(arr, v->items, v->count * sizeof(Stmt *));
    pv_free(v);
    return arr;
}

static const Token *p_peek(const Parser *P) {
    if (P->pos >= P->tokens->count) return &P->tokens->items[P->tokens->count - 1];
    return &P->tokens->items[P->pos];
}

static const Token *p_peek_at(const Parser *P, size_t offset) {
    size_t idx = P->pos + offset;
    if (idx >= P->tokens->count) return &P->tokens->items[P->tokens->count - 1];
    return &P->tokens->items[idx];
}

static const Token *p_prev(const Parser *P) {
    if (P->pos == 0) return &P->tokens->items[0];
    return &P->tokens->items[P->pos - 1];
}

static bool p_at_end(const Parser *P) {
    return p_peek(P)->kind == TOK_EOF;
}

static bool p_check(const Parser *P, TokenKind kind) {
    return p_peek(P)->kind == kind;
}

static const Token *p_advance(Parser *P) {
    const Token *t = p_peek(P);
    if (t->kind != TOK_EOF) P->pos++;
    return t;
}

static bool p_match(Parser *P, TokenKind kind) {
    if (p_check(P, kind)) { p_advance(P); return true; }
    return false;
}

/* Contextual identifier matching — keeps non-reserved words usable as variable names */
static bool tok_is_word(const Token *t, const char *word) {
    if (t->kind != TOK_IDENT || !t->start) return false;
    size_t wl = strlen(word);
    return t->len == wl && memcmp(t->start, word, wl) == 0;
}

static bool p_check_word(const Parser *P, const char *word) {
    return tok_is_word(p_peek(P), word);
}

static bool p_check_word_at(const Parser *P, size_t offset, const char *word) {
    return tok_is_word(p_peek_at(P, offset), word);
}

static bool p_match_word(Parser *P, const char *word) {
    if (p_check_word(P, word)) { p_advance(P); return true; }
    return false;
}

static bool p_check_words2(const Parser *P, const char *w1, const char *w2) {
    return p_check_word_at(P, 0, w1) && p_check_word_at(P, 1, w2);
}

static bool p_check_words3(const Parser *P, const char *w1, const char *w2, const char *w3) {
    return p_check_word_at(P, 0, w1) && p_check_word_at(P, 1, w2) && p_check_word_at(P, 2, w3);
}

static bool p_enter(Parser *P, SourceSpan span) {
    P->depth++;
    if (P->depth > P->max_depth) {
        say_err_report(P->err, span, "Nesting depth limit exceeded.",
                       "Break deeply nested expressions or blocks into smaller tasks.");
        return false;
    }
    return true;
}

static void p_leave(Parser *P) {
    if (P->depth > 0) P->depth--;
}

static Expr *new_expr(Parser *P, ExprKind kind, SourceSpan span) {
    Expr *e = (Expr *)say_arena_alloc(P->arena, sizeof(Expr));
    e->kind = kind;
    e->span = span;
    return e;
}

static Stmt *new_stmt(Parser *P, StmtKind kind, SourceSpan span) {
    Stmt *s = (Stmt *)say_arena_alloc(P->arena, sizeof(Stmt));
    s->kind = kind;
    s->span = span;
    return s;
}

static bool p_expect(Parser *P, TokenKind kind, const char *msg, const char *hint) {
    if (p_check(P, kind)) { p_advance(P); return true; }
    say_err_report(P->err, p_peek(P)->span, msg, hint);
    return false;
}

static bool p_expect_eol(Parser *P) {
    if (p_check(P, TOK_NEWLINE)) { p_advance(P); return true; }
    if (p_at_end(P) || p_check(P, TOK_DEDENT)) return true;
    say_err_report(P->err, p_peek(P)->span, "Expected end of line.", "Remove unexpected extra tokens at the end of the statement.");
    return false;
}

static Expr *parse_expr(Parser *P);
static Expr *parse_prec(Parser *P, int min_bp);
static Stmt *parse_stmt(Parser *P);
static Stmt **parse_suite(Parser *P, size_t *out_count);

static bool is_stmt_end(const Parser *P) {
    TokenKind k = p_peek(P)->kind;
    return k == TOK_NEWLINE || k == TOK_EOF || k == TOK_DEDENT || k == TOK_INTERP_END ||
           k == TOK_RPAREN || k == TOK_RBRACKET || k == TOK_RBRACE || k == TOK_COMMA || k == TOK_COLON;
}

/* Parse a single-word or contextual identifier name (allows non-reserved keywords) */
static const Token *expect_name(Parser *P, const char *msg, const char *hint) {
    const Token *t = p_peek(P);
    if (t->kind == TOK_IDENT) {
        return p_advance(P);
    }
    say_err_report(P->err, t->span, msg, hint);
    return NULL;
}

static Expr *make_builtin(Parser *P, SourceSpan span, const char *name, Expr **args, size_t argc) {
    Expr *e = new_expr(P, EXPR_BUILTIN, span);
    e->as.builtin.name = name;
    e->as.builtin.args = args;
    e->as.builtin.arg_count = argc;
    return e;
}

static Expr *make_builtin_1(Parser *P, SourceSpan span, const char *name, Expr *a) {
    Expr **arr = (Expr **)say_arena_alloc(P->arena, sizeof(Expr *));
    arr[0] = a;
    return make_builtin(P, span, name, arr, 1);
}

static Expr *make_builtin_2(Parser *P, SourceSpan span, const char *name, Expr *a, Expr *b) {
    Expr **arr = (Expr **)say_arena_alloc(P->arena, 2 * sizeof(Expr *));
    arr[0] = a;
    arr[1] = b;
    return make_builtin(P, span, name, arr, 2);
}

static Expr *make_builtin_3(Parser *P, SourceSpan span, const char *name, Expr *a, Expr *b, Expr *c) {
    Expr **arr = (Expr **)say_arena_alloc(P->arena, 3 * sizeof(Expr *));
    arr[0] = a;
    arr[1] = b;
    arr[2] = c;
    return make_builtin(P, span, name, arr, 3);
}

/* Parse argument list after '(' already consumed */
static Expr **parse_arg_list(Parser *P, size_t *out_count) {
    PtrVec args = {0};
    if (!p_check(P, TOK_RPAREN)) {
        do {
            Expr *a = parse_expr(P);
            if (!a) { pv_free(&args); return NULL; }
            pv_push(&args, a);
        } while (p_match(P, TOK_COMMA));
    }
    if (!p_expect(P, TOK_RPAREN, "Expected ')' after arguments.", "Close the argument list with ')'.")) {
        pv_free(&args);
        return NULL;
    }
    *out_count = args.count;
    return pv_to_exprs(P->arena, &args);
}

/* Parse prefix/primary expressions including Say prefix stdlib ops */
static Expr *parse_primary(Parser *P) {
    const Token *t = p_peek(P);
    if (!p_enter(P, t->span)) return NULL;

    Expr *res = NULL;

    /* Literals */
    if (t->kind == TOK_KW_NOTHING) {
        p_advance(P);
        res = new_expr(P, EXPR_NOTHING, t->span);
    } else if (t->kind == TOK_KW_YES) {
        p_advance(P);
        res = new_expr(P, EXPR_BOOL, t->span);
        res->as.bool_val = true;
    } else if (t->kind == TOK_KW_NO) {
        p_advance(P);
        res = new_expr(P, EXPR_BOOL, t->span);
        res->as.bool_val = false;
    } else if (t->kind == TOK_NUMBER) {
        p_advance(P);
        res = new_expr(P, EXPR_NUMBER, t->span);
        res->as.num_val = t->num_val;
    } else if (t->kind == TOK_STRING) {
        p_advance(P);
        res = new_expr(P, EXPR_STRING, t->span);
        res->as.str.chars = say_arena_strdup_n(P->arena, t->text ? t->text : "", t->text_len);
        res->as.str.len = t->text_len;
    } else if (t->kind == TOK_STR_PART) {
        PtrVec parts = {0};
        while (p_check(P, TOK_STR_PART) || p_check(P, TOK_INTERP_START)) {
            if (p_check(P, TOK_STR_PART)) {
                const Token *sp = p_advance(P);
                Expr *lit = new_expr(P, EXPR_STRING, sp->span);
                lit->as.str.chars = say_arena_strdup_n(P->arena, sp->text ? sp->text : "", sp->text_len);
                lit->as.str.len = sp->text_len;
                pv_push(&parts, lit);
            } else {
                p_advance(P); /* TOK_INTERP_START */
                Expr *inner = parse_expr(P);
                if (!inner) { pv_free(&parts); p_leave(P); return NULL; }
                if (!p_expect(P, TOK_INTERP_END, "Expected '}' to close string interpolation.", "Close '{expr}' with '}'.")) {
                    pv_free(&parts); p_leave(P); return NULL;
                }
                pv_push(&parts, inner);
            }
        }
        res = new_expr(P, EXPR_INTERP, t->span);
        res->as.interp.count = parts.count;
        res->as.interp.parts = pv_to_exprs(P->arena, &parts);
    } else if (t->kind == TOK_LPAREN) {
        p_advance(P);
        res = parse_expr(P);
        if (!res || !p_expect(P, TOK_RPAREN, "Expected ')' after expression.", "Add a matching closing parenthesis.")) {
            p_leave(P);
            return NULL;
        }
    } else if (t->kind == TOK_LBRACKET) {
        p_advance(P);
        PtrVec items = {0};
        if (!p_check(P, TOK_RBRACKET)) {
            do {
                if (p_check(P, TOK_RBRACKET)) break;
                Expr *item = parse_expr(P);
                if (!item) { pv_free(&items); p_leave(P); return NULL; }
                pv_push(&items, item);
            } while (p_match(P, TOK_COMMA));
        }
        if (!p_expect(P, TOK_RBRACKET, "Expected ']' to close list literal.", "Close the list with ']'.")) {
            pv_free(&items); p_leave(P); return NULL;
        }
        res = new_expr(P, EXPR_LIST, t->span);
        res->as.list.count = items.count;
        res->as.list.items = pv_to_exprs(P->arena, &items);
    } else if (t->kind == TOK_LBRACE) {
        p_advance(P);
        PtrVec keys = {0};
        PtrVec vals = {0};
        if (!p_check(P, TOK_RBRACE)) {
            do {
                if (p_check(P, TOK_RBRACE)) break;
                const Token *kt = p_peek(P);
                Expr *key_expr = NULL;
                if (kt->kind == TOK_STRING) {
                    p_advance(P);
                    key_expr = new_expr(P, EXPR_STRING, kt->span);
                    key_expr->as.str.chars = say_arena_strdup_n(P->arena, kt->text ? kt->text : "", kt->text_len);
                    key_expr->as.str.len = kt->text_len;
                } else if (kt->kind == TOK_IDENT) {
                    p_advance(P);
                    key_expr = new_expr(P, EXPR_STRING, kt->span);
                    key_expr->as.str.chars = say_arena_strdup_n(P->arena, kt->start, kt->len);
                    key_expr->as.str.len = kt->len;
                } else {
                    say_err_report(P->err, kt->span, "Expected map key name or string.", "Write map entries like { name: \"Say\" }.");
                    pv_free(&keys); pv_free(&vals); p_leave(P); return NULL;
                }
                if (!p_expect(P, TOK_COLON, "Expected ':' after map key.", "Separate key and value with ':'.")) {
                    pv_free(&keys); pv_free(&vals); p_leave(P); return NULL;
                }
                Expr *val_expr = parse_expr(P);
                if (!val_expr) { pv_free(&keys); pv_free(&vals); p_leave(P); return NULL; }
                pv_push(&keys, key_expr);
                pv_push(&vals, val_expr);
            } while (p_match(P, TOK_COMMA));
        }
        if (!p_expect(P, TOK_RBRACE, "Expected '}' to close map literal.", "Close the map with '}'.")) {
            pv_free(&keys); pv_free(&vals); p_leave(P); return NULL;
        }
        res = new_expr(P, EXPR_MAP, t->span);
        res->as.map.count = keys.count;
        if (keys.count > 0) {
            AstMapEntry *entries = (AstMapEntry *)say_arena_alloc(P->arena, keys.count * sizeof(AstMapEntry));
            for (size_t i = 0; i < keys.count; i++) {
                entries[i].key = (Expr *)keys.items[i];
                entries[i].value = (Expr *)vals.items[i];
                entries[i].span = entries[i].key->span;
            }
            res->as.map.entries = entries;
        }
        pv_free(&keys);
        pv_free(&vals);
    }
    /* Unary prefix operators */
    else if (t->kind == TOK_MINUS) {
        p_advance(P);
        Expr *right = parse_prec(P, 80);
        if (!right) { p_leave(P); return NULL; }
        res = new_expr(P, EXPR_UNARY, t->span);
        res->as.unary.op = "-";
        res->as.unary.right = right;
    } else if (t->kind == TOK_TILDE) {
        p_advance(P);
        Expr *right = parse_prec(P, 80);
        if (!right) { p_leave(P); return NULL; }
        res = new_expr(P, EXPR_UNARY, t->span);
        res->as.unary.op = "~";
        res->as.unary.right = right;
    } else if (t->kind == TOK_KW_NOT) {
        p_advance(P);
        Expr *right = parse_prec(P, 20);
        if (!right) { p_leave(P); return NULL; }
        res = new_expr(P, EXPR_UNARY, t->span);
        res->as.unary.op = "not";
        res->as.unary.right = right;
    } else if (p_check_word_at(P, 0, "bit") && p_peek_at(P, 1)->kind == TOK_KW_NOT) {
        p_advance(P); p_advance(P);
        Expr *right = parse_prec(P, 80);
        if (!right) { p_leave(P); return NULL; }
        res = new_expr(P, EXPR_UNARY, t->span);
        res->as.unary.op = "bit not";
        res->as.unary.right = right;
    }
    /* new Blueprint(args...) */
    else if (p_check_word(P, "new") && p_peek_at(P, 1)->kind == TOK_IDENT && p_peek_at(P, 2)->kind == TOK_LPAREN) {
        p_advance(P);
        const Token *cname = p_advance(P);
        p_advance(P); /* '(' */
        size_t argc = 0;
        Expr **args = parse_arg_list(P, &argc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        res = new_expr(P, EXPR_NEW, t->span);
        res->as.new_obj.class_name = say_arena_strdup_n(P->arena, cname->start, cname->len);
        res->as.new_obj.class_len = cname->len;
        res->as.new_obj.args = args;
        res->as.new_obj.arg_count = argc;
    }
    /* Contextual prefix built-in expressions (only match when NOT followed by '.'/'['/(') */
    else if (t->kind == TOK_IDENT &&
             p_peek_at(P, 1)->kind != TOK_DOT) {
        /* Multi-word built-in expressions */
        if (p_check_words2(P, "current", "year")) {
            p_advance(P); p_advance(P);
            res = make_builtin(P, t->span, "current year", NULL, 0);
        } else if (p_check_words2(P, "time", "ms")) {
            p_advance(P); p_advance(P);
            res = make_builtin(P, t->span, "time ms", NULL, 0);
        } else if (p_check_word(P, "pi") && is_stmt_end(P)) {
            /* handled cleanly as var fallback below if used in expressions */
            p_advance(P);
            res = new_expr(P, EXPR_VAR, t->span);
            res->as.var.name = say_arena_strdup_n(P->arena, t->start, t->len);
            res->as.var.len = t->len;
        } else if (p_check_words2(P, "ask", "number")) {
            p_advance(P); p_advance(P);
            Expr *a = parse_prec(P, 60);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, "ask number", a);
        } else if (p_check_words2(P, "as", "number") || p_check_words2(P, "as", "text") || p_check_words2(P, "as", "bool")) {
            const char *w2 = p_peek_at(P, 1)->start;
            const char *name = (w2[0] == 'n') ? "as number" : (w2[0] == 't') ? "as text" : "as bool";
            p_advance(P); p_advance(P);
            Expr *a = parse_prec(P, 70);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, name, a);
        } else if (p_check_words2(P, "length", "of") || p_check_words2(P, "first", "of") ||
                   p_check_words2(P, "last", "of") || p_check_words2(P, "sum", "of") ||
                   p_check_words2(P, "average", "of") || p_check_words2(P, "min", "of") ||
                   p_check_words2(P, "max", "of") || p_check_words2(P, "median", "of") ||
                   p_check_words2(P, "mode", "of") || p_check_words2(P, "keys", "of") ||
                   p_check_words2(P, "type", "of") || p_check_words2(P, "counts", "of")) {
            const Token *w1 = p_advance(P);
            p_advance(P); /* "of" */
            const char *bname = "length of";
            if (tok_is_word(w1, "first")) bname = "first of";
            else if (tok_is_word(w1, "last")) bname = "last of";
            else if (tok_is_word(w1, "sum")) bname = "sum of";
            else if (tok_is_word(w1, "average")) bname = "average of";
            else if (tok_is_word(w1, "min")) bname = "min of";
            else if (tok_is_word(w1, "max")) bname = "max of";
            else if (tok_is_word(w1, "median")) bname = "median of";
            else if (tok_is_word(w1, "mode")) bname = "mode of";
            else if (tok_is_word(w1, "keys")) bname = "keys of";
            else if (tok_is_word(w1, "type")) bname = "type of";
            else if (tok_is_word(w1, "counts")) bname = "counts of";
            Expr *a = parse_prec(P, 55);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, bname, a);
        } else if (p_check_words3(P, "std", "dev", "of")) {
            p_advance(P); p_advance(P); p_advance(P);
            Expr *a = parse_prec(P, 55);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, "std dev of", a);
        } else if (p_check_words2(P, "to", "json") || p_check_words2(P, "from", "json") ||
                   p_check_words2(P, "escape", "html") || p_check_words2(P, "secure", "token") ||
                   p_check_words2(P, "hash", "password") || p_check_words2(P, "file", "exists") ||
                   p_check_words2(P, "db", "all")) {
            const Token *w1 = p_advance(P);
            p_advance(P);
            const char *bname = "to json";
            if (tok_is_word(w1, "from")) bname = "from json";
            else if (tok_is_word(w1, "escape")) bname = "escape html";
            else if (tok_is_word(w1, "secure")) bname = "secure token";
            else if (tok_is_word(w1, "hash")) bname = "hash password";
            else if (tok_is_word(w1, "file")) bname = "file exists";
            else if (tok_is_word(w1, "db")) bname = "db all";
            Expr *a = parse_prec(P, 55);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, bname, a);
        } else if (p_check_words2(P, "verify", "password")) {
            p_advance(P); p_advance(P);
            Expr *pw = parse_prec(P, 55);
            if (!pw || !p_match_word(P, "against")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'against' in verify password.",
                               "Write: verify password <pw> against <hash>");
                p_leave(P); return NULL;
            }
            Expr *h = parse_prec(P, 55);
            if (!h) { p_leave(P); return NULL; }
            res = make_builtin_2(P, t->span, "verify password", pw, h);
        } else if (p_check_words2(P, "db", "find")) {
            p_advance(P); p_advance(P);
            Expr *path = parse_prec(P, 55);
            if (!path || !p_match_word(P, "where")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'where' in db find.",
                               "Write: db find \"file.db\" where field equals value");
                p_leave(P); return NULL;
            }
            const Token *fld = expect_name(P, "Expected field name after 'where'.", "Example: where role equals \"creator\"");
            if (!fld) { p_leave(P); return NULL; }
            if (!p_match_word(P, "equals")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'equals' in db find condition.",
                               "Write: where field equals value");
                p_leave(P); return NULL;
            }
            Expr *val = parse_prec(P, 55);
            if (!val) { p_leave(P); return NULL; }
            Expr *fe = new_expr(P, EXPR_STRING, fld->span);
            fe->as.str.chars = say_arena_strdup_n(P->arena, fld->start, fld->len);
            fe->as.str.len = fld->len;
            res = make_builtin_3(P, t->span, "db find", path, fe, val);
        } else if (p_check_words2(P, "predict", "linear")) {
            p_advance(P); p_advance(P);
            Expr *xs = parse_primary(P);
            Expr *ys = xs ? parse_primary(P) : NULL;
            if (!ys || !p_match_word(P, "at")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'at' in predict linear.",
                               "Write: predict linear xs ys at 5");
                p_leave(P); return NULL;
            }
            Expr *at = parse_prec(P, 55);
            if (!at) { p_leave(P); return NULL; }
            res = make_builtin_3(P, t->span, "predict linear", xs, ys, at);
        } else if (p_check_word(P, "replace") && p_peek_at(P, 1)->kind != TOK_EQ) {
            p_advance(P);
            Expr *old_s = parse_prec(P, 55);
            if (!old_s || !p_match_word(P, "with")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'with' in replace expression.",
                               "Write: replace \"old\" with \"new\" in text");
                p_leave(P); return NULL;
            }
            Expr *new_s = parse_prec(P, 55);
            if (!new_s || !p_match_word(P, "in")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'in' in replace expression.",
                               "Write: replace \"old\" with \"new\" in text");
                p_leave(P); return NULL;
            }
            Expr *txt = parse_prec(P, 55);
            if (!txt) { p_leave(P); return NULL; }
            res = make_builtin_3(P, t->span, "replace", old_s, new_s, txt);
        } else if (p_check_word(P, "split") && p_peek_at(P, 1)->kind != TOK_EQ) {
            p_advance(P);
            Expr *txt = parse_prec(P, 55);
            if (!txt || !p_match_word(P, "by")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'by' in split expression.",
                               "Write: split \"a,b,c\" by \",\"");
                p_leave(P); return NULL;
            }
            Expr *sep = parse_prec(P, 55);
            if (!sep) { p_leave(P); return NULL; }
            res = make_builtin_2(P, t->span, "split", txt, sep);
        } else if (p_check_word(P, "join") && p_peek_at(P, 1)->kind != TOK_EQ) {
            p_advance(P);
            Expr *lst = parse_prec(P, 55);
            if (!lst || !p_match_word(P, "with")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'with' in join expression.",
                               "Write: join items with \",\"");
                p_leave(P); return NULL;
            }
            Expr *sep = parse_prec(P, 55);
            if (!sep) { p_leave(P); return NULL; }
            res = make_builtin_2(P, t->span, "join", lst, sep);
        } else if ((p_check_word(P, "range") || p_check_word(P, "random")) && p_peek_at(P, 1)->kind != TOK_EQ) {
            const Token *w1 = p_advance(P);
            const char *bname = tok_is_word(w1, "range") ? "range" : "random";
            Expr *lo = parse_prec(P, 55);
            if (!lo || !p_match_word(P, "to")) {
                say_err_report(P->err, p_peek(P)->span, "Expected 'to' in range/random expression.",
                               "Write: range 1 to 10");
                p_leave(P); return NULL;
            }
            Expr *hi = parse_prec(P, 55);
            if (!hi) { p_leave(P); return NULL; }
            res = make_builtin_2(P, t->span, bname, lo, hi);
        } else if ((p_check_word(P, "upper") || p_check_word(P, "lower") || p_check_word(P, "trim") ||
                    p_check_word(P, "sort") || p_check_word(P, "reverse") || p_check_word(P, "unique") ||
                    p_check_word(P, "sqrt") || p_check_word(P, "floor") || p_check_word(P, "ceil") ||
                    p_check_word(P, "abs") || p_check_word(P, "round") || p_check_word(P, "sha256") ||
                    p_check_word(P, "env") || p_check_word(P, "read") || p_check_word(P, "solve") ||
                    p_check_word(P, "ask")) &&
                   p_peek_at(P, 1)->kind != TOK_EQ &&
                   p_peek_at(P, 1)->kind != TOK_LPAREN &&
                   !is_stmt_end(P) &&
                   p_peek_at(P, 1)->kind != TOK_PLUS &&
                   (p_peek_at(P, 1)->kind != TOK_MINUS || p_check_word(P, "abs") || p_check_word(P, "floor") || p_check_word(P, "ceil") || p_check_word(P, "round")) &&
                   p_peek_at(P, 1)->kind != TOK_STAR &&
                   p_peek_at(P, 1)->kind != TOK_SLASH &&
                   p_peek_at(P, 1)->kind != TOK_KW_AND &&
                   p_peek_at(P, 1)->kind != TOK_KW_OR &&
                   !p_check_word_at(P, 1, "equals") &&
                   !p_check_word_at(P, 1, "is") &&
                   !p_check_word_at(P, 1, "in")) {
            const Token *w1 = p_advance(P);
            const char *bname = say_arena_strdup_n(P->arena, w1->start, w1->len);
            Expr *a = parse_prec(P, 60);
            if (!a) { p_leave(P); return NULL; }
            res = make_builtin_1(P, t->span, bname, a);
        } else {
            p_advance(P);
            res = new_expr(P, EXPR_VAR, t->span);
            res->as.var.name = say_arena_strdup_n(P->arena, t->start, t->len);
            res->as.var.len = t->len;
        }
    } else if (t->kind == TOK_IDENT ||
               ((t->kind == TOK_KW_ADD || t->kind == TOK_KW_REMOVE) && p_peek_at(P, 1)->kind == TOK_LPAREN)) {
        p_advance(P);
        res = new_expr(P, EXPR_VAR, t->span);
        res->as.var.name = say_arena_strdup_n(P->arena, t->start, t->len);
        res->as.var.len = t->len;
    } else {
        say_err_report(P->err, t->span, "Expected an expression.", "Check for a missing value or extra operator.");
        p_leave(P);
        return NULL;
    }

    /* Postfix chain: .member, [index], [start..end], (args...) */
    while (res) {
        if (p_match(P, TOK_DOT)) {
            const Token *name = expect_name(P, "Expected property name after '.'.", "Example: user.name");
            if (!name) { p_leave(P); return NULL; }
            Expr *m = new_expr(P, EXPR_MEMBER, name->span);
            m->as.member.base = res;
            m->as.member.name = say_arena_strdup_n(P->arena, name->start, name->len);
            m->as.member.name_len = name->len;
            res = m;
        } else if (p_match(P, TOK_LBRACKET)) {
            SourceSpan sp = p_prev(P)->span;
            Expr *first = parse_expr(P);
            if (!first) { p_leave(P); return NULL; }
            if (p_match(P, TOK_DOTDOT)) {
                Expr *second = parse_expr(P);
                if (!second || !p_expect(P, TOK_RBRACKET, "Expected ']' after slice range.", "Write: items[0..3]")) {
                    p_leave(P); return NULL;
                }
                Expr *sl = new_expr(P, EXPR_SLICE, sp);
                sl->as.slice.base = res;
                sl->as.slice.start = first;
                sl->as.slice.end = second;
                res = sl;
            } else {
                if (!p_expect(P, TOK_RBRACKET, "Expected ']' after index.", "Write: items[0]")) {
                    p_leave(P); return NULL;
                }
                Expr *idx = new_expr(P, EXPR_INDEX, sp);
                idx->as.index.base = res;
                idx->as.index.index = first;
                res = idx;
            }
        } else if (p_match(P, TOK_LPAREN)) {
            SourceSpan sp = p_prev(P)->span;
            size_t argc = 0;
            Expr **args = parse_arg_list(P, &argc);
            if (P->err->had_error) { p_leave(P); return NULL; }
            Expr *call = new_expr(P, EXPR_CALL, sp);
            call->as.call.callee = res;
            call->as.call.args = args;
            call->as.call.arg_count = argc;
            res = call;
        } else {
            break;
        }
    }

    p_leave(P);
    return res;
}

typedef struct {
    int         lbp;
    int         rbp;
    int         consume;
    const char *op;
} InfixOp;

static bool peek_infix(const Parser *P, InfixOp *out) {
    const Token *t = p_peek(P);
    /* Logical */
    if (t->kind == TOK_KW_OR)  { *out = (InfixOp){ 10, 11, 1, "or" };  return true; }
    if (t->kind == TOK_KW_AND) { *out = (InfixOp){ 15, 16, 1, "and" }; return true; }
    /* Membership & pattern */
    if (p_check_words2(P, "not", "in"))        { *out = (InfixOp){ 25, 26, 2, "not in" };        return true; }
    if (t->kind == TOK_KW_NOT && p_check_word_at(P, 1, "in")) { *out = (InfixOp){ 25, 26, 2, "not in" }; return true; }
    if (p_check_word(P, "in"))                 { *out = (InfixOp){ 25, 26, 1, "in" };            return true; }
    if (p_check_word(P, "matches"))            { *out = (InfixOp){ 25, 26, 1, "matches" };       return true; }
    if (p_check_words2(P, "secure", "equals")) { *out = (InfixOp){ 25, 26, 2, "secure equals" }; return true; }
    /* Comparison */
    if (p_check_word(P, "equals"))                                                 { *out = (InfixOp){ 24, 25, 1, "equals" };          return true; }
    if (p_check_words3(P, "is", "greater", "than"))                                { *out = (InfixOp){ 28, 29, 3, "is greater than" }; return true; }
    if (p_check_words3(P, "is", "less", "than"))                                   { *out = (InfixOp){ 28, 29, 3, "is less than" };    return true; }
    if (p_check_words3(P, "is", "at", "least"))                                    { *out = (InfixOp){ 28, 29, 3, "is at least" };     return true; }
    if (p_check_words3(P, "is", "at", "most"))                                     { *out = (InfixOp){ 28, 29, 3, "is at most" };      return true; }
    if (p_check_word_at(P, 0, "is") && p_peek_at(P, 1)->kind == TOK_KW_NOT &&
        p_check_word_at(P, 2, "same") && p_check_word_at(P, 3, "as"))              { *out = (InfixOp){ 28, 29, 4, "is not same as" };  return true; }
    if (p_check_words3(P, "is", "same", "as"))                                     { *out = (InfixOp){ 28, 29, 3, "is same as" };      return true; }
    if (p_check_word_at(P, 0, "is") && p_peek_at(P, 1)->kind == TOK_KW_NOT)        { *out = (InfixOp){ 28, 29, 2, "is not" };          return true; }
    /* Bitwise */
    if (t->kind == TOK_PIPE)                     { *out = (InfixOp){ 30, 31, 1, "|" };           return true; }
    if (p_check_word_at(P, 0, "bit") && p_peek_at(P, 1)->kind == TOK_KW_OR)  { *out = (InfixOp){ 30, 31, 2, "bit or" };  return true; }
    if (t->kind == TOK_CARET)                    { *out = (InfixOp){ 32, 33, 1, "^" };           return true; }
    if (p_check_words2(P, "bit", "xor"))         { *out = (InfixOp){ 32, 33, 2, "bit xor" };     return true; }
    if (t->kind == TOK_AMP)                      { *out = (InfixOp){ 34, 35, 1, "&" };           return true; }
    if (p_check_word_at(P, 0, "bit") && p_peek_at(P, 1)->kind == TOK_KW_AND) { *out = (InfixOp){ 34, 35, 2, "bit and" }; return true; }
    if (t->kind == TOK_LSHIFT)                   { *out = (InfixOp){ 36, 37, 1, "<<" };          return true; }
    if (p_check_words2(P, "shift", "left"))      { *out = (InfixOp){ 36, 37, 2, "shift left" };  return true; }
    if (t->kind == TOK_RSHIFT)                   { *out = (InfixOp){ 36, 37, 1, ">>" };          return true; }
    if (p_check_words2(P, "shift", "right"))     { *out = (InfixOp){ 36, 37, 2, "shift right" }; return true; }
    /* Arithmetic */
    if (t->kind == TOK_PLUS)                     { *out = (InfixOp){ 50, 51, 1, "+" };            return true; }
    if (t->kind == TOK_MINUS)                    { *out = (InfixOp){ 50, 51, 1, "-" };            return true; }
    if (t->kind == TOK_STAR)                     { *out = (InfixOp){ 60, 61, 1, "*" };            return true; }
    if (t->kind == TOK_SLASH)                    { *out = (InfixOp){ 60, 61, 1, "/" };            return true; }
    if (p_check_word(P, "mod"))                  { *out = (InfixOp){ 60, 61, 1, "mod" };          return true; }
    if (p_check_words2(P, "whole", "divide"))    { *out = (InfixOp){ 60, 61, 2, "whole divide" }; return true; }
    if (p_check_word(P, "power"))                { *out = (InfixOp){ 71, 70, 1, "power" };        return true; }
    return false;
}

static Expr *parse_prec(Parser *P, int min_bp) {
    Expr *lhs = parse_primary(P);
    if (!lhs) return NULL;

    while (1) {
        /* Postfix checks: `is nothing`, `is empty` */
        if (min_bp <= 28 && p_check_word_at(P, 0, "is") && p_peek_at(P, 1)->kind == TOK_KW_NOTHING) {
            SourceSpan sp = p_peek(P)->span;
            p_advance(P); p_advance(P);
            Expr *pf = new_expr(P, EXPR_POSTFIX, sp);
            pf->as.postfix.op = "is nothing";
            pf->as.postfix.target = lhs;
            lhs = pf;
            continue;
        }
        if (min_bp <= 28 && p_check_words2(P, "is", "empty")) {
            SourceSpan sp = p_peek(P)->span;
            p_advance(P); p_advance(P);
            Expr *pf = new_expr(P, EXPR_POSTFIX, sp);
            pf->as.postfix.op = "is empty";
            pf->as.postfix.target = lhs;
            lhs = pf;
            continue;
        }

        InfixOp op;
        if (!peek_infix(P, &op) || op.lbp < min_bp) break;
        SourceSpan sp = p_peek(P)->span;
        for (int i = 0; i < op.consume; i++) p_advance(P);
        Expr *rhs = parse_prec(P, op.rbp);
        if (!rhs) return NULL;
        Expr *bin = new_expr(P, EXPR_BINARY, sp);
        bin->as.binary.op = op.op;
        bin->as.binary.left = lhs;
        bin->as.binary.right = rhs;
        lhs = bin;
    }

    return lhs;
}

/* Full expression including inline ternary: `<then> if <cond> otherwise <else>` */
static Expr *parse_expr(Parser *P) {
    Expr *e = parse_prec(P, 1);
    if (!e) return NULL;
    if (p_check(P, TOK_KW_IF)) {
        SourceSpan sp = p_peek(P)->span;
        p_advance(P);
        Expr *cond = parse_prec(P, 1);
        if (!cond || !p_expect(P, TOK_KW_OTHERWISE, "Expected 'otherwise' in conditional expression.",
                               "Write: value1 if condition otherwise value2")) {
            return NULL;
        }
        Expr *els = parse_prec(P, 1);
        if (!els) return NULL;
        Expr *ter = new_expr(P, EXPR_TERNARY, sp);
        ter->as.ternary.then_expr = e;
        ter->as.ternary.cond = cond;
        ter->as.ternary.else_expr = els;
        return ter;
    }
    return e;
}

static Stmt **parse_suite(Parser *P, size_t *out_count) {
    PtrVec body = {0};
    if (p_check(P, TOK_NEWLINE)) {
        p_advance(P);
        if (!p_expect(P, TOK_INDENT, "Expected an indented block after ':'.", "Indent the block body with 4 spaces.")) {
            pv_free(&body);
            return NULL;
        }
        while (!p_check(P, TOK_DEDENT) && !p_at_end(P)) {
            if (p_match(P, TOK_NEWLINE)) continue;
            Stmt *st = parse_stmt(P);
            if (!st) { pv_free(&body); return NULL; }
            pv_push(&body, st);
        }
        p_match(P, TOK_DEDENT);
    } else {
        /* Single-line suite: `if x equals 1: set y = 2` */
        Stmt *st = parse_stmt(P);
        if (!st) { pv_free(&body); return NULL; }
        pv_push(&body, st);
    }
    *out_count = body.count;
    return pv_to_stmts(P->arena, &body);
}

static AstParam *parse_param_list(Parser *P, size_t *out_count) {
    size_t count = 0, cap = 0;
    AstParam *params = NULL;
    if (!p_check(P, TOK_RPAREN)) {
        do {
            const Token *pname = expect_name(P, "Expected parameter name.", "Example: define task greet(name):");
            if (!pname) { free(params); return NULL; }
            AstParam pr;
            memset(&pr, 0, sizeof(pr));
            pr.name = say_arena_strdup_n(P->arena, pname->start, pname->len);
            pr.name_len = pname->len;
            pr.span = pname->span;
            if (p_match(P, TOK_COLON)) {
                /* Optional type annotation: e.g. `: number` or `: maybe number` */
                const Token *ts = p_peek(P);
                while (p_check(P, TOK_IDENT) || p_check(P, TOK_KW_OR) || p_check(P, TOK_KW_NOTHING)) p_advance(P);
                if (p_peek(P) != ts && p_prev(P)->start >= ts->start) {
                    size_t tlen = (size_t)(p_prev(P)->start + p_prev(P)->len - ts->start);
                    pr.type_ann = say_arena_strdup_n(P->arena, ts->start, tlen);
                    pr.type_ann_len = tlen;
                }
            }
            if (p_match(P, TOK_EQ)) {
                pr.default_val = parse_expr(P);
                if (!pr.default_val) { free(params); return NULL; }
            }
            if (count == cap) {
                cap = cap ? cap * 2 : 8;
                params = (AstParam *)say_xrealloc(params, cap * sizeof(AstParam));
            }
            params[count++] = pr;
        } while (p_match(P, TOK_COMMA));
    }
    if (!p_expect(P, TOK_RPAREN, "Expected ')' after parameter list.", "Close parameters with ')'.")) {
        free(params);
        return NULL;
    }
    *out_count = count;
    if (count == 0) { free(params); return NULL; }
    AstParam *arena_params = (AstParam *)say_arena_alloc(P->arena, count * sizeof(AstParam));
    memcpy(arena_params, params, count * sizeof(AstParam));
    free(params);
    return arena_params;
}

static Stmt *parse_task_def(Parser *P, SourceSpan span) {
    const Token *name = (p_check(P, TOK_KW_ADD) || p_check(P, TOK_KW_REMOVE)) ? p_advance(P) : expect_name(P, "Expected task name after 'define task'.", "Example: define task greet(name):");
    if (!name) return NULL;
    size_t pcount = 0;
    AstParam *params = NULL;
    if (p_match(P, TOK_LPAREN)) {
        params = parse_param_list(P, &pcount);
        if (P->err->had_error) return NULL;
    }
    const char *ret_type = NULL;
    size_t ret_len = 0;
    if (p_match(P, TOK_ARROW)) {
        const Token *ts = p_peek(P);
        while (p_check(P, TOK_IDENT) || p_check(P, TOK_KW_OR) || p_check(P, TOK_KW_NOTHING)) p_advance(P);
        if (p_peek(P) != ts && (p_prev(P)->kind == TOK_IDENT || p_prev(P)->kind == TOK_KW_NOTHING) && p_prev(P)->start >= ts->start) {
            ret_len = (size_t)(p_prev(P)->start + p_prev(P)->len - ts->start);
            ret_type = say_arena_strdup_n(P->arena, ts->start, ret_len);
        }
    }
    if (!p_expect(P, TOK_COLON, "Expected ':' at end of task header.", "End the line with ':'.")) return NULL;
    size_t bcount = 0;
    Stmt **body = parse_suite(P, &bcount);
    if (P->err->had_error) return NULL;

    Stmt *st = new_stmt(P, STMT_TASK_DEF, span);
    st->as.task_def.name = say_arena_strdup_n(P->arena, name->start, name->len);
    st->as.task_def.name_len = name->len;
    st->as.task_def.params = params;
    st->as.task_def.param_count = pcount;
    st->as.task_def.ret_type = ret_type;
    st->as.task_def.ret_type_len = ret_len;
    st->as.task_def.body = body;
    st->as.task_def.body_count = bcount;
    return st;
}

static Stmt *parse_stmt(Parser *P) {
    const Token *t = p_peek(P);
    if (!p_enter(P, t->span)) return NULL;
    Stmt *res = NULL;

    if (t->kind == TOK_KW_STOP) {
        p_advance(P);
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_STOP, t->span);
    } else if (t->kind == TOK_KW_SKIP) {
        p_advance(P);
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_SKIP, t->span);
    } else if (p_check_word_at(P, 0, "do") && p_peek_at(P, 1)->kind == TOK_KW_NOTHING) {
        p_advance(P); p_advance(P);
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_NOOP, t->span);
    } else if (p_check_word(P, "pass") && (p_peek_at(P, 1)->kind == TOK_NEWLINE || p_peek_at(P, 1)->kind == TOK_EOF || p_peek_at(P, 1)->kind == TOK_DEDENT)) {
        p_advance(P);
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_NOOP, t->span);
    } else if (t->kind == TOK_KW_SHOW) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_SHOW, t->span);
        res->as.expr_stmt.value = v;
    } else if (t->kind == TOK_KW_CHECK) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_CHECK, t->span);
        res->as.expr_stmt.value = v;
    } else if (t->kind == TOK_KW_USE) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_USE, t->span);
        res->as.expr_stmt.value = v;
    } else if (t->kind == TOK_KW_GIVE) {
        p_advance(P);
        if (!p_match_word(P, "back")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'back' after 'give'.", "Write: give back <value>");
            p_leave(P); return NULL;
        }
        Expr *v = NULL;
        if (!p_check(P, TOK_NEWLINE) && !p_at_end(P) && !p_check(P, TOK_DEDENT)) {
            v = parse_expr(P);
            if (!v) { p_leave(P); return NULL; }
        }
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_RETURN, t->span);
        res->as.ret.value = v;
    } else if (t->kind == TOK_KW_KEEP) {
        p_advance(P);
        const Token *name = expect_name(P, "Expected constant name after 'keep'.", "Write: keep name = value");
        if (!name) { p_leave(P); return NULL; }
        const char *type_ann = NULL;
        size_t type_ann_len = 0;
        if (p_match(P, TOK_COLON)) {
            const Token *ts = p_peek(P);
            while (!p_at_end(P) && p_peek(P)->kind != TOK_EQ &&
                   p_peek(P)->kind != TOK_NEWLINE && p_peek(P)->kind != TOK_EOF) {
                p_advance(P);
            }
            if (p_peek(P)->kind != TOK_EQ) {
                say_err_report(P->err, p_peek(P)->span,
                               "Annotated 'keep' must use '=' (not 'to').",
                               "Write: keep x: type = value");
                p_leave(P); return NULL;
            }
            if (p_peek(P) != ts && p_prev(P)->start >= ts->start) {
                const Token *te = p_prev(P);
                type_ann_len = (size_t)((te->start + te->len) - ts->start);
                type_ann = say_arena_strdup_n(P->arena, ts->start, type_ann_len);
            } else {
                say_err_report(P->err, p_peek(P)->span,
                               "Expected a type annotation after ':'.",
                               "Write: keep x: number = 5");
                p_leave(P); return NULL;
            }
            p_advance(P); /* consume '=' */
        } else if (!p_match(P, TOK_EQ) && !p_match_word(P, "to")) {
            say_err_report(P->err, p_peek(P)->span, "Expected '=' or 'to' in keep statement.", "Write: keep name = value");
            p_leave(P); return NULL;
        }
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_KEEP, t->span);
        res->as.keep.name = say_arena_strdup_n(P->arena, name->start, name->len);
        res->as.keep.name_len = name->len;
        res->as.keep.type_ann = type_ann;
        res->as.keep.type_ann_len = type_ann_len;
        res->as.keep.value = v;
    } else if (t->kind == TOK_KW_SET) {
        p_advance(P);
        Expr *target = parse_primary(P);
        if (!target) { p_leave(P); return NULL; }
        const char *type_ann = NULL;
        size_t type_ann_len = 0;
        const char *op = "=";
        if (p_match(P, TOK_COLON)) {
            const Token *ts = p_peek(P);
            while (!p_at_end(P) && p_peek(P)->kind != TOK_EQ &&
                   p_peek(P)->kind != TOK_NEWLINE && p_peek(P)->kind != TOK_EOF) {
                p_advance(P);
            }
            if (p_peek(P)->kind != TOK_EQ) {
                say_err_report(P->err, p_peek(P)->span,
                               "Annotated 'set' must use '=' (not 'to').",
                               "Write: set m: map of text to number = {}");
                p_leave(P); return NULL;
            }
            if (p_peek(P) != ts && p_prev(P)->start >= ts->start) {
                const Token *te = p_prev(P);
                type_ann_len = (size_t)((te->start + te->len) - ts->start);
                type_ann = say_arena_strdup_n(P->arena, ts->start, type_ann_len);
            } else {
                say_err_report(P->err, p_peek(P)->span,
                               "Expected a type annotation after ':'.",
                               "Write: set x: number = 5");
                p_leave(P); return NULL;
            }
            p_advance(P); /* consume '=' */
        } else if (p_match(P, TOK_EQ) || p_match_word(P, "to")) op = "=";
        else if (p_match(P, TOK_PLUSEQ)) op = "+=";
        else if (p_match(P, TOK_MINUSEQ)) op = "-=";
        else if (p_match(P, TOK_STAREQ)) op = "*=";
        else if (p_match(P, TOK_SLASHEQ)) op = "/=";
        else {
            say_err_report(P->err, p_peek(P)->span, "Expected '=' or 'to' in set statement.", "Write: set name = value");
            p_leave(P); return NULL;
        }
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_SET, t->span);
        res->as.set.target = target;
        res->as.set.op = op;
        res->as.set.type_ann = type_ann;
        res->as.set.type_ann_len = type_ann_len;
        res->as.set.value = v;
    } else if (t->kind == TOK_KW_ADD) {
        p_advance(P);
        Expr *val = parse_expr(P);
        if (!val || !p_match_word(P, "to")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'to' in add statement.", "Write: add item to list");
            p_leave(P); return NULL;
        }
        Expr *target = parse_expr(P);
        if (!target || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_LIST_ADD, t->span);
        res->as.list_op.value = val;
        res->as.list_op.target = target;
    } else if (t->kind == TOK_KW_REMOVE) {
        p_advance(P);
        Expr *val = parse_expr(P);
        if (!val || !p_match_word(P, "from")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'from' in remove statement.", "Write: remove item from list");
            p_leave(P); return NULL;
        }
        Expr *target = parse_expr(P);
        if (!target || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_LIST_REMOVE, t->span);
        res->as.list_op.value = val;
        res->as.list_op.target = target;
    } else if (t->kind == TOK_KW_IF) {
        p_advance(P);
        size_t bcount = 0, bcap = 4;
        AstIfBranch *branches = (AstIfBranch *)say_xmalloc(bcap * sizeof(AstIfBranch));
        Expr *cond = parse_expr(P);
        if (!cond || !p_expect(P, TOK_COLON, "Expected ':' after if condition.", "End the line with ':'.")) {
            free(branches); p_leave(P); return NULL;
        }
        size_t sc = 0;
        Stmt **sb = parse_suite(P, &sc);
        if (P->err->had_error) { free(branches); p_leave(P); return NULL; }
        branches[bcount++] = (AstIfBranch){ cond, sb, sc, t->span };

        Stmt **else_body = NULL;
        size_t else_count = 0;
        while (p_check(P, TOK_KW_OTHERWISE)) {
            SourceSpan osp = p_peek(P)->span;
            p_advance(P);
            if (p_match(P, TOK_KW_IF)) {
                Expr *ec = parse_expr(P);
                if (!ec || !p_expect(P, TOK_COLON, "Expected ':' after otherwise if condition.", "End the line with ':'.")) {
                    free(branches); p_leave(P); return NULL;
                }
                size_t esc = 0;
                Stmt **esb = parse_suite(P, &esc);
                if (P->err->had_error) { free(branches); p_leave(P); return NULL; }
                if (bcount == bcap) {
                    bcap *= 2;
                    branches = (AstIfBranch *)say_xrealloc(branches, bcap * sizeof(AstIfBranch));
                }
                branches[bcount++] = (AstIfBranch){ ec, esb, esc, osp };
            } else {
                if (!p_expect(P, TOK_COLON, "Expected ':' after otherwise.", "Write: otherwise:")) {
                    free(branches); p_leave(P); return NULL;
                }
                else_body = parse_suite(P, &else_count);
                if (P->err->had_error) { free(branches); p_leave(P); return NULL; }
                break;
            }
        }
        AstIfBranch *ab = (AstIfBranch *)say_arena_alloc(P->arena, bcount * sizeof(AstIfBranch));
        memcpy(ab, branches, bcount * sizeof(AstIfBranch));
        free(branches);
        res = new_stmt(P, STMT_IF, t->span);
        res->as.if_stmt.branches = ab;
        res->as.if_stmt.branch_count = bcount;
        res->as.if_stmt.else_body = else_body;
        res->as.if_stmt.else_count = else_count;
    } else if (p_check_word(P, "match") && p_peek_at(P, 1)->kind != TOK_EQ) {
        p_advance(P);
        Expr *subj = parse_expr(P);
        if (!subj || !p_expect(P, TOK_COLON, "Expected ':' after match expression.", "End the line with ':'.")) {
            p_leave(P); return NULL;
        }
        p_expect(P, TOK_NEWLINE, "Expected newline after match header.", "Put cases on indented lines below match.");
        if (!p_expect(P, TOK_INDENT, "Expected indented cases inside match.", "Indent each case with 4 spaces.")) {
            p_leave(P); return NULL;
        }
        size_t ccount = 0, ccap = 4;
        AstMatchCase *cases = (AstMatchCase *)say_xmalloc(ccap * sizeof(AstMatchCase));
        Stmt **else_body = NULL;
        size_t else_count = 0;
        while (!p_check(P, TOK_DEDENT) && !p_at_end(P)) {
            if (p_match(P, TOK_NEWLINE)) continue;
            if (p_check_word(P, "case")) {
                SourceSpan csp = p_advance(P)->span;
                Expr *cv = parse_expr(P);
                if (!cv || !p_expect(P, TOK_COLON, "Expected ':' after case value.", "Example: case \"Mon\":")) {
                    free(cases); p_leave(P); return NULL;
                }
                size_t cb_count = 0;
                Stmt **cb = parse_suite(P, &cb_count);
                if (P->err->had_error) { free(cases); p_leave(P); return NULL; }
                if (ccount == ccap) {
                    ccap *= 2;
                    cases = (AstMatchCase *)say_xrealloc(cases, ccap * sizeof(AstMatchCase));
                }
                cases[ccount++] = (AstMatchCase){ cv, cb, cb_count, csp };
            } else if (p_match(P, TOK_KW_OTHERWISE)) {
                if (!p_expect(P, TOK_COLON, "Expected ':' after otherwise.", "Write: otherwise:")) {
                    free(cases); p_leave(P); return NULL;
                }
                else_body = parse_suite(P, &else_count);
                if (P->err->had_error) { free(cases); p_leave(P); return NULL; }
            } else {
                say_err_report(P->err, p_peek(P)->span, "Expected 'case' or 'otherwise' inside match.", "Write: case <value>:");
                free(cases); p_leave(P); return NULL;
            }
        }
        p_match(P, TOK_DEDENT);
        AstMatchCase *ac = ccount ? (AstMatchCase *)say_arena_alloc(P->arena, ccount * sizeof(AstMatchCase)) : NULL;
        if (ccount) memcpy(ac, cases, ccount * sizeof(AstMatchCase));
        free(cases);
        res = new_stmt(P, STMT_MATCH, t->span);
        res->as.match_stmt.subject = subj;
        res->as.match_stmt.cases = ac;
        res->as.match_stmt.case_count = ccount;
        res->as.match_stmt.else_body = else_body;
        res->as.match_stmt.else_count = else_count;
    } else if (t->kind == TOK_KW_REPEAT) {
        p_advance(P);
        Expr *cnt = parse_expr(P);
        if (!cnt) { p_leave(P); return NULL; }
        p_match_word(P, "times");
        if (!p_expect(P, TOK_COLON, "Expected ':' after repeat header.", "Write: repeat 5 times:")) {
            p_leave(P); return NULL;
        }
        size_t bc = 0;
        Stmt **body = parse_suite(P, &bc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_REPEAT, t->span);
        res->as.repeat_stmt.count = cnt;
        res->as.repeat_stmt.body = body;
        res->as.repeat_stmt.body_count = bc;
    } else if (t->kind == TOK_KW_WHILE) {
        p_advance(P);
        Expr *cond = parse_expr(P);
        if (!cond || !p_expect(P, TOK_COLON, "Expected ':' after while condition.", "End the line with ':'.")) {
            p_leave(P); return NULL;
        }
        size_t bc = 0;
        Stmt **body = parse_suite(P, &bc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_WHILE, t->span);
        res->as.while_stmt.cond = cond;
        res->as.while_stmt.body = body;
        res->as.while_stmt.body_count = bc;
    } else if (t->kind == TOK_KW_FOR) {
        p_advance(P);
        if (!p_match_word(P, "each")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'each' after 'for'.", "Write: for each item in items:");
            p_leave(P); return NULL;
        }
        const Token *vname = expect_name(P, "Expected loop variable name.", "Write: for each item in items:");
        if (!vname || !p_match_word(P, "in")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'in' in for each loop.", "Write: for each item in items:");
            p_leave(P); return NULL;
        }
        Expr *iter = parse_expr(P);
        if (!iter || !p_expect(P, TOK_COLON, "Expected ':' after for each header.", "End the line with ':'.")) {
            p_leave(P); return NULL;
        }
        size_t bc = 0;
        Stmt **body = parse_suite(P, &bc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_FOR_EACH, t->span);
        res->as.for_each.var_name = say_arena_strdup_n(P->arena, vname->start, vname->len);
        res->as.for_each.var_len = vname->len;
        res->as.for_each.iter = iter;
        res->as.for_each.body = body;
        res->as.for_each.body_count = bc;
    } else if (t->kind == TOK_KW_DEFINE) {
        p_advance(P);
        if (p_match_word(P, "task")) {
            res = parse_task_def(P, t->span);
            if (!res) { p_leave(P); return NULL; }
        } else if (p_match_word(P, "blueprint")) {
            const Token *bname = expect_name(P, "Expected blueprint name.", "Example: define blueprint Person(name):");
            if (!bname) { p_leave(P); return NULL; }
            size_t pcount = 0;
            AstParam *params = NULL;
            if (p_match(P, TOK_LPAREN)) {
                params = parse_param_list(P, &pcount);
                if (P->err->had_error) { p_leave(P); return NULL; }
            }
            const char *parent = NULL;
            size_t parent_len = 0;
            if (p_match_word(P, "from")) {
                const Token *pn = expect_name(P, "Expected parent blueprint name after 'from'.", "Example: define blueprint Dog(name) from Animal:");
                if (!pn) { p_leave(P); return NULL; }
                parent = say_arena_strdup_n(P->arena, pn->start, pn->len);
                parent_len = pn->len;
            }
            if (!p_expect(P, TOK_COLON, "Expected ':' at end of blueprint header.", "End the line with ':'.")) {
                p_leave(P); return NULL;
            }
            p_expect(P, TOK_NEWLINE, "Expected newline after blueprint header.", "Indent methods on the next line.");
            if (!p_expect(P, TOK_INDENT, "Expected indented methods inside blueprint.", "Indent methods with 4 spaces.")) {
                p_leave(P); return NULL;
            }
            PtrVec methods = {0};
            while (!p_check(P, TOK_DEDENT) && !p_at_end(P)) {
                if (p_match(P, TOK_NEWLINE)) continue;
                if (p_check(P, TOK_KW_DEFINE) && p_check_word_at(P, 1, "task")) {
                    SourceSpan msp = p_advance(P)->span;
                    p_advance(P);
                    Stmt *m = parse_task_def(P, msp);
                    if (!m) { pv_free(&methods); p_leave(P); return NULL; }
                    pv_push(&methods, m);
                } else {
                    say_err_report(P->err, p_peek(P)->span, "Expected 'define task' inside blueprint.", "Blueprints contain task methods.");
                    pv_free(&methods); p_leave(P); return NULL;
                }
            }
            p_match(P, TOK_DEDENT);
            res = new_stmt(P, STMT_BLUEPRINT, t->span);
            res->as.blueprint.name = say_arena_strdup_n(P->arena, bname->start, bname->len);
            res->as.blueprint.name_len = bname->len;
            res->as.blueprint.params = params;
            res->as.blueprint.param_count = pcount;
            res->as.blueprint.parent_name = parent;
            res->as.blueprint.parent_len = parent_len;
            res->as.blueprint.method_count = methods.count;
            res->as.blueprint.methods = pv_to_stmts(P->arena, &methods);
        } else {
            say_err_report(P->err, p_peek(P)->span, "Expected 'task' or 'blueprint' after 'define'.", "Write: define task name():");
            p_leave(P); return NULL;
        }
    } else if (t->kind == TOK_KW_TRY) {
        p_advance(P);
        if (!p_expect(P, TOK_COLON, "Expected ':' after 'try'.", "Write: try:")) { p_leave(P); return NULL; }
        size_t tc = 0;
        Stmt **tb = parse_suite(P, &tc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        const char *err_var = NULL;
        size_t err_var_len = 0;
        Stmt **fb = NULL;
        size_t fc = 0;
        if (p_check(P, TOK_KW_IF) && p_check_word_at(P, 1, "it") && p_check_word_at(P, 2, "fails")) {
            p_advance(P); p_advance(P); p_advance(P);
            if (p_match_word(P, "as")) {
                const Token *ev = expect_name(P, "Expected variable name after 'as'.", "Write: if it fails as err:");
                if (!ev) { p_leave(P); return NULL; }
                err_var = say_arena_strdup_n(P->arena, ev->start, ev->len);
                err_var_len = ev->len;
            }
            if (!p_expect(P, TOK_COLON, "Expected ':' after 'if it fails'.", "Write: if it fails as err:")) {
                p_leave(P); return NULL;
            }
            fb = parse_suite(P, &fc);
            if (P->err->had_error) { p_leave(P); return NULL; }
        }
        Stmt **ab = NULL;
        size_t ac = 0;
        if (p_match_word(P, "always")) {
            if (!p_expect(P, TOK_COLON, "Expected ':' after 'always'.", "Write: always:")) {
                p_leave(P); return NULL;
            }
            ab = parse_suite(P, &ac);
            if (P->err->had_error) { p_leave(P); return NULL; }
        }
        res = new_stmt(P, STMT_TRY, t->span);
        res->as.try_stmt.try_body = tb;
        res->as.try_stmt.try_count = tc;
        res->as.try_stmt.err_var = err_var;
        res->as.try_stmt.err_var_len = err_var_len;
        res->as.try_stmt.fail_body = fb;
        res->as.try_stmt.fail_count = fc;
        res->as.try_stmt.always_body = ab;
        res->as.try_stmt.always_count = ac;
    } else if (p_check_word(P, "fail") && p_peek_at(P, 1)->kind != TOK_EQ) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_FAIL, t->span);
        res->as.expr_stmt.value = v;
    } else if (p_check_word(P, "on") && (p_check_word_at(P, 1, "get") || p_check_word_at(P, 1, "post"))) {
        p_advance(P);
        const char *method = p_match_word(P, "post") ? "POST" : (p_advance(P), "GET");
        Expr *path = parse_expr(P);
        if (!path || !p_expect(P, TOK_COLON, "Expected ':' after route path.", "Example: on get \"/\":")) {
            p_leave(P); return NULL;
        }
        size_t bc = 0;
        Stmt **body = parse_suite(P, &bc);
        if (P->err->had_error) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_ROUTE, t->span);
        res->as.route.method = method;
        res->as.route.path = path;
        res->as.route.body = body;
        res->as.route.body_count = bc;
    } else if (p_check_words3(P, "serve", "on", "port")) {
        p_advance(P); p_advance(P); p_advance(P);
        Expr *port = parse_expr(P);
        if (!port) { p_leave(P); return NULL; }
        Expr *maxr = NULL;
        if (p_match_word(P, "max")) {
            maxr = parse_expr(P);
            if (!maxr) { p_leave(P); return NULL; }
        }
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_SERVE, t->span);
        res->as.serve.port = port;
        res->as.serve.max_reqs = maxr;
    }
    /* Contextual stdlib commands */
    else if ((p_check_word(P, "save") || p_check_word(P, "append")) && p_peek_at(P, 1)->kind != TOK_EQ) {
        const Token *cmd = p_advance(P);
        const char *cname = tok_is_word(cmd, "save") ? "save" : "append";
        Expr *val = parse_expr(P);
        if (!val || !p_match_word(P, "to")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'to' in save/append statement.", "Write: save \"text\" to \"file.txt\"");
            p_leave(P); return NULL;
        }
        Expr *path = parse_expr(P);
        if (!path || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, 2 * sizeof(Expr *));
        args[0] = val; args[1] = path;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = cname; res->as.cmd.args = args; res->as.cmd.arg_count = 2;
    } else if (p_check_words2(P, "delete", "file") || p_check_words2(P, "make", "folder")) {
        bool is_del = p_check_word(P, "delete");
        p_advance(P); p_advance(P);
        Expr *path = parse_expr(P);
        if (!path || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, sizeof(Expr *));
        args[0] = path;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = is_del ? "delete file" : "make folder";
        res->as.cmd.args = args; res->as.cmd.arg_count = 1;
    } else if (p_check_words2(P, "db", "insert")) {
        p_advance(P); p_advance(P);
        Expr *rec = parse_expr(P);
        if (!rec || !p_match_word(P, "into")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'into' in db insert.", "Write: db insert { name: \"A\" } into \"file.db\"");
            p_leave(P); return NULL;
        }
        Expr *path = parse_expr(P);
        if (!path || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, 2 * sizeof(Expr *));
        args[0] = rec; args[1] = path;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = "db insert"; res->as.cmd.args = args; res->as.cmd.arg_count = 2;
    } else if (p_check_words2(P, "db", "delete")) {
        p_advance(P); p_advance(P);
        Expr *path = parse_expr(P);
        if (!path || !p_match_word(P, "where")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'where' in db delete.", "Write: db delete \"file.db\" where name equals \"A\"");
            p_leave(P); return NULL;
        }
        const Token *fld = expect_name(P, "Expected field name after 'where'.", "Example: where name equals \"Asha\"");
        if (!fld || !p_match_word(P, "equals")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'equals' in db delete.", "Write: where name equals \"Asha\"");
            p_leave(P); return NULL;
        }
        Expr *val = parse_expr(P);
        if (!val || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr *fe = new_expr(P, EXPR_STRING, fld->span);
        fe->as.str.chars = say_arena_strdup_n(P->arena, fld->start, fld->len);
        fe->as.str.len = fld->len;
        Expr **args = (Expr **)say_arena_alloc(P->arena, 3 * sizeof(Expr *));
        args[0] = path; args[1] = fe; args[2] = val;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = "db delete"; res->as.cmd.args = args; res->as.cmd.arg_count = 3;
    } else if (p_check_word(P, "turtle") && p_peek_at(P, 1)->kind == TOK_IDENT) {
        p_advance(P);
        const Token *sub = p_advance(P);
        const char *cname = NULL;
        bool takes_arg = true;
        if (tok_is_word(sub, "start"))        { cname = "turtle start"; takes_arg = false; }
        else if (tok_is_word(sub, "color"))   cname = "turtle color";
        else if (tok_is_word(sub, "forward")) cname = "turtle forward";
        else if (tok_is_word(sub, "left"))    cname = "turtle left";
        else if (tok_is_word(sub, "right"))   cname = "turtle right";
        else if (tok_is_word(sub, "save"))    cname = "turtle save";
        if (!cname) {
            say_err_report(P->err, sub->span, "Unknown turtle command.", "Use: start, color, forward, left, right, save.");
            p_leave(P); return NULL;
        }
        Expr **args = NULL;
        size_t ac = 0;
        if (takes_arg) {
            Expr *a = parse_expr(P);
            if (!a) { p_leave(P); return NULL; }
            args = (Expr **)say_arena_alloc(P->arena, sizeof(Expr *));
            args[0] = a; ac = 1;
        }
        if (!p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = cname; res->as.cmd.args = args; res->as.cmd.arg_count = ac;
    } else if (p_check_words2(P, "chart", "bar")) {
        p_advance(P); p_advance(P);
        Expr *vals = parse_expr(P);
        if (!vals || !p_match_word(P, "labels")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'labels' in chart bar.", "Write: chart bar [...] labels [...] to \"out.html\"");
            p_leave(P); return NULL;
        }
        Expr *labs = parse_expr(P);
        if (!labs || !p_match_word(P, "to")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'to' in chart bar.", "Write: chart bar [...] labels [...] to \"out.html\"");
            p_leave(P); return NULL;
        }
        Expr *path = parse_expr(P);
        if (!path || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, 3 * sizeof(Expr *));
        args[0] = vals; args[1] = labs; args[2] = path;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = "chart bar"; res->as.cmd.args = args; res->as.cmd.arg_count = 3;
    } else if (p_check_words2(P, "build", "screen")) {
        p_advance(P); p_advance(P);
        Expr *title = parse_expr(P);
        if (!title || !p_match_word(P, "button")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'button' in build screen.", "Write: build screen \"Title\" button \"Click\" to \"app.html\"");
            p_leave(P); return NULL;
        }
        Expr *btn = parse_expr(P);
        if (!btn || !p_match_word(P, "to")) {
            say_err_report(P->err, p_peek(P)->span, "Expected 'to' in build screen.", "Write: build screen \"Title\" button \"Click\" to \"app.html\"");
            p_leave(P); return NULL;
        }
        Expr *path = parse_expr(P);
        if (!path || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, 3 * sizeof(Expr *));
        args[0] = title; args[1] = btn; args[2] = path;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = "build screen"; res->as.cmd.args = args; res->as.cmd.arg_count = 3;
    } else if (p_check_word(P, "log") && p_peek_at(P, 1)->kind != TOK_EQ) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        Expr **args = (Expr **)say_arena_alloc(P->arena, sizeof(Expr *));
        args[0] = v;
        res = new_stmt(P, STMT_CMD, t->span);
        res->as.cmd.name = "log"; res->as.cmd.args = args; res->as.cmd.arg_count = 1;
    } else if (p_check_word(P, "clear") && p_peek_at(P, 1)->kind != TOK_EQ) {
        p_advance(P);
        Expr *v = parse_expr(P);
        if (!v || !p_expect_eol(P)) { p_leave(P); return NULL; }
        res = new_stmt(P, STMT_CLEAR, t->span);
        res->as.expr_stmt.value = v;
    } else {
        /* Expression statement OR bare compound assignment (`w += 1`) */
        Expr *e = parse_expr(P);
        if (!e) { p_leave(P); return NULL; }
        const char *cop = NULL;
        if (p_match(P, TOK_PLUSEQ)) cop = "+=";
        else if (p_match(P, TOK_MINUSEQ)) cop = "-=";
        else if (p_match(P, TOK_STAREQ)) cop = "*=";
        else if (p_match(P, TOK_SLASHEQ)) cop = "/=";
        if (cop) {
            Expr *rhs = parse_expr(P);
            if (!rhs || !p_expect_eol(P)) { p_leave(P); return NULL; }
            res = new_stmt(P, STMT_SET, t->span);
            res->as.set.target = e;
            res->as.set.op = cop;
            res->as.set.value = rhs;
        } else {
            if (!p_expect_eol(P)) { p_leave(P); return NULL; }
            res = new_stmt(P, STMT_EXPR, t->span);
            res->as.expr_stmt.value = e;
        }
    }

    p_leave(P);
    return res;
}

bool say_parse(ErrorContext *err, const TokenList *tokens, const SayParserOptions *opts, AstProgram *out) {
    memset(out, 0, sizeof(*out));
    say_arena_init(&out->arena, 16384);

    Parser P;
    memset(&P, 0, sizeof(P));
    P.err = err;
    P.tokens = tokens;
    P.pos = 0;
    P.depth = 0;
    P.max_depth = (opts && opts->max_depth > 0) ? opts->max_depth : SAY_DEFAULT_MAX_PARSE_DEPTH;
    P.arena = &out->arena;

    PtrVec stmts = {0};
    while (!p_at_end(&P)) {
        if (p_match(&P, TOK_NEWLINE)) continue;
        Stmt *st = parse_stmt(&P);
        if (!st || err->had_error) {
            pv_free(&stmts);
            say_ast_program_free(out);
            return false;
        }
        pv_push(&stmts, st);
    }

    out->count = stmts.count;
    out->stmts = pv_to_stmts(&out->arena, &stmts);
    return true;
}
