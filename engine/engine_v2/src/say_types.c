#include "say_types.h"
#include <ctype.h>

static SayType *alloc_type(SayArena *a, TypeKind kind) {
    SayType *t = (SayType *)say_arena_alloc(a, sizeof(SayType));
    memset(t, 0, sizeof(*t));
    t->kind = kind;
    return t;
}

SayType *say_type_prim(SayArena *a, TypeKind kind) {
    return alloc_type(a, kind);
}

SayType *say_type_list(SayArena *a, SayType *elem) {
    SayType *t = alloc_type(a, TY_LIST);
    t->as.list.elem = elem;
    return t;
}

SayType *say_type_map(SayArena *a, SayType *key, SayType *val) {
    SayType *t = alloc_type(a, TY_MAP);
    t->as.map.key = key;
    t->as.map.val = val;
    return t;
}

SayType *say_type_maybe(SayArena *a, SayType *inner) {
    SayType *t = alloc_type(a, TY_MAYBE);
    t->as.maybe.inner = inner;
    return t;
}

SayType *say_type_result(SayArena *a, SayType *ok) {
    SayType *t = alloc_type(a, TY_RESULT);
    t->as.result.ok = ok;
    return t;
}

SayType *say_type_param(SayArena *a, const char *name, size_t len) {
    SayType *t = alloc_type(a, TY_PARAM);
    t->as.named.name = say_arena_strdup_n(a, name, len);
    t->as.named.name_len = len;
    return t;
}

SayType *say_type_named(SayArena *a, const char *name, size_t len) {
    SayType *t = alloc_type(a, TY_INSTANCE);
    t->as.named.name = say_arena_strdup_n(a, name, len);
    t->as.named.name_len = len;
    return t;
}

SayType *say_type_func(SayArena *a, SayType **params, size_t param_count,
                       size_t min_arity, SayType *ret) {
    SayType *t = alloc_type(a, TY_FUNC);
    if (param_count > 0 && params) {
        SayType **cp = (SayType **)say_arena_alloc(a, param_count * sizeof(SayType *));
        memcpy(cp, params, param_count * sizeof(SayType *));
        t->as.func.params = cp;
    }
    t->as.func.param_count = param_count;
    t->as.func.min_arity = min_arity;
    t->as.func.ret = ret;
    return t;
}

SayType *say_type_union(SayArena *a, SayType **members, size_t count) {
    SayType *t = alloc_type(a, TY_UNION);
    if (count > 0 && members) {
        SayType **cp = (SayType **)say_arena_alloc(a, count * sizeof(SayType *));
        memcpy(cp, members, count * sizeof(SayType *));
        t->as.uni.members = cp;
    }
    t->as.uni.count = count;
    return t;
}

bool say_type_is_generic_param_name(const char *name, size_t len) {
    return len == 1 && name && name[0] >= 'A' && name[0] <= 'Z';
}

/* ---------- Recursive-descent Type Expression Parser ---------- */

typedef struct {
    SayArena     *arena;
    const char   *src;
    size_t        len;
    size_t        pos;
    int           depth;
    SourceSpan    span;
    ErrorContext *err;
} TypeParser;

static void tp_ws(TypeParser *tp) {
    while (tp->pos < tp->len &&
           (tp->src[tp->pos] == ' ' || tp->src[tp->pos] == '\t' ||
            tp->src[tp->pos] == '\r' || tp->src[tp->pos] == '\n')) {
        tp->pos++;
    }
}

static bool tp_is_ident_char(unsigned char c) {
    return isalnum(c) || c == '_';
}

static bool tp_read_word(TypeParser *tp, const char **out_start, size_t *out_len) {
    tp_ws(tp);
    if (tp->pos >= tp->len) return false;
    size_t start = tp->pos;
    while (tp->pos < tp->len && tp_is_ident_char((unsigned char)tp->src[tp->pos])) {
        tp->pos++;
    }
    if (tp->pos == start) return false;
    *out_start = tp->src + start;
    *out_len = tp->pos - start;
    return true;
}

static bool tp_peek_word_eq(TypeParser *tp, const char *kw) {
    size_t saved = tp->pos;
    const char *w = NULL;
    size_t wl = 0;
    bool ok = tp_read_word(tp, &w, &wl);
    tp->pos = saved;
    if (!ok) return false;
    size_t kl = strlen(kw);
    return wl == kl && memcmp(w, kw, kl) == 0;
}

static bool tp_match_word(TypeParser *tp, const char *kw) {
    if (!tp_peek_word_eq(tp, kw)) return false;
    const char *w = NULL;
    size_t wl = 0;
    (void)tp_read_word(tp, &w, &wl);
    return true;
}

static bool tp_word_is(const char *w, size_t wl, const char *kw) {
    size_t kl = strlen(kw);
    return wl == kl && memcmp(w, kw, kl) == 0;
}

static SayType *tp_parse_expr(TypeParser *tp);

static SayType *tp_parse_primary(TypeParser *tp) {
    tp_ws(tp);
    if (++tp->depth > SAY_MAX_TYPE_DEPTH) {
        if (tp->err) {
            say_err_report(tp->err, tp->span,
                           "Type expression is nested too deeply.",
                           "Simplify nested generic/maybe types (max depth 32).");
        }
        tp->depth--;
        return NULL;
    }

    const char *w = NULL;
    size_t wl = 0;
    if (!tp_read_word(tp, &w, &wl)) {
        if (tp->err) {
            say_err_report(tp->err, tp->span,
                           "Expected a type name.",
                           "Examples: number, text, bool, list of number, maybe text.");
        }
        tp->depth--;
        return NULL;
    }

    SayType *res = NULL;
    if (tp_word_is(w, wl, "number"))       res = say_type_prim(tp->arena, TY_NUMBER);
    else if (tp_word_is(w, wl, "text"))    res = say_type_prim(tp->arena, TY_TEXT);
    else if (tp_word_is(w, wl, "bool"))    res = say_type_prim(tp->arena, TY_BOOL);
    else if (tp_word_is(w, wl, "nothing")) res = say_type_prim(tp->arena, TY_NOTHING);
    else if (tp_word_is(w, wl, "error"))   res = say_type_prim(tp->arena, TY_ERROR);
    else if (tp_word_is(w, wl, "any"))     res = say_type_prim(tp->arena, TY_ANY);
    else if (tp_word_is(w, wl, "maybe")) {
        SayType *inner = tp_parse_primary(tp);
        if (!inner) { tp->depth--; return NULL; }
        res = say_type_maybe(tp->arena, inner);
    } else if (tp_word_is(w, wl, "list")) {
        if (!tp_match_word(tp, "of")) {
            if (tp->err) {
                say_err_report(tp->err, tp->span,
                               "Expected 'of' after 'list' in type annotation.",
                               "Write: list of number");
            }
            tp->depth--;
            return NULL;
        }
        SayType *elem = tp_parse_primary(tp);
        if (!elem) { tp->depth--; return NULL; }
        res = say_type_list(tp->arena, elem);
    } else if (tp_word_is(w, wl, "map")) {
        if (!tp_match_word(tp, "of")) {
            if (tp->err) {
                say_err_report(tp->err, tp->span,
                               "Expected 'of' after 'map' in type annotation.",
                               "Write: map of text to number");
            }
            tp->depth--;
            return NULL;
        }
        SayType *key = tp_parse_primary(tp);
        if (!key) { tp->depth--; return NULL; }
        if (!tp_match_word(tp, "to")) {
            if (tp->err) {
                say_err_report(tp->err, tp->span,
                               "Expected 'to' in map type annotation.",
                               "Write: map of text to number");
            }
            tp->depth--;
            return NULL;
        }
        SayType *val = tp_parse_primary(tp);
        if (!val) { tp->depth--; return NULL; }
        res = say_type_map(tp->arena, key, val);
    } else if (say_type_is_generic_param_name(w, wl)) {
        res = say_type_param(tp->arena, w, wl);
    } else {
        res = say_type_named(tp->arena, w, wl);
    }

    tp->depth--;
    return res;
}

static SayType *tp_parse_expr(TypeParser *tp) {
    SayType *base = tp_parse_primary(tp);
    if (!base) return NULL;

    if (tp_match_word(tp, "or")) {
        if (!tp_match_word(tp, "error")) {
            if (tp->err) {
                say_err_report(tp->err, tp->span,
                               "Expected 'error' after 'or' in result type.",
                               "Write: -> number or error");
            }
            return NULL;
        }
        return say_type_result(tp->arena, base);
    }
    return base;
}

bool say_type_parse_str(SayArena *a, const char *src, size_t len,
                        SourceSpan span, ErrorContext *err, SayType **out) {
    TypeParser tp;
    memset(&tp, 0, sizeof(tp));
    tp.arena = a;
    tp.src = src ? src : "";
    tp.len = len;
    tp.span = span;
    tp.err = err;

    SayType *t = tp_parse_expr(&tp);
    if (!t) return false;
    tp_ws(&tp);
    if (tp.pos < tp.len) {
        if (err) {
            say_err_report(err, span,
                           "Unexpected trailing text in type annotation.",
                           "Examples: number, list of T, map of K to V, maybe T, T or error.");
        }
        return false;
    }
    if (out) *out = t;
    return true;
}

/* ---------- Formatting ---------- */

void say_type_format(const SayType *t, StrBuf *out) {
    if (!t) { sb_append_s(out, "any"); return; }
    switch (t->kind) {
        case TY_ANY:     sb_append_s(out, "any"); break;
        case TY_UNKNOWN: sb_append_s(out, "?"); break;
        case TY_NOTHING: sb_append_s(out, "nothing"); break;
        case TY_BOOL:    sb_append_s(out, "bool"); break;
        case TY_NUMBER:  sb_append_s(out, "number"); break;
        case TY_TEXT:    sb_append_s(out, "text"); break;
        case TY_ERROR:   sb_append_s(out, "error"); break;
        case TY_LIST:
            sb_append_s(out, "list of ");
            say_type_format(t->as.list.elem, out);
            break;
        case TY_MAP:
            sb_append_s(out, "map of ");
            say_type_format(t->as.map.key, out);
            sb_append_s(out, " to ");
            say_type_format(t->as.map.val, out);
            break;
        case TY_MAYBE:
            sb_append_s(out, "maybe ");
            say_type_format(t->as.maybe.inner, out);
            break;
        case TY_RESULT:
            say_type_format(t->as.result.ok, out);
            sb_append_s(out, " or error");
            break;
        case TY_PARAM:
        case TY_INSTANCE:
            sb_append_n(out, t->as.named.name, t->as.named.name_len);
            break;
        case TY_FUNC:
            sb_append_s(out, "task(");
            for (size_t i = 0; i < t->as.func.param_count; i++) {
                if (i > 0) sb_append_s(out, ", ");
                say_type_format(t->as.func.params[i], out);
            }
            sb_append_s(out, ") -> ");
            say_type_format(t->as.func.ret, out);
            break;
        case TY_UNION:
            for (size_t i = 0; i < t->as.uni.count; i++) {
                if (i > 0) sb_append_s(out, " | ");
                say_type_format(t->as.uni.members[i], out);
            }
            break;
    }
}

/* ---------- Equality & Compatibility ---------- */

bool say_type_equal(const SayType *a, const SayType *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
        case TY_ANY:
        case TY_UNKNOWN:
        case TY_NOTHING:
        case TY_BOOL:
        case TY_NUMBER:
        case TY_TEXT:
        case TY_ERROR:
            return true;
        case TY_LIST:
            return say_type_equal(a->as.list.elem, b->as.list.elem);
        case TY_MAP:
            return say_type_equal(a->as.map.key, b->as.map.key) &&
                   say_type_equal(a->as.map.val, b->as.map.val);
        case TY_MAYBE:
            return say_type_equal(a->as.maybe.inner, b->as.maybe.inner);
        case TY_RESULT:
            return say_type_equal(a->as.result.ok, b->as.result.ok);
        case TY_PARAM:
        case TY_INSTANCE:
            return a->as.named.name_len == b->as.named.name_len &&
                   memcmp(a->as.named.name, b->as.named.name, a->as.named.name_len) == 0;
        case TY_FUNC:
            if (a->as.func.param_count != b->as.func.param_count) return false;
            for (size_t i = 0; i < a->as.func.param_count; i++) {
                if (!say_type_equal(a->as.func.params[i], b->as.func.params[i])) return false;
            }
            return say_type_equal(a->as.func.ret, b->as.func.ret);
        case TY_UNION:
            if (a->as.uni.count != b->as.uni.count) return false;
            for (size_t i = 0; i < a->as.uni.count; i++) {
                if (!say_type_equal(a->as.uni.members[i], b->as.uni.members[i])) return false;
            }
            return true;
    }
    return false;
}

bool say_type_compatible(const SayType *expected, const SayType *actual, bool strict) {
    if (!expected || !actual) return true;
    if (expected->kind == TY_ANY || actual->kind == TY_ANY) return true;
    if (expected->kind == TY_UNKNOWN || actual->kind == TY_UNKNOWN) return true;
    if (say_type_equal(expected, actual)) return true;

    /* T and nothing are both assignable to `maybe T` */
    if (expected->kind == TY_MAYBE) {
        if (actual->kind == TY_NOTHING) return true;
        return say_type_compatible(expected->as.maybe.inner, actual, strict);
    }

    /* Passing `maybe T` where `T` is expected is rejected under --strict */
    if (actual->kind == TY_MAYBE && expected->kind != TY_MAYBE) {
        return !strict && say_type_compatible(expected, actual->as.maybe.inner, false);
    }

    /* Result type `T or error` unwraps to `T` when handled (caller checks can_fail separately) */
    if (actual->kind == TY_RESULT) {
        return say_type_compatible(expected, actual->as.result.ok, strict);
    }

    if (expected->kind == TY_LIST && actual->kind == TY_LIST) {
        return say_type_compatible(expected->as.list.elem, actual->as.list.elem, strict);
    }
    if (expected->kind == TY_MAP && actual->kind == TY_MAP) {
        return say_type_compatible(expected->as.map.key, actual->as.map.key, strict) &&
               say_type_compatible(expected->as.map.val, actual->as.map.val, strict);
    }
    return false;
}
