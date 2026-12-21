#include "say_check.h"
#include "say_lexer.h"
#include "say_parser.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- Internal Scope & Blueprint Structures ---------- */

typedef struct ScopeEntry {
    const char *name;
    size_t      name_len;
    SayType    *type;
    bool        is_const;
    size_t      sym_idx;
} ScopeEntry;

typedef struct Scope {
    struct Scope *parent;
    ScopeEntry   *entries;
    size_t        count;
    size_t        cap;
} Scope;

typedef struct {
    const char *name;
    size_t      name_len;
    const char *parent_name;
    size_t      parent_len;
    const Stmt *stmt;
    size_t      sym_idx;
} BlueprintInfo;

typedef struct {
    const char *name;
    size_t      name_len;
    const Stmt *stmt;
    SayType    *sig;
    bool        can_fail;
    bool        inferred;
    size_t      sym_idx;
} TaskInfo;

typedef struct {
    const char *path;
    AstProgram  prog;
    bool        owns_prog;
    uint16_t    file_id;
} LoadedFile;

typedef struct {
    const SayCheckOptions *opts;
    ErrorContext          *err;
    SayCheckResult        *res;

    LoadedFile    files[SAY_CHECK_MAX_FILES];
    size_t        file_count;

    BlueprintInfo *blueprints;
    size_t         bp_count;
    size_t         bp_cap;

    TaskInfo      *tasks;
    size_t         task_count;
    size_t         task_cap;

    Scope         *global_scope;
    Scope         *cur_scope;

    /* Current enclosing task context */
    bool           in_task;
    bool           cur_task_can_fail;
    SayType       *cur_task_ret_ann;
    SayType       *cur_task_inferred_ret;
    bool           cur_task_has_return;

    int            try_depth;
    const char    *cur_file_name;
} Checker;

/* ---------- Diagnostics ---------- */

static void ck_diag(Checker *ck, SourceSpan span, bool is_error,
                    const char *msg, const char *hint) {
    if (ck->res->diag_count >= SAY_CHECK_MAX_DIAGS) return;
    /* Deduplicate identical diagnostics at the same source location. */
    for (size_t i = 0; i < ck->res->diag_count; i++) {
        const SayDiag *prev = &ck->res->diags[i];
        if (prev->span.file_id == span.file_id &&
            prev->span.line == span.line &&
            prev->is_error == is_error &&
            prev->message && strcmp(prev->message, msg) == 0) {
            return;
        }
    }
    if (ck->res->diag_count == ck->res->diag_cap) {
        size_t nc = ck->res->diag_cap ? ck->res->diag_cap * 2 : 16;
        ck->res->diags = (SayDiag *)say_xrealloc(ck->res->diags, nc * sizeof(SayDiag));
        ck->res->diag_cap = nc;
    }
    SayDiag *d = &ck->res->diags[ck->res->diag_count++];
    d->span = span;
    const char *raw_fn = (span.file_id < ck->err->file_count && ck->err->files[span.file_id].name)
        ? ck->err->files[span.file_id].name : ck->cur_file_name;
    d->file_name = raw_fn ? say_arena_strdup_n(&ck->res->arena, raw_fn, strlen(raw_fn)) : NULL;
    d->message = say_arena_strdup_n(&ck->res->arena, msg, strlen(msg));
    d->hint = hint ? say_arena_strdup_n(&ck->res->arena, hint, strlen(hint)) : NULL;
    d->is_error = is_error;
    if (is_error) ck->res->error_count++;
    else ck->res->warn_count++;

    if (ck->opts->print_diags && !ck->opts->json_out) {
        bool saved_had = ck->err->had_error;
        say_err_report(ck->err, span, msg, hint);
        ck->err->had_error = saved_had;
    }
}

/* ---------- Symbol Index ---------- */

static size_t ck_add_sym(Checker *ck, const char *name, size_t len, SaySymKind kind,
                         SayType *type, SourceSpan span, bool can_fail) {
    if (ck->res->sym_count == ck->res->sym_cap) {
        size_t nc = ck->res->sym_cap ? ck->res->sym_cap * 2 : 32;
        ck->res->symbols = (SaySymbol *)say_xrealloc(ck->res->symbols, nc * sizeof(SaySymbol));
        ck->res->sym_cap = nc;
    }
    size_t idx = ck->res->sym_count++;
    SaySymbol *sym = &ck->res->symbols[idx];
    sym->name = say_arena_strdup_n(&ck->res->arena, name, len);
    sym->name_len = len;
    sym->kind = kind;
    sym->type = type;
    sym->decl_span = span;
    const char *raw_sfn = (span.file_id < ck->err->file_count && ck->err->files[span.file_id].name)
        ? ck->err->files[span.file_id].name : ck->cur_file_name;
    sym->file_name = raw_sfn ? say_arena_strdup_n(&ck->res->arena, raw_sfn, strlen(raw_sfn)) : NULL;
    sym->can_fail = can_fail;
    return idx;
}

static void ck_add_ref(Checker *ck, SourceSpan span, size_t sym_idx) {
    if (ck->res->ref_count == ck->res->ref_cap) {
        size_t nc = ck->res->ref_cap ? ck->res->ref_cap * 2 : 64;
        ck->res->refs = (SayRef *)say_xrealloc(ck->res->refs, nc * sizeof(SayRef));
        ck->res->ref_cap = nc;
    }
    ck->res->refs[ck->res->ref_count].span = span;
    ck->res->refs[ck->res->ref_count].sym_idx = sym_idx;
    ck->res->ref_count++;
}

/* ---------- Scopes ---------- */

static Scope *scope_push(Checker *ck) {
    Scope *sc = (Scope *)say_xcalloc(1, sizeof(Scope));
    sc->parent = ck->cur_scope;
    ck->cur_scope = sc;
    return sc;
}

static void scope_pop(Checker *ck) {
    if (!ck->cur_scope) return;
    Scope *old = ck->cur_scope;
    ck->cur_scope = old->parent;
    free(old->entries);
    free(old);
}

static void scope_set(Scope *sc, const char *name, size_t len, SayType *type, bool is_const, size_t sym_idx) {
    for (size_t i = 0; i < sc->count; i++) {
        if (sc->entries[i].name_len == len && memcmp(sc->entries[i].name, name, len) == 0) {
            sc->entries[i].type = type;
            return;
        }
    }
    if (sc->count == sc->cap) {
        size_t nc = sc->cap ? sc->cap * 2 : 16;
        sc->entries = (ScopeEntry *)say_xrealloc(sc->entries, nc * sizeof(ScopeEntry));
        sc->cap = nc;
    }
    sc->entries[sc->count].name = name;
    sc->entries[sc->count].name_len = len;
    sc->entries[sc->count].type = type;
    sc->entries[sc->count].is_const = is_const;
    sc->entries[sc->count].sym_idx = sym_idx;
    sc->count++;
}

static ScopeEntry *scope_find(Scope *sc, const char *name, size_t len) {
    for (Scope *s = sc; s; s = s->parent) {
        for (size_t i = s->count; i > 0; i--) {
            ScopeEntry *e = &s->entries[i - 1];
            if (e->name_len == len && memcmp(e->name, name, len) == 0) return e;
        }
    }
    return NULL;
}

static Scope *scope_clone(Checker *ck, const Scope *src) {
    (void)ck;
    Scope *sc = (Scope *)say_xcalloc(1, sizeof(Scope));
    sc->parent = src->parent;
    if (src->count > 0) {
        sc->entries = (ScopeEntry *)say_xmalloc(src->count * sizeof(ScopeEntry));
        memcpy(sc->entries, src->entries, src->count * sizeof(ScopeEntry));
        sc->count = src->count;
        sc->cap = src->count;
    }
    return sc;
}

/* ---------- Helpers ---------- */

static BlueprintInfo *find_blueprint(Checker *ck, const char *name, size_t len) {
    for (size_t i = 0; i < ck->bp_count; i++) {
        if (ck->blueprints[i].name_len == len && memcmp(ck->blueprints[i].name, name, len) == 0)
            return &ck->blueprints[i];
    }
    return NULL;
}

static TaskInfo *find_task(Checker *ck, const char *name, size_t len) {
    for (size_t i = 0; i < ck->task_count; i++) {
        if (ck->tasks[i].name_len == len && memcmp(ck->tasks[i].name, name, len) == 0)
            return &ck->tasks[i];
    }
    return NULL;
}

static bool has_generic_collision(Checker *ck, const SayType *t, SourceSpan span) {
    if (!t) return false;
    if (t->kind == TY_PARAM) {
        if (find_blueprint(ck, t->as.named.name, t->as.named.name_len)) {
            char msg[160], hint[200];
            snprintf(msg, sizeof(msg),
                     "Blueprint '%.*s' conflicts with generic type parameter '%.*s'.",
                     (int)t->as.named.name_len, t->as.named.name,
                     (int)t->as.named.name_len, t->as.named.name);
            snprintf(hint, sizeof(hint),
                     "Rename blueprint '%.*s' to a multi-letter name (single uppercase letters A-Z are generic type parameters).",
                     (int)t->as.named.name_len, t->as.named.name);
            ck_diag(ck, span, true, msg, hint);
            return true;
        }
        return false;
    }
    if (t->kind == TY_LIST) return has_generic_collision(ck, t->as.list.elem, span);
    if (t->kind == TY_MAP)
        return has_generic_collision(ck, t->as.map.key, span) ||
               has_generic_collision(ck, t->as.map.val, span);
    if (t->kind == TY_MAYBE) return has_generic_collision(ck, t->as.maybe.inner, span);
    if (t->kind == TY_RESULT) return has_generic_collision(ck, t->as.result.ok, span);
    return false;
}

static SayType *parse_ann(Checker *ck, const char *ann, size_t len, SourceSpan span) {
    if (!ann || len == 0) return say_type_prim(&ck->res->arena, TY_ANY);
    ErrorContext tmp;
    say_err_init(&tmp);
    tmp.suppress_output = true;
    SayType *t = NULL;
    bool ok = say_type_parse_str(&ck->res->arena, ann, len, span, &tmp, &t);
    if (!ok) {
        ck_diag(ck, span, true,
                tmp.last_error[0] ? tmp.last_error : "Invalid type annotation.",
                "Examples: number, text, list of T, map of K to V, maybe T, T or error.");
        say_err_free(&tmp);
        return say_type_prim(&ck->res->arena, TY_ANY);
    }
    say_err_free(&tmp);
    (void)has_generic_collision(ck, t, span);
    return t;
}

static SayType *unify_types(SayArena *a, SayType *x, SayType *y) {
    if (!x || x->kind == TY_UNKNOWN) return y;
    if (!y || y->kind == TY_UNKNOWN) return x;
    if (x->kind == TY_ANY || y->kind == TY_ANY) return say_type_prim(a, TY_ANY);
    if (say_type_equal(x, y)) return x;

    /* T + nothing -> maybe T */
    if (x->kind == TY_NOTHING && y->kind != TY_NOTHING)
        return (y->kind == TY_MAYBE) ? y : say_type_maybe(a, y);
    if (y->kind == TY_NOTHING && x->kind != TY_NOTHING)
        return (x->kind == TY_MAYBE) ? x : say_type_maybe(a, x);

    if (x->kind == TY_MAYBE && say_type_equal(x->as.maybe.inner, y)) return x;
    if (y->kind == TY_MAYBE && say_type_equal(y->as.maybe.inner, x)) return y;

    if (x->kind == TY_LIST && y->kind == TY_LIST)
        return say_type_list(a, unify_types(a, x->as.list.elem, y->as.list.elem));
    if (x->kind == TY_MAP && y->kind == TY_MAP)
        return say_type_map(a, unify_types(a, x->as.map.key, y->as.map.key),
                               unify_types(a, x->as.map.val, y->as.map.val));
    return say_type_prim(a, TY_ANY);
}

/* Generic substitution map (up to 16 type parameters per call site) */
typedef struct {
    const char *name;
    SayType    *bound;
} TypeSub;

static void bind_type_param(const SayType *pat, SayType *arg, TypeSub *subs, size_t *nsub) {
    if (!pat || !arg) return;
    if (pat->kind == TY_PARAM) {
        for (size_t i = 0; i < *nsub; i++) {
            if (subs[i].name && strcmp(subs[i].name, pat->as.named.name) == 0) return;
        }
        if (*nsub < 16) {
            subs[*nsub].name = pat->as.named.name;
            subs[*nsub].bound = arg;
            (*nsub)++;
        }
        return;
    }
    if (pat->kind == TY_LIST && arg->kind == TY_LIST)
        bind_type_param(pat->as.list.elem, arg->as.list.elem, subs, nsub);
    else if (pat->kind == TY_MAP && arg->kind == TY_MAP) {
        bind_type_param(pat->as.map.key, arg->as.map.key, subs, nsub);
        bind_type_param(pat->as.map.val, arg->as.map.val, subs, nsub);
    } else if (pat->kind == TY_MAYBE && arg->kind == TY_MAYBE)
        bind_type_param(pat->as.maybe.inner, arg->as.maybe.inner, subs, nsub);
}

static SayType *subst_type(SayArena *a, const SayType *t, const TypeSub *subs, size_t nsub) {
    if (!t || nsub == 0) return (SayType *)t;
    if (t->kind == TY_PARAM) {
        for (size_t i = 0; i < nsub; i++) {
            if (subs[i].name && strcmp(subs[i].name, t->as.named.name) == 0)
                return subs[i].bound;
        }
        return (SayType *)t;
    }
    if (t->kind == TY_LIST) return say_type_list(a, subst_type(a, t->as.list.elem, subs, nsub));
    if (t->kind == TY_MAP)
        return say_type_map(a, subst_type(a, t->as.map.key, subs, nsub),
                               subst_type(a, t->as.map.val, subs, nsub));
    if (t->kind == TY_MAYBE) return say_type_maybe(a, subst_type(a, t->as.maybe.inner, subs, nsub));
    if (t->kind == TY_RESULT) return say_type_result(a, subst_type(a, t->as.result.ok, subs, nsub));
    return (SayType *)t;
}

static void check_mismatch(Checker *ck, const SayType *exp, const SayType *got,
                           SourceSpan span, const char *ctx, const char *hint_override) {
    if (!say_type_compatible(exp, got, ck->opts->strict)) {
        StrBuf es, gs;
        sb_init(&es); sb_init(&gs);
        say_type_format(exp, &es);
        say_type_format(got, &gs);
        char msg[256];
        snprintf(msg, sizeof(msg), "%s: expected %s, got %s.",
                 ctx, es.data ? es.data : "any", gs.data ? gs.data : "any");
        const char *hint = hint_override;
        if (!hint && got && got->kind == TY_MAYBE && (!exp || exp->kind != TY_MAYBE)) {
            hint = "Check `if value is not nothing:` before using it.";
        }
        ck_diag(ck, span, true, msg, hint);
        sb_free(&es); sb_free(&gs);
    }
}

/* ---------- Expression & Statement Checking ---------- */

static SayType *check_expr(Checker *ck, const Expr *e);
static void check_stmt(Checker *ck, const Stmt *s);

static bool is_nothing_check(const Expr *cond, const char **out_var, size_t *out_len, bool *is_negated) {
    if (!cond) return false;
    if (cond->kind == EXPR_POSTFIX && cond->as.postfix.target &&
        cond->as.postfix.target->kind == EXPR_VAR &&
        strcmp(cond->as.postfix.op, "is nothing") == 0) {
        *out_var = cond->as.postfix.target->as.var.name;
        *out_len = cond->as.postfix.target->as.var.len;
        *is_negated = false;
        return true;
    }
    if (cond->kind == EXPR_BINARY && cond->as.binary.left && cond->as.binary.right &&
        cond->as.binary.left->kind == EXPR_VAR &&
        cond->as.binary.right->kind == EXPR_NOTHING) {
        if (strcmp(cond->as.binary.op, "is not") == 0) {
            *out_var = cond->as.binary.left->as.var.name;
            *out_len = cond->as.binary.left->as.var.len;
            *is_negated = true;
            return true;
        }
        if (strcmp(cond->as.binary.op, "equals") == 0) {
            *out_var = cond->as.binary.left->as.var.name;
            *out_len = cond->as.binary.left->as.var.len;
            *is_negated = false;
            return true;
        }
    }
    return false;
}

static bool block_always_exits(Stmt *const *body, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (body[i]->kind == STMT_RETURN || body[i]->kind == STMT_FAIL) return true;
    }
    return false;
}

static void narrow_var(Checker *ck, const char *name, size_t len) {
    ScopeEntry *e = scope_find(ck->cur_scope, name, len);
    if (e && e->type && e->type->kind == TY_MAYBE) {
        scope_set(ck->cur_scope, e->name, e->name_len, e->type->as.maybe.inner, e->is_const, e->sym_idx);
    }
}

static SayType *check_expr(Checker *ck, const Expr *e) {
    if (!e) return say_type_prim(&ck->res->arena, TY_ANY);
    SayArena *a = &ck->res->arena;
    switch (e->kind) {
        case EXPR_NOTHING: return say_type_prim(a, TY_NOTHING);
        case EXPR_BOOL:    return say_type_prim(a, TY_BOOL);
        case EXPR_NUMBER:  return say_type_prim(a, TY_NUMBER);
        case EXPR_STRING:  return say_type_prim(a, TY_TEXT);
        case EXPR_INTERP:
            for (size_t i = 0; i < e->as.interp.count; i++) check_expr(ck, e->as.interp.parts[i]);
            return say_type_prim(a, TY_TEXT);
        case EXPR_VAR: {
            ScopeEntry *se = scope_find(ck->cur_scope, e->as.var.name, e->as.var.len);
            if (se) {
                ck_add_ref(ck, e->span, se->sym_idx);
                return se->type;
            }
            TaskInfo *ti = find_task(ck, e->as.var.name, e->as.var.len);
            if (ti) {
                ck_add_ref(ck, e->span, ti->sym_idx);
                return ti->sig;
            }
            BlueprintInfo *bi = find_blueprint(ck, e->as.var.name, e->as.var.len);
            if (bi) {
                ck_add_ref(ck, e->span, bi->sym_idx);
                return say_type_named(a, bi->name, bi->name_len);
            }
            return say_type_prim(a, TY_ANY);
        }
        case EXPR_LIST: {
            SayType *elem = say_type_prim(a, TY_UNKNOWN);
            for (size_t i = 0; i < e->as.list.count; i++) {
                SayType *it = check_expr(ck, e->as.list.items[i]);
                elem = unify_types(a, elem, it);
            }
            if (elem->kind == TY_UNKNOWN) elem = say_type_prim(a, TY_ANY);
            return say_type_list(a, elem);
        }
        case EXPR_MAP: {
            SayType *kt = say_type_prim(a, TY_UNKNOWN);
            SayType *vt = say_type_prim(a, TY_UNKNOWN);
            for (size_t i = 0; i < e->as.map.count; i++) {
                kt = unify_types(a, kt, check_expr(ck, e->as.map.entries[i].key));
                vt = unify_types(a, vt, check_expr(ck, e->as.map.entries[i].value));
            }
            if (kt->kind == TY_UNKNOWN) kt = say_type_prim(a, TY_TEXT);
            if (vt->kind == TY_UNKNOWN) vt = say_type_prim(a, TY_ANY);
            return say_type_map(a, kt, vt);
        }
        case EXPR_UNARY: {
            SayType *rt = check_expr(ck, e->as.unary.right);
            if (strcmp(e->as.unary.op, "not") == 0) return say_type_prim(a, TY_BOOL);
            if (ck->opts->strict && rt->kind == TY_MAYBE) {
                ck_diag(ck, e->span, true,
                        "Cannot apply unary operator to a 'maybe' value without checking it.",
                        "Check `if value is not nothing:` first.");
            }
            return say_type_prim(a, TY_NUMBER);
        }
        case EXPR_BINARY: {
            SayType *lt = check_expr(ck, e->as.binary.left);
            SayType *rt = check_expr(ck, e->as.binary.right);
            const char *op = e->as.binary.op;
            if (strcmp(op, "equals") == 0 || strcmp(op, "is not") == 0 ||
                strcmp(op, "is less than") == 0 || strcmp(op, "is at most") == 0 ||
                strcmp(op, "is greater than") == 0 || strcmp(op, "is at least") == 0 ||
                strcmp(op, "is same as") == 0 || strcmp(op, "is not same as") == 0 ||
                strcmp(op, "in") == 0 || strcmp(op, "not in") == 0 ||
                strcmp(op, "matches") == 0 || strcmp(op, "secure equals") == 0 ||
                strcmp(op, "and") == 0 || strcmp(op, "or") == 0) {
                return say_type_prim(a, TY_BOOL);
            }
            if (ck->opts->strict) {
                if (lt->kind == TY_MAYBE || rt->kind == TY_MAYBE) {
                    ck_diag(ck, e->span, true,
                            "Cannot use a 'maybe' value directly in an operation.",
                            "Check `if value is not nothing:` before using it.");
                }
            }
            if (strcmp(op, "+") == 0 && (lt->kind == TY_TEXT || rt->kind == TY_TEXT))
                return say_type_prim(a, TY_TEXT);
            return say_type_prim(a, TY_NUMBER);
        }
        case EXPR_TERNARY: {
            check_expr(ck, e->as.ternary.cond);
            SayType *t1 = check_expr(ck, e->as.ternary.then_expr);
            SayType *t2 = check_expr(ck, e->as.ternary.else_expr);
            return unify_types(a, t1, t2);
        }
        case EXPR_POSTFIX:
            check_expr(ck, e->as.postfix.target);
            return say_type_prim(a, TY_BOOL);
        case EXPR_INDEX: {
            SayType *bt = check_expr(ck, e->as.index.base);
            check_expr(ck, e->as.index.index);
            if (ck->opts->strict && bt->kind == TY_MAYBE) {
                ck_diag(ck, e->span, true,
                        "Cannot index a 'maybe' value without checking it.",
                        "Check `if value is not nothing:` first.");
            }
            if (bt->kind == TY_LIST) return bt->as.list.elem;
            if (bt->kind == TY_MAP) return bt->as.map.val;
            if (bt->kind == TY_TEXT) return say_type_prim(a, TY_TEXT);
            return say_type_prim(a, TY_ANY);
        }
        case EXPR_SLICE: {
            SayType *bt = check_expr(ck, e->as.slice.base);
            check_expr(ck, e->as.slice.start);
            check_expr(ck, e->as.slice.end);
            return bt;
        }
        case EXPR_MEMBER: {
            SayType *bt = check_expr(ck, e->as.member.base);
            if (ck->opts->strict && bt->kind == TY_MAYBE) {
                ck_diag(ck, e->span, true,
                        "Cannot access a property on a 'maybe' value without checking it.",
                        "Check `if value is not nothing:` before accessing properties.");
            }
            if (bt->kind == TY_MAP) return bt->as.map.val;
            if (bt->kind == TY_INSTANCE) {
                BlueprintInfo *bi = find_blueprint(ck, bt->as.named.name, bt->as.named.name_len);
                if (bi && bi->stmt && bi->stmt->kind == STMT_BLUEPRINT) {
                    for (size_t i = 0; i < bi->stmt->as.blueprint.param_count; i++) {
                        const AstParam *p = &bi->stmt->as.blueprint.params[i];
                        if (p->name_len == e->as.member.name_len &&
                            memcmp(p->name, e->as.member.name, p->name_len) == 0) {
                            return parse_ann(ck, p->type_ann, p->type_ann_len, p->span);
                        }
                    }
                }
            }
            return say_type_prim(a, TY_ANY);
        }
        case EXPR_NEW: {
            BlueprintInfo *bi = find_blueprint(ck, e->as.new_obj.class_name, e->as.new_obj.class_len);
            if (bi) ck_add_ref(ck, e->span, bi->sym_idx);
            for (size_t i = 0; i < e->as.new_obj.arg_count; i++) {
                SayType *at = check_expr(ck, e->as.new_obj.args[i]);
                if (bi && bi->stmt && bi->stmt->kind == STMT_BLUEPRINT &&
                    i < bi->stmt->as.blueprint.param_count) {
                    const AstParam *p = &bi->stmt->as.blueprint.params[i];
                    if (p->type_ann) {
                        SayType *pt = parse_ann(ck, p->type_ann, p->type_ann_len, p->span);
                        check_mismatch(ck, pt, at, e->as.new_obj.args[i]->span,
                                       "Blueprint argument type mismatch", NULL);
                    }
                }
            }
            return say_type_named(a, e->as.new_obj.class_name, e->as.new_obj.class_len);
        }
        case EXPR_CALL: {
            TaskInfo *ti = NULL;
            if (e->as.call.callee->kind == EXPR_VAR) {
                ti = find_task(ck, e->as.call.callee->as.var.name, e->as.call.callee->as.var.len);
                if (ti) ck_add_ref(ck, e->as.call.callee->span, ti->sym_idx);
            } else {
                check_expr(ck, e->as.call.callee);
            }

            TypeSub subs[16];
            size_t nsub = 0;
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                SayType *at = check_expr(ck, e->as.call.args[i]);
                if (ti && ti->sig && ti->sig->kind == TY_FUNC && i < ti->sig->as.func.param_count) {
                    SayType *pt = ti->sig->as.func.params[i];
                    bind_type_param(pt, at, subs, &nsub);
                    SayType *exp = subst_type(a, pt, subs, nsub);
                    /* In non-strict mode, only check against explicit annotations */
                    bool has_explicit = (ti->stmt && ti->stmt->kind == STMT_TASK_DEF &&
                                         i < ti->stmt->as.task_def.param_count &&
                                         ti->stmt->as.task_def.params[i].type_ann != NULL);
                    if (ck->opts->strict || has_explicit) {
                        check_mismatch(ck, exp, at, e->as.call.args[i]->span,
                                       "Argument type mismatch", NULL);
                    }
                }
            }
            if (ti && ti->sig && ti->sig->kind == TY_FUNC) {
                /* Rule 2: `T or error` means "this task can fail" */
                if (ti->can_fail && ck->opts->strict && ck->try_depth == 0 && !ck->cur_task_can_fail) {
                    char msg[200];
                    snprintf(msg, sizeof(msg),
                             "Task '%.*s' can fail (returns ... or error), but the error is not handled.",
                             (int)ti->name_len, ti->name);
                    ck_diag(ck, e->span, true, msg,
                            "Wrap this call in `try:` / `if it fails as reason:` or declare `-> ... or error` on the calling task.");
                }
                SayType *ret = ti->sig->as.func.ret;
                if (ret && ret->kind == TY_RESULT) ret = ret->as.result.ok;
                return subst_type(a, ret, subs, nsub);
            }
            return say_type_prim(a, TY_ANY);
        }
        case EXPR_BUILTIN: {
            for (size_t i = 0; i < e->as.builtin.arg_count; i++) check_expr(ck, e->as.builtin.args[i]);
            const char *bn = e->as.builtin.name;
            if (strcmp(bn, "length of") == 0 || strcmp(bn, "sum of") == 0 ||
                strcmp(bn, "average of") == 0 || strcmp(bn, "median of") == 0 ||
                strcmp(bn, "std dev of") == 0 || strcmp(bn, "sqrt") == 0 ||
                strcmp(bn, "floor") == 0 || strcmp(bn, "ceil") == 0 ||
                strcmp(bn, "abs") == 0 || strcmp(bn, "round") == 0 ||
                strcmp(bn, "as number") == 0 || strcmp(bn, "random") == 0 ||
                strcmp(bn, "current year") == 0) {
                return say_type_prim(a, TY_NUMBER);
            }
            if (strcmp(bn, "upper") == 0 || strcmp(bn, "lower") == 0 ||
                strcmp(bn, "trim") == 0 || strcmp(bn, "join") == 0 ||
                strcmp(bn, "replace") == 0 || strcmp(bn, "type of") == 0 ||
                strcmp(bn, "as text") == 0 || strcmp(bn, "to json") == 0 ||
                strcmp(bn, "sha256") == 0 || strcmp(bn, "hash password") == 0 ||
                strcmp(bn, "secure token") == 0 || strcmp(bn, "escape html") == 0 ||
                strcmp(bn, "read") == 0 || strcmp(bn, "ask") == 0) {
                return say_type_prim(a, TY_TEXT);
            }
            if (strcmp(bn, "as bool") == 0 || strcmp(bn, "file exists") == 0 ||
                strcmp(bn, "verify password") == 0 || strcmp(bn, "matches") == 0 ||
                strcmp(bn, "secure equals") == 0) {
                return say_type_prim(a, TY_BOOL);
            }
            if (strcmp(bn, "split") == 0) return say_type_list(a, say_type_prim(a, TY_TEXT));
            if (strcmp(bn, "range") == 0) return say_type_list(a, say_type_prim(a, TY_NUMBER));
            if (strcmp(bn, "ask number") == 0) return say_type_prim(a, TY_NUMBER);
            return say_type_prim(a, TY_ANY);
        }
    }
    return say_type_prim(a, TY_ANY);
}

static void check_block(Checker *ck, Stmt *const *stmts, size_t count) {
    for (size_t i = 0; i < count; i++) {
        check_stmt(ck, stmts[i]);
    }
}

static void check_stmt(Checker *ck, const Stmt *s) {
    if (!s) return;
    SayArena *a = &ck->res->arena;
    switch (s->kind) {
        case STMT_NOOP:
        case STMT_STOP:
        case STMT_SKIP:
            break;
        case STMT_SHOW:
        case STMT_EXPR:
        case STMT_CHECK:
        case STMT_CLEAR:
            check_expr(ck, s->as.expr_stmt.value);
            break;
        case STMT_FAIL:
            check_expr(ck, s->as.expr_stmt.value);
            if (ck->opts->strict && ck->in_task && ck->try_depth == 0 && !ck->cur_task_can_fail) {
                ck_diag(ck, s->span, true,
                        "This task uses 'fail', so it must declare '-> ... or error'.",
                        "Add `or error` to the task return type or wrap `fail` in `try:`.");
            }
            break;
        case STMT_KEEP: {
            SayType *vt = check_expr(ck, s->as.keep.value);
            SayType *final_t = vt;
            if (s->as.keep.type_ann) {
                SayType *ann = parse_ann(ck, s->as.keep.type_ann, s->as.keep.type_ann_len, s->span);
                check_mismatch(ck, ann, vt, s->as.keep.value->span,
                               "Constant type mismatch", NULL);
                final_t = ann;
            }
            size_t sym = ck_add_sym(ck, s->as.keep.name, s->as.keep.name_len, SYM_CONST, final_t, s->span, false);
            scope_set(ck->cur_scope, s->as.keep.name, s->as.keep.name_len, final_t, true, sym);
            break;
        }
        case STMT_SET: {
            SayType *vt = check_expr(ck, s->as.set.value);
            if (s->as.set.target && s->as.set.target->kind == EXPR_VAR) {
                const char *vn = s->as.set.target->as.var.name;
                size_t vl = s->as.set.target->as.var.len;
                SayType *final_t = vt;
                if (s->as.set.type_ann) {
                    SayType *ann = parse_ann(ck, s->as.set.type_ann, s->as.set.type_ann_len, s->span);
                    check_mismatch(ck, ann, vt, s->as.set.value->span,
                                   "Variable type mismatch", NULL);
                    final_t = ann;
                }
                ScopeEntry *existing = scope_find(ck->cur_scope, vn, vl);
                if (existing) {
                    if (s->as.set.type_ann) {
                        scope_set(ck->cur_scope, existing->name, existing->name_len, final_t, existing->is_const, existing->sym_idx);
                    } else if (ck->opts->strict && existing->type->kind != TY_ANY && vt->kind != TY_ANY &&
                               !say_type_compatible(existing->type, vt, true)) {
                        check_mismatch(ck, existing->type, vt, s->as.set.value->span,
                                       "Variable reassignment type mismatch", NULL);
                    }
                    ck_add_ref(ck, s->as.set.target->span, existing->sym_idx);
                } else {
                    size_t sym = ck_add_sym(ck, vn, vl, SYM_VAR, final_t, s->as.set.target->span, false);
                    scope_set(ck->cur_scope, vn, vl, final_t, false, sym);
                }
            } else {
                check_expr(ck, s->as.set.target);
            }
            break;
        }
        case STMT_IF: {
            for (size_t i = 0; i < s->as.if_stmt.branch_count; i++) {
                const AstIfBranch *br = &s->as.if_stmt.branches[i];
                check_expr(ck, br->cond);

                const char *nvar = NULL;
                size_t nlen = 0;
                bool is_neg = false;
                bool has_guard = is_nothing_check(br->cond, &nvar, &nlen, &is_neg);

                Scope *saved = ck->cur_scope;
                ck->cur_scope = scope_clone(ck, saved);
                if (has_guard && is_neg) narrow_var(ck, nvar, nlen);
                check_block(ck, br->body, br->body_count);
                Scope *after_branch = ck->cur_scope;
                ck->cur_scope = saved;
                free(after_branch->entries);
                free(after_branch);

                /* Early-exit guard: `if x is nothing: give back ...` narrows x after the if */
                if (has_guard && !is_neg && block_always_exits(br->body, br->body_count)) {
                    narrow_var(ck, nvar, nlen);
                }
            }
            if (s->as.if_stmt.else_count > 0) {
                Scope *saved = ck->cur_scope;
                ck->cur_scope = scope_clone(ck, saved);
                /* For `if x is nothing: ... otherwise: ...`, narrow x in otherwise */
                if (s->as.if_stmt.branch_count == 1) {
                    const char *nvar = NULL;
                    size_t nlen = 0;
                    bool is_neg = false;
                    if (is_nothing_check(s->as.if_stmt.branches[0].cond, &nvar, &nlen, &is_neg) && !is_neg) {
                        narrow_var(ck, nvar, nlen);
                    }
                }
                check_block(ck, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
                Scope *after_else = ck->cur_scope;
                ck->cur_scope = saved;
                free(after_else->entries);
                free(after_else);
            }
            break;
        }
        case STMT_MATCH:
            check_expr(ck, s->as.match_stmt.subject);
            for (size_t i = 0; i < s->as.match_stmt.case_count; i++) {
                check_expr(ck, s->as.match_stmt.cases[i].value);
                check_block(ck, s->as.match_stmt.cases[i].body, s->as.match_stmt.cases[i].body_count);
            }
            check_block(ck, s->as.match_stmt.else_body, s->as.match_stmt.else_count);
            break;
        case STMT_REPEAT:
            check_expr(ck, s->as.repeat_stmt.count);
            check_block(ck, s->as.repeat_stmt.body, s->as.repeat_stmt.body_count);
            break;
        case STMT_WHILE:
            check_expr(ck, s->as.while_stmt.cond);
            check_block(ck, s->as.while_stmt.body, s->as.while_stmt.body_count);
            break;
        case STMT_FOR_EACH: {
            SayType *it = check_expr(ck, s->as.for_each.iter);
            SayType *elem = (it->kind == TY_LIST) ? it->as.list.elem : say_type_prim(a, TY_ANY);
            scope_push(ck);
            size_t sym = ck_add_sym(ck, s->as.for_each.var_name, s->as.for_each.var_len, SYM_VAR, elem, s->span, false);
            scope_set(ck->cur_scope, s->as.for_each.var_name, s->as.for_each.var_len, elem, false, sym);
            check_block(ck, s->as.for_each.body, s->as.for_each.body_count);
            scope_pop(ck);
            break;
        }
        case STMT_RETURN: {
            SayType *rt = s->as.ret.value ? check_expr(ck, s->as.ret.value) : say_type_prim(a, TY_NOTHING);
            if (ck->in_task) {
                ck->cur_task_has_return = true;
                if (ck->cur_task_ret_ann) {
                    SayType *exp = (ck->cur_task_ret_ann->kind == TY_RESULT)
                        ? ck->cur_task_ret_ann->as.result.ok : ck->cur_task_ret_ann;
                    check_mismatch(ck, exp, rt, s->span, "Return type mismatch", NULL);
                }
                ck->cur_task_inferred_ret = unify_types(a, ck->cur_task_inferred_ret, rt);
            }
            break;
        }
        case STMT_TRY:
            ck->try_depth++;
            check_block(ck, s->as.try_stmt.try_body, s->as.try_stmt.try_count);
            ck->try_depth--;
            scope_push(ck);
            if (s->as.try_stmt.err_var && s->as.try_stmt.err_var_len > 0) {
                SayType *et = say_type_prim(a, TY_TEXT);
                size_t esym = ck_add_sym(ck, s->as.try_stmt.err_var, s->as.try_stmt.err_var_len, SYM_VAR, et, s->span, false);
                scope_set(ck->cur_scope, s->as.try_stmt.err_var, s->as.try_stmt.err_var_len, et, false, esym);
            }
            check_block(ck, s->as.try_stmt.fail_body, s->as.try_stmt.fail_count);
            scope_pop(ck);
            if (s->as.try_stmt.always_count > 0) {
                check_block(ck, s->as.try_stmt.always_body, s->as.try_stmt.always_count);
            }
            break;
        case STMT_LIST_ADD:
        case STMT_LIST_REMOVE:
            check_expr(ck, s->as.list_op.value);
            check_expr(ck, s->as.list_op.target);
            break;
        case STMT_CMD:
            for (size_t i = 0; i < s->as.cmd.arg_count; i++) check_expr(ck, s->as.cmd.args[i]);
            break;
        case STMT_ROUTE:
            check_expr(ck, s->as.route.path);
            check_block(ck, s->as.route.body, s->as.route.body_count);
            break;
        case STMT_SERVE:
            check_expr(ck, s->as.serve.port);
            if (s->as.serve.max_reqs) check_expr(ck, s->as.serve.max_reqs);
            break;
        case STMT_TASK_DEF:
        case STMT_BLUEPRINT:
        case STMT_USE:
            /* Checked in dedicated Pass 2 task/blueprint walk */
            break;
    }
}

/* ---------- Project Loading (`use` resolution) ---------- */

static char *read_file_text(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)say_xmalloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static bool file_already_loaded(const Checker *ck, const char *path) {
    for (size_t i = 0; i < ck->file_count; i++) {
        if (strcmp(ck->files[i].path, path) == 0) return true;
    }
    return false;
}

static void collect_uses(Checker *ck, const AstProgram *prog, const char *base_dir) {
    for (size_t i = 0; i < prog->count; i++) {
        const Stmt *s = prog->stmts[i];
        if (s->kind != STMT_USE || !s->as.expr_stmt.value ||
            s->as.expr_stmt.value->kind != EXPR_STRING) continue;
        if (ck->file_count >= SAY_CHECK_MAX_FILES) {
            ck_diag(ck, s->span, true, "Too many imported files (max 64).", NULL);
            return;
        }
        const char *rel = s->as.expr_stmt.value->as.str.chars;
        size_t rlen = s->as.expr_stmt.value->as.str.len;
        char full[1024];
        snprintf(full, sizeof(full), "%.*s", (int)rlen, rel);
        FILE *probe = fopen(full, "rb");
        if (!probe && base_dir && base_dir[0]) {
            snprintf(full, sizeof(full), "%s/%.*s", base_dir, (int)rlen, rel);
            probe = fopen(full, "rb");
        }
        if (!probe) {
            ck_diag(ck, s->span, true, "Cannot open imported file.", "Check the file path in `use \"...\"`.");
            continue;
        }
        fclose(probe);
        if (file_already_loaded(ck, full)) continue;

        size_t len = 0;
        char *src = read_file_text(full, &len);
        if (!src) continue;
        uint16_t fid = say_err_add_file(ck->err, full, src, len);
        TokenList tl;
        bool ok = say_lex(ck->err, fid, src, len, &tl);
        AstProgram iprog;
        memset(&iprog, 0, sizeof(iprog));
        if (ok) {
            ok = say_parse(ck->err, &tl, NULL, &iprog);
            say_tokens_free(&tl);
        }
        free(src);
        if (!ok) {
            say_ast_program_free(&iprog);
            continue;
        }
        LoadedFile *lf = &ck->files[ck->file_count++];
        lf->path = say_arena_strdup_n(&ck->res->arena, full, strlen(full));
        lf->prog = iprog;
        lf->owns_prog = true;
        lf->file_id = fid;
        collect_uses(ck, &lf->prog, base_dir);
    }
}

/* ---------- Pass 1 & Pass 2 Drivers ---------- */

static void collect_decls(Checker *ck, const AstProgram *prog, const char *fname) {
    ck->cur_file_name = fname;
    for (size_t i = 0; i < prog->count; i++) {
        const Stmt *s = prog->stmts[i];
        if (s->kind == STMT_BLUEPRINT) {
            if (ck->bp_count == ck->bp_cap) {
                size_t nc = ck->bp_cap ? ck->bp_cap * 2 : 8;
                ck->blueprints = (BlueprintInfo *)say_xrealloc(ck->blueprints, nc * sizeof(BlueprintInfo));
                ck->bp_cap = nc;
            }
            SayType *bt = say_type_named(&ck->res->arena, s->as.blueprint.name, s->as.blueprint.name_len);
            size_t sym = ck_add_sym(ck, s->as.blueprint.name, s->as.blueprint.name_len,
                                    SYM_BLUEPRINT, bt, s->span, false);
            BlueprintInfo *bi = &ck->blueprints[ck->bp_count++];
            bi->name = s->as.blueprint.name;
            bi->name_len = s->as.blueprint.name_len;
            bi->parent_name = s->as.blueprint.parent_name;
            bi->parent_len = s->as.blueprint.parent_len;
            bi->stmt = s;
            bi->sym_idx = sym;
        } else if (s->kind == STMT_TASK_DEF) {
            if (ck->task_count == ck->task_cap) {
                size_t nc = ck->task_cap ? ck->task_cap * 2 : 16;
                ck->tasks = (TaskInfo *)say_xrealloc(ck->tasks, nc * sizeof(TaskInfo));
                ck->task_cap = nc;
            }
            TaskInfo *ti = &ck->tasks[ck->task_count++];
            memset(ti, 0, sizeof(*ti));
            ti->name = s->as.task_def.name;
            ti->name_len = s->as.task_def.name_len;
            ti->stmt = s;
            size_t pc = s->as.task_def.param_count;
            SayType **ps = pc ? (SayType **)say_arena_alloc(&ck->res->arena, pc * sizeof(SayType *)) : NULL;
            size_t min_a = pc;
            bool seen_def = false;
            for (size_t j = 0; j < pc; j++) {
                const AstParam *p = &s->as.task_def.params[j];
                ps[j] = p->type_ann
                    ? parse_ann(ck, p->type_ann, p->type_ann_len, p->span)
                    : say_type_prim(&ck->res->arena, TY_ANY);
                if (p->default_val && !seen_def) { min_a = j; seen_def = true; }
            }
            SayType *ret = s->as.task_def.ret_type
                ? parse_ann(ck, s->as.task_def.ret_type, s->as.task_def.ret_type_len, s->span)
                : say_type_prim(&ck->res->arena, TY_UNKNOWN);
            ti->can_fail = (ret->kind == TY_RESULT);
            ti->sig = say_type_func(&ck->res->arena, ps, pc, min_a, ret);
            ti->sym_idx = ck_add_sym(ck, ti->name, ti->name_len, SYM_TASK, ti->sig, s->span, ti->can_fail);
        }
    }
}

static void check_task_bodies(Checker *ck, const AstProgram *prog, const char *fname) {
    ck->cur_file_name = fname;
    for (size_t i = 0; i < prog->count; i++) {
        const Stmt *s = prog->stmts[i];
        if (s->kind != STMT_TASK_DEF) continue;
        TaskInfo *ti = find_task(ck, s->as.task_def.name, s->as.task_def.name_len);
        if (!ti) continue;

        scope_push(ck);
        for (size_t j = 0; j < s->as.task_def.param_count; j++) {
            const AstParam *p = &s->as.task_def.params[j];
            SayType *pt = ti->sig->as.func.params[j];
            size_t psym = ck_add_sym(ck, p->name, p->name_len, SYM_PARAM, pt, p->span, false);
            scope_set(ck->cur_scope, p->name, p->name_len, pt, false, psym);
        }

        bool saved_in = ck->in_task;
        bool saved_cf = ck->cur_task_can_fail;
        SayType *saved_ra = ck->cur_task_ret_ann;
        SayType *saved_ir = ck->cur_task_inferred_ret;
        bool saved_hr = ck->cur_task_has_return;

        ck->in_task = true;
        ck->cur_task_can_fail = ti->can_fail;
        ck->cur_task_ret_ann = s->as.task_def.ret_type ? ti->sig->as.func.ret : NULL;
        ck->cur_task_inferred_ret = say_type_prim(&ck->res->arena, TY_UNKNOWN);
        ck->cur_task_has_return = false;

        check_block(ck, s->as.task_def.body, s->as.task_def.body_count);

        /* Automatic return type inference for unannotated tasks (including imported!) */
        if (!s->as.task_def.ret_type) {
            SayType *inf = ck->cur_task_has_return
                ? ck->cur_task_inferred_ret
                : say_type_prim(&ck->res->arena, TY_NOTHING);
            if (inf->kind == TY_UNKNOWN) inf = say_type_prim(&ck->res->arena, TY_ANY);
            ti->sig->as.func.ret = inf;
            ck->res->symbols[ti->sym_idx].type = ti->sig;
            ti->inferred = true;
        }

        ck->in_task = saved_in;
        ck->cur_task_can_fail = saved_cf;
        ck->cur_task_ret_ann = saved_ra;
        ck->cur_task_inferred_ret = saved_ir;
        ck->cur_task_has_return = saved_hr;
        scope_pop(ck);
    }
}

bool say_check_program(const AstProgram *prog, const char *root_file,
                       ErrorContext *err, const SayCheckOptions *opts,
                       SayCheckResult *out) {
    memset(out, 0, sizeof(*out));
    say_arena_init(&out->arena, 8192);

    SayCheckOptions def_opts = { false, false, true };
    if (!opts) opts = &def_opts;

    Checker ck;
    memset(&ck, 0, sizeof(ck));
    ck.opts = opts;
    ck.err = err;
    ck.res = out;
    ck.cur_file_name = root_file ? root_file : "<input>";

    ck.global_scope = (Scope *)say_xcalloc(1, sizeof(Scope));
    ck.cur_scope = ck.global_scope;

    /* Root file at index 0 */
    ck.files[0].path = say_arena_strdup_n(&out->arena, ck.cur_file_name, strlen(ck.cur_file_name));
    ck.files[0].prog = *prog;
    ck.files[0].owns_prog = false;
    ck.file_count = 1;

    char base_dir[512] = "";
    const char *slash = strrchr(ck.cur_file_name, '/');
    const char *bslash = strrchr(ck.cur_file_name, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) {
        size_t dl = (size_t)(slash - ck.cur_file_name);
        if (dl < sizeof(base_dir)) {
            memcpy(base_dir, ck.cur_file_name, dl);
            base_dir[dl] = '\0';
        }
    }

    /* Load all `use` imports recursively */
    collect_uses(&ck, prog, base_dir);

    /* Pass 1: collect all blueprints and task signatures across the project */
    for (size_t i = 0; i < ck.file_count; i++) {
        collect_decls(&ck, &ck.files[i].prog, ck.files[i].path);
    }

    /* Pass 2: infer & check all task bodies (so callers see inferred return types) */
    for (size_t i = 0; i < ck.file_count; i++) {
        check_task_bodies(&ck, &ck.files[i].prog, ck.files[i].path);
    }

    /* Pass 3: check top-level statements across imported files and root file */
    for (size_t i = ck.file_count; i > 0; i--) {
        ck.cur_file_name = ck.files[i - 1].path;
        check_block(&ck, ck.files[i - 1].prog.stmts, ck.files[i - 1].prog.count);
    }

    /* Cleanup */
    for (size_t i = 0; i < ck.file_count; i++) {
        if (ck.files[i].owns_prog) say_ast_program_free(&ck.files[i].prog);
    }
    while (ck.cur_scope) scope_pop(&ck);
    free(ck.blueprints);
    free(ck.tasks);

    out->ok = (out->error_count == 0);
    return out->ok;
}

bool say_check_file(const char *path, ErrorContext *err,
                    const SayCheckOptions *opts, SayCheckResult *out) {
    memset(out, 0, sizeof(*out));
    size_t len = 0;
    char *src = read_file_text(path, &len);
    if (!src) {
        say_arena_init(&out->arena, 1024);
        fprintf(stderr, "Say Error: Cannot open file '%s'.\n", path);
        out->error_count = 1;
        out->ok = false;
        return false;
    }
    uint16_t fid = say_err_add_file(err, path, src, len);
    TokenList tl;
    if (!say_lex(err, fid, src, len, &tl)) {
        free(src);
        say_arena_init(&out->arena, 1024);
        out->error_count = 1;
        out->ok = false;
        return false;
    }
    AstProgram prog;
    bool parsed = say_parse(err, &tl, NULL, &prog);
    say_tokens_free(&tl);
    free(src);
    if (!parsed) {
        say_ast_program_free(&prog);
        say_arena_init(&out->arena, 1024);
        out->error_count = 1;
        out->ok = false;
        return false;
    }
    bool ok = say_check_program(&prog, path, err, opts, out);
    say_ast_program_free(&prog);
    return ok;
}

void say_check_result_free(SayCheckResult *res) {
    if (!res) return;
    free(res->symbols);
    free(res->refs);
    free(res->diags);
    say_arena_free(&res->arena);
    memset(res, 0, sizeof(*res));
}

static void json_str(const char *s, FILE *out) {
    fputc('"', out);
    if (s) {
        for (size_t i = 0; s[i]; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"') fputs("\\\"", out);
            else if (c == '\\') fputs("\\\\", out);
            else if (c == '\n') fputs("\\n", out);
            else if (c == '\r') fputs("\\r", out);
            else if (c == '\t') fputs("\\t", out);
            else fputc((int)c, out);
        }
    }
    fputc('"', out);
}

void say_check_print_diags_json(const SayCheckResult *res, FILE *out) {
    fputc('[', out);
    for (size_t i = 0; i < res->diag_count; i++) {
        const SayDiag *d = &res->diags[i];
        if (i > 0) fputc(',', out);
        fputs("{\"file\":", out); json_str(d->file_name, out);
        fprintf(out, ",\"line\":%u,\"col\":%u,\"len\":%u,\"severity\":",
                d->span.line, d->span.col, d->span.len);
        json_str(d->is_error ? "error" : "warning", out);
        fputs(",\"message\":", out); json_str(d->message, out);
        fputs(",\"hint\":", out); json_str(d->hint ? d->hint : "", out);
        fputc('}', out);
    }
    fputs("]\n", out);
}
