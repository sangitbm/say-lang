#include "say_compiler.h"
#include "say_chunk.h"
#include "say_lexer.h"
#include "say_parser.h"
#include "say_stdlib.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

typedef struct {
    const char *name;
    size_t      len;
    int         depth;
} LocalVar;

typedef struct {
    size_t jump_pos;
    bool   is_break;
} LoopPatch;

typedef struct LoopCtx {
    size_t         continue_target;
    LoopPatch     *patches;
    size_t         patch_count;
    size_t         patch_cap;
    struct LoopCtx *enclosing;
} LoopCtx;

typedef struct FuncCompiler {
    struct FuncCompiler *enclosing;
    ObjFunc             *func;
    LocalVar            *locals;
    size_t               local_count;
    size_t               local_cap;
    int                  scope_depth;
    int                  max_locals;
    int                  hidden_seq;
    LoopCtx             *loop;
    bool                 is_method;
} FuncCompiler;

typedef struct {
    SayVM        *vm;
    ErrorContext *err;
    FuncCompiler *cur;
} Compiler;

static void comp_error(Compiler *C, SourceSpan span, const char *msg, const char *hint) {
    if (!C->err->had_error) {
        say_err_report(C->err, span, msg, hint);
    }
}

static SayChunk *cur_chunk(Compiler *C) {
    return &C->cur->func->chunk;
}

static void emit_b(Compiler *C, uint8_t byte, SourceSpan span) {
    say_chunk_write_byte(cur_chunk(C), byte, span);
}

static void emit_u16(Compiler *C, uint16_t v, SourceSpan span) {
    say_chunk_write_u16(cur_chunk(C), v, span);
}

static void emit_op_u16(Compiler *C, uint8_t op, uint16_t v, SourceSpan span) {
    emit_b(C, op, span);
    emit_u16(C, v, span);
}

static size_t emit_jump(Compiler *C, uint8_t op, SourceSpan span) {
    emit_b(C, op, span);
    size_t pos = cur_chunk(C)->count;
    emit_u16(C, 0xFFFF, span);
    return pos;
}

static bool patch_jump(Compiler *C, size_t pos, SourceSpan span) {
    size_t jump = cur_chunk(C)->count - (pos + 2);
    if (jump > 0xFFFF) {
        comp_error(C, span, "Jump offset is too large (block exceeds 65535 bytecode bytes).",
                   "Split this large block into smaller tasks.");
        return false;
    }
    say_chunk_patch_u16(cur_chunk(C), pos, (uint16_t)jump);
    return true;
}

static void emit_loop(Compiler *C, size_t loop_start, SourceSpan span) {
    emit_b(C, OP_LOOP, span);
    size_t offset = cur_chunk(C)->count - loop_start + 2;
    if (offset > 0xFFFF) {
        comp_error(C, span, "Loop body is too large (exceeds 65535 bytecode bytes).",
                   "Move part of the loop body into a helper task.");
        return;
    }
    emit_u16(C, (uint16_t)offset, span);
}

static uint16_t make_const(Compiler *C, Value v, SourceSpan span) {
    size_t idx = say_chunk_add_const(C->vm, cur_chunk(C), v);
    if (idx > 0xFFFF) {
        comp_error(C, span, "Too many constants in one chunk.",
                   "Split this code into smaller tasks.");
        return 0;
    }
    return (uint16_t)idx;
}

static uint16_t str_const(Compiler *C, const char *s, size_t len, SourceSpan span) {
    ObjString *str = say_string_copy(C->vm, s, len);
    return make_const(C, val_obj((Obj *)str), span);
}

static uint16_t cstr_const(Compiler *C, const char *s, SourceSpan span) {
    return str_const(C, s, strlen(s), span);
}

static int add_local(Compiler *C, const char *name, size_t len) {
    FuncCompiler *fc = C->cur;
    if (fc->local_count == fc->local_cap) {
        size_t nc = fc->local_cap ? fc->local_cap * 2 : 16;
        fc->locals = (LocalVar *)say_xrealloc(fc->locals, nc * sizeof(LocalVar));
        fc->local_cap = nc;
    }
    int slot = (int)fc->local_count;
    fc->locals[fc->local_count].name = name;
    fc->locals[fc->local_count].len = len;
    fc->locals[fc->local_count].depth = fc->scope_depth;
    fc->local_count++;
    if ((int)fc->local_count > fc->max_locals) {
        fc->max_locals = (int)fc->local_count;
    }
    return slot;
}

static int add_hidden_local(Compiler *C) {
    /* Unique non-source name so user identifiers can never collide */
    char tmp[32];
    int n = snprintf(tmp, sizeof(tmp), "\x01%d", C->cur->hidden_seq++);
    (void)n;
    /* Lifetime matches compiler frame; empty name pointer lookup skips len==0 */
    return add_local(C, "", 0);
}

static int resolve_local(const FuncCompiler *fc, const char *name, size_t len) {
    if (len == 0) return -1;
    for (size_t i = fc->local_count; i > 0; i--) {
        const LocalVar *lv = &fc->locals[i - 1];
        if (lv->len == len && memcmp(lv->name, name, len) == 0) {
            return (int)(i - 1);
        }
    }
    return -1;
}

static void begin_scope(Compiler *C) {
    C->cur->scope_depth++;
}

static void end_scope(Compiler *C, SourceSpan span) {
    FuncCompiler *fc = C->cur;
    fc->scope_depth--;
    while (fc->local_count > 0 && fc->locals[fc->local_count - 1].depth > fc->scope_depth) {
        emit_b(C, OP_POP, span);
        fc->local_count--;
    }
}

static void loop_push(Compiler *C, LoopCtx *lp, size_t continue_target) {
    lp->continue_target = continue_target;
    lp->patches = NULL;
    lp->patch_count = 0;
    lp->patch_cap = 0;
    lp->enclosing = C->cur->loop;
    C->cur->loop = lp;
}

static void loop_record_patch(LoopCtx *lp, size_t jump_pos, bool is_break) {
    if (lp->patch_count == lp->patch_cap) {
        size_t nc = lp->patch_cap ? lp->patch_cap * 2 : 8;
        lp->patches = (LoopPatch *)say_xrealloc(lp->patches, nc * sizeof(LoopPatch));
        lp->patch_cap = nc;
    }
    lp->patches[lp->patch_count].jump_pos = jump_pos;
    lp->patches[lp->patch_count].is_break = is_break;
    lp->patch_count++;
}

static void loop_pop(Compiler *C, LoopCtx *lp, SourceSpan span) {
    for (size_t i = 0; i < lp->patch_count; i++) {
        if (lp->patches[i].is_break) {
            patch_jump(C, lp->patches[i].jump_pos, span);
        }
    }
    free(lp->patches);
    C->cur->loop = lp->enclosing;
}

static void fc_init(Compiler *C, FuncCompiler *fc, ObjFunc *func, bool is_method) {
    memset(fc, 0, sizeof(*fc));
    fc->enclosing = C->cur;
    fc->func = func;
    fc->is_method = is_method;
    C->cur = fc;
    /* Keep compiling ObjFunc rooted in VM GC temp stack */
    say_gc_push_temp(&C->vm->gc, val_obj((Obj *)func));
}

static void fc_finish(Compiler *C, SourceSpan span) {
    FuncCompiler *fc = C->cur;
    fc->func->local_count = fc->max_locals;
    emit_b(C, OP_NOTHING, span);
    emit_b(C, OP_RETURN, span);
    free(fc->locals);
    C->cur = fc->enclosing;
    say_gc_pop_temp(&C->vm->gc, 1);
}

static void compile_expr(Compiler *C, const Expr *e);
static void compile_stmt(Compiler *C, const Stmt *s);

static void compile_block(Compiler *C, Stmt *const *stmts, size_t count) {
    for (size_t i = 0; i < count; i++) {
        compile_stmt(C, stmts[i]);
        if (C->err->had_error) return;
    }
}

static void compile_var_get(Compiler *C, const char *name, size_t len, SourceSpan span) {
    if (C->cur->enclosing != NULL) {
        int slot = resolve_local(C->cur, name, len);
        if (slot >= 0) {
            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)slot, span);
            return;
        }
    }
    uint16_t nc = str_const(C, name, len, span);
    emit_op_u16(C, OP_GET_GLOBAL, nc, span);
}

static void compile_var_def_or_set(Compiler *C, const char *name, size_t len,
                                   bool is_const, SourceSpan span) {
    if (C->cur->enclosing != NULL && !is_const) {
        int slot = resolve_local(C->cur, name, len);
        if (slot >= 0) {
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)slot, span);
            return;
        }
        /* Inside a function/method: if not already global, allocate local slot */
        int ns = add_local(C, name, len);
        emit_op_u16(C, OP_SET_LOCAL, (uint16_t)ns, span);
        return;
    }
    uint16_t nc = str_const(C, name, len, span);
    emit_op_u16(C, is_const ? OP_DEF_CONST : OP_DEF_GLOBAL, nc, span);
}

static void compile_binary_op(Compiler *C, const char *op, SourceSpan span) {
    if (strcmp(op, "+") == 0)                   emit_b(C, OP_ADD, span);
    else if (strcmp(op, "-") == 0)              emit_b(C, OP_SUB, span);
    else if (strcmp(op, "*") == 0)              emit_b(C, OP_MUL, span);
    else if (strcmp(op, "/") == 0)              emit_b(C, OP_DIV, span);
    else if (strcmp(op, "whole divide") == 0)   emit_b(C, OP_IDIV, span);
    else if (strcmp(op, "mod") == 0)            emit_b(C, OP_MOD, span);
    else if (strcmp(op, "power") == 0)          emit_b(C, OP_POW, span);
    else if (strcmp(op, "&") == 0 || strcmp(op, "bit and") == 0)      emit_b(C, OP_BIT_AND, span);
    else if (strcmp(op, "|") == 0 || strcmp(op, "bit or") == 0)       emit_b(C, OP_BIT_OR, span);
    else if (strcmp(op, "^") == 0 || strcmp(op, "bit xor") == 0)      emit_b(C, OP_BIT_XOR, span);
    else if (strcmp(op, "<<") == 0 || strcmp(op, "shift left") == 0)  emit_b(C, OP_SHL, span);
    else if (strcmp(op, ">>") == 0 || strcmp(op, "shift right") == 0) emit_b(C, OP_SHR, span);
    else if (strcmp(op, "equals") == 0)         emit_b(C, OP_EQ, span);
    else if (strcmp(op, "is not") == 0)         emit_b(C, OP_NEQ, span);
    else if (strcmp(op, "is less than") == 0)   emit_b(C, OP_LT, span);
    else if (strcmp(op, "is at most") == 0)     emit_b(C, OP_LTE, span);
    else if (strcmp(op, "is greater than") == 0) emit_b(C, OP_GT, span);
    else if (strcmp(op, "is at least") == 0)    emit_b(C, OP_GTE, span);
    else if (strcmp(op, "is same as") == 0)     emit_b(C, OP_SAME, span);
    else if (strcmp(op, "is not same as") == 0) emit_b(C, OP_NOT_SAME, span);
    else if (strcmp(op, "in") == 0)             emit_b(C, OP_IN, span);
    else if (strcmp(op, "not in") == 0)         emit_b(C, OP_NOT_IN, span);
    else if (strcmp(op, "matches") == 0) {
        uint16_t nc = cstr_const(C, "matches", span);
        emit_b(C, OP_BUILTIN, span);
        emit_u16(C, nc, span);
        emit_u16(C, 2, span);
    } else if (strcmp(op, "secure equals") == 0) {
        uint16_t nc = cstr_const(C, "secure equals", span);
        emit_b(C, OP_BUILTIN, span);
        emit_u16(C, nc, span);
        emit_u16(C, 2, span);
    } else {
        comp_error(C, span, "Unsupported binary operator in bytecode compiler.",
                   "Check the operator spelling.");
    }
}

static void compile_expr(Compiler *C, const Expr *e) {
    if (!e || C->err->had_error) return;
    switch (e->kind) {
        case EXPR_NOTHING:
            emit_b(C, OP_NOTHING, e->span);
            break;
        case EXPR_BOOL:
            emit_b(C, e->as.bool_val ? OP_TRUE : OP_FALSE, e->span);
            break;
        case EXPR_NUMBER: {
            uint16_t idx = make_const(C, val_num(e->as.num_val), e->span);
            emit_op_u16(C, OP_CONST, idx, e->span);
            break;
        }
        case EXPR_STRING: {
            uint16_t idx = str_const(C, e->as.str.chars, e->as.str.len, e->span);
            emit_op_u16(C, OP_CONST, idx, e->span);
            break;
        }
        case EXPR_INTERP: {
            for (size_t i = 0; i < e->as.interp.count; i++) {
                compile_expr(C, e->as.interp.parts[i]);
                if (C->err->had_error) return;
            }
            emit_op_u16(C, OP_BUILD_STR, (uint16_t)e->as.interp.count, e->span);
            break;
        }
        case EXPR_VAR:
            compile_var_get(C, e->as.var.name, e->as.var.len, e->span);
            break;
        case EXPR_LIST: {
            for (size_t i = 0; i < e->as.list.count; i++) {
                compile_expr(C, e->as.list.items[i]);
                if (C->err->had_error) return;
            }
            emit_op_u16(C, OP_BUILD_LIST, (uint16_t)e->as.list.count, e->span);
            break;
        }
        case EXPR_MAP: {
            for (size_t i = 0; i < e->as.map.count; i++) {
                compile_expr(C, e->as.map.entries[i].key);
                compile_expr(C, e->as.map.entries[i].value);
                if (C->err->had_error) return;
            }
            emit_op_u16(C, OP_BUILD_MAP, (uint16_t)e->as.map.count, e->span);
            break;
        }
        case EXPR_UNARY:
            compile_expr(C, e->as.unary.right);
            if (strcmp(e->as.unary.op, "-") == 0) emit_b(C, OP_NEG, e->span);
            else if (strcmp(e->as.unary.op, "not") == 0) emit_b(C, OP_NOT, e->span);
            else if (strcmp(e->as.unary.op, "~") == 0 || strcmp(e->as.unary.op, "bit not") == 0)
                emit_b(C, OP_BIT_NOT, e->span);
            else comp_error(C, e->span, "Unknown unary operator.", NULL);
            break;
        case EXPR_BINARY:
            if (strcmp(e->as.binary.op, "and") == 0) {
                compile_expr(C, e->as.binary.left);
                emit_b(C, OP_DUP, e->span);
                size_t jmp = emit_jump(C, OP_JUMP_IF_FALSE, e->span);
                emit_b(C, OP_POP, e->span);
                compile_expr(C, e->as.binary.right);
                patch_jump(C, jmp, e->span);
                break;
            }
            if (strcmp(e->as.binary.op, "or") == 0) {
                compile_expr(C, e->as.binary.left);
                emit_b(C, OP_DUP, e->span);
                size_t jmp = emit_jump(C, OP_JUMP_IF_TRUE, e->span);
                emit_b(C, OP_POP, e->span);
                compile_expr(C, e->as.binary.right);
                patch_jump(C, jmp, e->span);
                break;
            }
            compile_expr(C, e->as.binary.left);
            compile_expr(C, e->as.binary.right);
            compile_binary_op(C, e->as.binary.op, e->span);
            break;
        case EXPR_TERNARY: {
            compile_expr(C, e->as.ternary.cond);
            size_t else_j = emit_jump(C, OP_JUMP_IF_FALSE, e->span);
            compile_expr(C, e->as.ternary.then_expr);
            size_t end_j = emit_jump(C, OP_JUMP, e->span);
            patch_jump(C, else_j, e->span);
            compile_expr(C, e->as.ternary.else_expr);
            patch_jump(C, end_j, e->span);
            break;
        }
        case EXPR_POSTFIX:
            compile_expr(C, e->as.postfix.target);
            if (strcmp(e->as.postfix.op, "is nothing") == 0) emit_b(C, OP_IS_NOTHING, e->span);
            else emit_b(C, OP_IS_EMPTY, e->span);
            break;
        case EXPR_INDEX:
            compile_expr(C, e->as.index.base);
            compile_expr(C, e->as.index.index);
            emit_b(C, OP_INDEX_GET, e->span);
            break;
        case EXPR_SLICE:
            compile_expr(C, e->as.slice.base);
            compile_expr(C, e->as.slice.start);
            compile_expr(C, e->as.slice.end);
            emit_b(C, OP_SLICE, e->span);
            break;
        case EXPR_MEMBER: {
            compile_expr(C, e->as.member.base);
            uint16_t nc = str_const(C, e->as.member.name, e->as.member.name_len, e->span);
            emit_op_u16(C, OP_GET_PROP, nc, e->span);
            break;
        }
        case EXPR_CALL: {
            /* Direct method call optimization: obj.method(args...) */
            if (e->as.call.callee->kind == EXPR_MEMBER) {
                const Expr *mem = e->as.call.callee;
                compile_expr(C, mem->as.member.base);
                for (size_t i = 0; i < e->as.call.arg_count; i++) {
                    compile_expr(C, e->as.call.args[i]);
                }
                uint16_t nc = str_const(C, mem->as.member.name, mem->as.member.name_len, e->span);
                emit_b(C, OP_INVOKE_METHOD, e->span);
                emit_u16(C, nc, e->span);
                emit_u16(C, (uint16_t)e->as.call.arg_count, e->span);
            } else {
                compile_expr(C, e->as.call.callee);
                for (size_t i = 0; i < e->as.call.arg_count; i++) {
                    compile_expr(C, e->as.call.args[i]);
                }
                emit_op_u16(C, OP_CALL, (uint16_t)e->as.call.arg_count, e->span);
            }
            break;
        }
        case EXPR_NEW: {
            uint16_t nc = str_const(C, e->as.new_obj.class_name, e->as.new_obj.class_len, e->span);
            emit_op_u16(C, OP_GET_GLOBAL, nc, e->span);
            for (size_t i = 0; i < e->as.new_obj.arg_count; i++) {
                compile_expr(C, e->as.new_obj.args[i]);
            }
            emit_op_u16(C, OP_NEW_INSTANCE, (uint16_t)e->as.new_obj.arg_count, e->span);
            break;
        }
        case EXPR_BUILTIN: {
            for (size_t i = 0; i < e->as.builtin.arg_count; i++) {
                compile_expr(C, e->as.builtin.args[i]);
            }
            uint16_t nc = cstr_const(C, e->as.builtin.name, e->span);
            emit_b(C, OP_BUILTIN, e->span);
            emit_u16(C, nc, e->span);
            emit_u16(C, (uint16_t)e->as.builtin.arg_count, e->span);
            break;
        }
    }
}

static void compile_compound_op(Compiler *C, const char *op, SourceSpan span) {
    if (strcmp(op, "+=") == 0) emit_b(C, OP_ADD, span);
    else if (strcmp(op, "-=") == 0) emit_b(C, OP_SUB, span);
    else if (strcmp(op, "*=") == 0) emit_b(C, OP_MUL, span);
    else if (strcmp(op, "/=") == 0) emit_b(C, OP_DIV, span);
}

static ObjFunc *compile_task_obj(Compiler *C, const Stmt *s, bool is_method) {
    ObjString *fname = say_string_copy(C->vm, s->as.task_def.name, s->as.task_def.name_len);
    ObjFunc *fn = say_func_new(C->vm, fname);

    size_t pcount = s->as.task_def.param_count;
    fn->arity = (int)pcount;
    fn->min_arity = (int)pcount;
    if (pcount > 0) {
        fn->param_names = (ObjString **)say_xcalloc(pcount, sizeof(ObjString *));
        fn->defaults = (Value *)say_xmalloc(pcount * sizeof(Value));
        for (size_t i = 0; i < pcount; i++) fn->defaults[i] = val_nothing();
    }

    FuncCompiler fc;
    fc_init(C, &fc, fn, is_method);

    /* Slot 0 is always callee or `my` instance receiver */
    if (is_method) {
        add_local(C, "my", 2);
    } else {
        add_local(C, "", 0);
    }

    /* Parameters & simple literal default values */
    bool seen_default = false;
    for (size_t i = 0; i < pcount; i++) {
        const AstParam *p = &s->as.task_def.params[i];
        ObjString *pn = say_string_copy(C->vm, p->name, p->name_len);
        fn->param_names[i] = pn;
        add_local(C, p->name, p->name_len);
        if (p->default_val) {
            if (!seen_default) {
                fn->min_arity = (int)i;
                seen_default = true;
            }
            const Expr *dv = p->default_val;
            if (dv->kind == EXPR_NUMBER) fn->defaults[i] = val_num(dv->as.num_val);
            else if (dv->kind == EXPR_STRING)
                fn->defaults[i] = val_obj((Obj *)say_string_copy(C->vm, dv->as.str.chars, dv->as.str.len));
            else if (dv->kind == EXPR_BOOL) fn->defaults[i] = val_bool(dv->as.bool_val);
            else if (dv->kind == EXPR_NOTHING) fn->defaults[i] = val_nothing();
            else if (dv->kind == EXPR_UNARY && strcmp(dv->as.unary.op, "-") == 0 &&
                     dv->as.unary.right->kind == EXPR_NUMBER) {
                fn->defaults[i] = val_num(-dv->as.unary.right->as.num_val);
            } else {
                comp_error(C, dv->span, "Default parameter values must be literals in Phase 1.",
                           "Use a number, text, yes/no, or nothing.");
            }
        }
    }

    compile_block(C, s->as.task_def.body, s->as.task_def.body_count);
    fc_finish(C, s->span);
    return fn;
}

#define SAY_MAX_IMPORTS 64

/* `use "file.say"`: read the file at compile time and compile its statements in place.
   Paths are relative to where `say` is run (same as the 0.6 engine). Each file is
   imported once per run; --safe mode needs read permission for it. */
static void compile_use(Compiler *C, const Stmt *s) {
    const Expr *pe = s->as.expr_stmt.value;
    StrBuf path; sb_init(&path);
    bool plain = pe != NULL;
    if (pe && pe->kind == EXPR_STRING) {
        sb_append_n(&path, pe->as.str.chars, pe->as.str.len);
    } else if (pe && pe->kind == EXPR_INTERP) {
        for (size_t i = 0; i < pe->as.interp.count && plain; i++) {
            const Expr *part = pe->as.interp.parts[i];
            if (part->kind == EXPR_STRING) sb_append_n(&path, part->as.str.chars, part->as.str.len);
            else plain = false;
        }
    } else {
        plain = false;
    }
    if (!plain || path.len == 0) {
        sb_free(&path);
        comp_error(C, s->span, "`use` needs a plain file name in quotes.",
                   "Write: use \"helpers.say\"");
        return;
    }
    SayVM *vm = C->vm;
    for (size_t i = 0; i < vm->imported_count; i++) {
        if (strcmp(vm->imported[i], path.data) == 0) { sb_free(&path); return; }
    }
    if (vm->imported_count >= SAY_MAX_IMPORTS) {
        sb_free(&path);
        comp_error(C, s->span, "Import limit exceeded (64 files).",
                   "Keep module imports within 64 files per run.");
        return;
    }
    if (!say_sandbox_read_allowed(vm, path.data)) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Permission denied: 'use' blocked in --safe mode (%.120s).", path.data);
        sb_free(&path);
        comp_error(C, s->span, msg, "Pass --allow-read=<folder> to permit reads inside that folder.");
        return;
    }
    FILE *f = fopen(path.data, "rb");
    if (!f) {
        char msg[256];
        snprintf(msg, sizeof(msg), "Could not import \"%.150s\".", path.data);
        sb_free(&path);
        comp_error(C, s->span, msg, "Make sure the file path is correct relative to where you run `say`.");
        return;
    }
    StrBuf src; sb_init(&src);
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) sb_append_n(&src, buf, got);
    fclose(f);
    say_vm_add_grant(&vm->imported, &vm->imported_count, path.data);

    uint16_t fid = say_err_add_file(C->err, path.data, src.data ? src.data : "", src.len);
    TokenList tl;
    if (say_lex(C->err, fid, src.data ? src.data : "", src.len, &tl)) {
        AstProgram prog;
        bool ok = say_parse(C->err, &tl, NULL, &prog);
        say_tokens_free(&tl);
        if (ok) {
            for (size_t i = 0; i < prog.count && !C->err->had_error; i++) {
                compile_stmt(C, prog.stmts[i]);
            }
        }
        say_ast_program_free(&prog);
    }
    sb_free(&src);
    sb_free(&path);
}

static void compile_stmt(Compiler *C, const Stmt *s) {
    if (!s || C->err->had_error) return;
    switch (s->kind) {
        case STMT_NOOP:
            break;
        case STMT_SHOW:
            compile_expr(C, s->as.expr_stmt.value);
            emit_b(C, OP_SHOW, s->span);
            break;
        case STMT_EXPR:
            compile_expr(C, s->as.expr_stmt.value);
            emit_b(C, OP_POP, s->span);
            break;
        case STMT_SET: {
            const Expr *tgt = s->as.set.target;
            bool is_compound = (strcmp(s->as.set.op, "=") != 0);
            if (tgt->kind == EXPR_VAR) {
                if (is_compound) {
                    compile_var_get(C, tgt->as.var.name, tgt->as.var.len, tgt->span);
                    compile_expr(C, s->as.set.value);
                    compile_compound_op(C, s->as.set.op, s->span);
                } else {
                    compile_expr(C, s->as.set.value);
                }
                compile_var_def_or_set(C, tgt->as.var.name, tgt->as.var.len, false, s->span);
            } else if (tgt->kind == EXPR_MEMBER) {
                compile_expr(C, tgt->as.member.base);
                uint16_t nc = str_const(C, tgt->as.member.name, tgt->as.member.name_len, tgt->span);
                if (is_compound) {
                    emit_b(C, OP_DUP, s->span);
                    emit_op_u16(C, OP_GET_PROP, nc, tgt->span);
                    compile_expr(C, s->as.set.value);
                    compile_compound_op(C, s->as.set.op, s->span);
                } else {
                    compile_expr(C, s->as.set.value);
                }
                emit_op_u16(C, OP_SET_PROP, nc, s->span);
            } else {
                comp_error(C, s->span, "Unsupported assignment target.",
                           "Assign to a variable name or object.property.");
            }
            break;
        }
        case STMT_KEEP:
            compile_expr(C, s->as.keep.value);
            compile_var_def_or_set(C, s->as.keep.name, s->as.keep.name_len, true, s->span);
            break;
        case STMT_IF: {
            size_t *end_jumps = NULL;
            size_t end_count = 0;
            size_t n = s->as.if_stmt.branch_count;
            if (n > 0) end_jumps = (size_t *)say_xmalloc(n * sizeof(size_t));
            for (size_t i = 0; i < n; i++) {
                const AstIfBranch *br = &s->as.if_stmt.branches[i];
                compile_expr(C, br->cond);
                size_t false_j = emit_jump(C, OP_JUMP_IF_FALSE, br->span);
                compile_block(C, br->body, br->body_count);
                end_jumps[end_count++] = emit_jump(C, OP_JUMP, br->span);
                patch_jump(C, false_j, br->span);
            }
            if (s->as.if_stmt.else_count > 0) {
                compile_block(C, s->as.if_stmt.else_body, s->as.if_stmt.else_count);
            }
            for (size_t i = 0; i < end_count; i++) {
                patch_jump(C, end_jumps[i], s->span);
            }
            free(end_jumps);
            break;
        }
        case STMT_MATCH: {
            int subj_slot = add_hidden_local(C);
            compile_expr(C, s->as.match_stmt.subject);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)subj_slot, s->span);
            size_t n = s->as.match_stmt.case_count;
            size_t *end_jumps = n ? (size_t *)say_xmalloc(n * sizeof(size_t)) : NULL;
            for (size_t i = 0; i < n; i++) {
                const AstMatchCase *mc = &s->as.match_stmt.cases[i];
                emit_op_u16(C, OP_GET_LOCAL, (uint16_t)subj_slot, mc->span);
                compile_expr(C, mc->value);
                emit_b(C, OP_EQ, mc->span);
                size_t next_j = emit_jump(C, OP_JUMP_IF_FALSE, mc->span);
                compile_block(C, mc->body, mc->body_count);
                end_jumps[i] = emit_jump(C, OP_JUMP, mc->span);
                patch_jump(C, next_j, mc->span);
            }
            if (s->as.match_stmt.else_count > 0) {
                compile_block(C, s->as.match_stmt.else_body, s->as.match_stmt.else_count);
            }
            for (size_t i = 0; i < n; i++) {
                patch_jump(C, end_jumps[i], s->span);
            }
            free(end_jumps);
            break;
        }
        case STMT_REPEAT: {
            int rem_slot = add_hidden_local(C);
            compile_expr(C, s->as.repeat_stmt.count);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)rem_slot, s->span);

            size_t loop_start = cur_chunk(C)->count;
            LoopCtx lp;
            loop_push(C, &lp, loop_start);

            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)rem_slot, s->span);
            uint16_t zero = make_const(C, val_num(0), s->span);
            emit_op_u16(C, OP_CONST, zero, s->span);
            emit_b(C, OP_GT, s->span);
            size_t exit_j = emit_jump(C, OP_JUMP_IF_FALSE, s->span);

            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)rem_slot, s->span);
            uint16_t one = make_const(C, val_num(1), s->span);
            emit_op_u16(C, OP_CONST, one, s->span);
            emit_b(C, OP_SUB, s->span);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)rem_slot, s->span);

            compile_block(C, s->as.repeat_stmt.body, s->as.repeat_stmt.body_count);
            emit_loop(C, loop_start, s->span);
            patch_jump(C, exit_j, s->span);
            loop_pop(C, &lp, s->span);
            break;
        }
        case STMT_WHILE: {
            size_t loop_start = cur_chunk(C)->count;
            LoopCtx lp;
            loop_push(C, &lp, loop_start);

            compile_expr(C, s->as.while_stmt.cond);
            size_t exit_j = emit_jump(C, OP_JUMP_IF_FALSE, s->span);
            compile_block(C, s->as.while_stmt.body, s->as.while_stmt.body_count);
            emit_loop(C, loop_start, s->span);
            patch_jump(C, exit_j, s->span);
            loop_pop(C, &lp, s->span);
            break;
        }
        case STMT_FOR_EACH: {
            /* Hidden slots for iterable and current index */
            int iter_slot = add_hidden_local(C);
            int idx_slot  = add_hidden_local(C);
            compile_expr(C, s->as.for_each.iter);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)iter_slot, s->span);
            uint16_t zero = make_const(C, val_num(0), s->span);
            emit_op_u16(C, OP_CONST, zero, s->span);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)idx_slot, s->span);

            size_t cond_start = cur_chunk(C)->count;
            size_t cont_pos = 0;

            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)idx_slot, s->span);
            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)iter_slot, s->span);
            uint16_t len_c = cstr_const(C, "length of", s->span);
            emit_b(C, OP_BUILTIN, s->span);
            emit_u16(C, len_c, s->span);
            emit_u16(C, 1, s->span);
            emit_b(C, OP_LT, s->span);
            size_t exit_j = emit_jump(C, OP_JUMP_IF_FALSE, s->span);

            /* Bind loop variable = iter[idx] */
            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)iter_slot, s->span);
            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)idx_slot, s->span);
            emit_b(C, OP_INDEX_GET, s->span);
            compile_var_def_or_set(C, s->as.for_each.var_name, s->as.for_each.var_len, false, s->span);

            LoopCtx lp;
            loop_push(C, &lp, cond_start); /* updated to increment below via continue patches */
            compile_block(C, s->as.for_each.body, s->as.for_each.body_count);

            cont_pos = cur_chunk(C)->count;
            for (size_t i = 0; i < lp.patch_count; i++) {
                if (!lp.patches[i].is_break) {
                    size_t j = cont_pos - (lp.patches[i].jump_pos + 2);
                    say_chunk_patch_u16(cur_chunk(C), lp.patches[i].jump_pos, (uint16_t)j);
                }
            }
            /* idx = idx + 1 */
            emit_op_u16(C, OP_GET_LOCAL, (uint16_t)idx_slot, s->span);
            uint16_t one = make_const(C, val_num(1), s->span);
            emit_op_u16(C, OP_CONST, one, s->span);
            emit_b(C, OP_ADD, s->span);
            emit_op_u16(C, OP_SET_LOCAL, (uint16_t)idx_slot, s->span);
            emit_loop(C, cond_start, s->span);
            patch_jump(C, exit_j, s->span);
            loop_pop(C, &lp, s->span);
            break;
        }
        case STMT_STOP:
            if (!C->cur->loop) {
                comp_error(C, s->span, "`stop` can only be used inside a loop.",
                           "Remove `stop` or move it inside a repeat/while/for each block.");
                return;
            }
            loop_record_patch(C->cur->loop, emit_jump(C, OP_JUMP, s->span), true);
            break;
        case STMT_SKIP:
            if (!C->cur->loop) {
                comp_error(C, s->span, "`skip` can only be used inside a loop.",
                           "Remove `skip` or move it inside a repeat/while/for each block.");
                return;
            }
            loop_record_patch(C->cur->loop, emit_jump(C, OP_JUMP, s->span), false);
            break;
        case STMT_TASK_DEF: {
            ObjFunc *fn = compile_task_obj(C, s, false);
            uint16_t fc = make_const(C, val_obj((Obj *)fn), s->span);
            emit_op_u16(C, OP_CONST, fc, s->span);
            uint16_t nc = str_const(C, s->as.task_def.name, s->as.task_def.name_len, s->span);
            emit_op_u16(C, OP_DEF_GLOBAL, nc, s->span);
            break;
        }
        case STMT_RETURN:
            if (s->as.ret.value) compile_expr(C, s->as.ret.value);
            else emit_b(C, OP_NOTHING, s->span);
            emit_b(C, OP_RETURN, s->span);
            break;
        case STMT_BLUEPRINT: {
            ObjString *pname = NULL;
            if (s->as.blueprint.parent_name && s->as.blueprint.parent_len > 0) {
                pname = say_string_copy(C->vm, s->as.blueprint.parent_name, s->as.blueprint.parent_len);
                say_gc_push_temp(&C->vm->gc, val_obj((Obj *)pname));
            }
            ObjString *bname = say_string_copy(C->vm, s->as.blueprint.name, s->as.blueprint.name_len);
            ObjBlueprint *bp = say_blueprint_new(C->vm, bname, NULL);
            bp->parent_name = pname;
            if (pname) say_gc_pop_temp(&C->vm->gc, 1);
            say_gc_push_temp(&C->vm->gc, val_obj((Obj *)bp));
            if (s->as.blueprint.param_count > 0) {
                bp->param_count = (int)s->as.blueprint.param_count;
                bp->param_names = (ObjString **)say_xcalloc(s->as.blueprint.param_count, sizeof(ObjString *));
                for (size_t i = 0; i < s->as.blueprint.param_count; i++) {
                    const AstParam *p = &s->as.blueprint.params[i];
                    bp->param_names[i] = say_string_copy(C->vm, p->name, p->name_len);
                }
            }
            for (size_t i = 0; i < s->as.blueprint.method_count; i++) {
                const Stmt *ms = s->as.blueprint.methods[i];
                if (ms->kind == STMT_TASK_DEF) {
                    ObjFunc *mf = compile_task_obj(C, ms, true);
                    say_map_set(C->vm, bp->methods, mf->name, val_obj((Obj *)mf));
                }
            }
            /* Also set parent dynamically if parent blueprint is defined earlier at runtime */
            uint16_t bc = make_const(C, val_obj((Obj *)bp), s->span);
            emit_op_u16(C, OP_CONST, bc, s->span);
            uint16_t nc = str_const(C, s->as.blueprint.name, s->as.blueprint.name_len, s->span);
            emit_op_u16(C, OP_DEF_GLOBAL, nc, s->span);
            say_gc_pop_temp(&C->vm->gc, 1);
            break;
        }
        case STMT_TRY: {
            uint16_t err_slot = 0xFFFF;
            int local_err = -1;
            if (s->as.try_stmt.err_var && s->as.try_stmt.err_var_len > 0) {
                if (C->cur->enclosing != NULL) {
                    local_err = resolve_local(C->cur, s->as.try_stmt.err_var, s->as.try_stmt.err_var_len);
                    if (local_err < 0) local_err = add_local(C, s->as.try_stmt.err_var, s->as.try_stmt.err_var_len);
                    err_slot = (uint16_t)local_err;
                } else {
                    err_slot = 0xFFFE; /* push err string onto stack for OP_DEF_GLOBAL */
                }
            }
            emit_b(C, OP_PUSH_TRY, s->span);
            size_t fail_patch = cur_chunk(C)->count;
            emit_u16(C, 0xFFFF, s->span);
            emit_u16(C, err_slot, s->span);

            compile_block(C, s->as.try_stmt.try_body, s->as.try_stmt.try_count);
            emit_b(C, OP_POP_TRY, s->span);
            size_t skip_fail = emit_jump(C, OP_JUMP, s->span);

            /* Fail handler starts here (VM pushes error string if err_slot == 0xFFFF and err_var given) */
            size_t fail_off = cur_chunk(C)->count - (fail_patch + 4);
            say_chunk_patch_u16(cur_chunk(C), fail_patch, (uint16_t)fail_off);
            if (s->as.try_stmt.err_var && s->as.try_stmt.err_var_len > 0 && err_slot == 0xFFFE) {
                uint16_t nc = str_const(C, s->as.try_stmt.err_var, s->as.try_stmt.err_var_len, s->span);
                emit_op_u16(C, OP_DEF_GLOBAL, nc, s->span);
            }
            compile_block(C, s->as.try_stmt.fail_body, s->as.try_stmt.fail_count);
            patch_jump(C, skip_fail, s->span);

            if (s->as.try_stmt.always_count > 0) {
                compile_block(C, s->as.try_stmt.always_body, s->as.try_stmt.always_count);
            }
            break;
        }
        case STMT_FAIL:
            compile_expr(C, s->as.expr_stmt.value);
            emit_b(C, OP_THROW, s->span);
            break;
        case STMT_LIST_ADD:
            compile_expr(C, s->as.list_op.target);
            compile_expr(C, s->as.list_op.value);
            emit_b(C, OP_LIST_ADD, s->span);
            break;
        case STMT_LIST_REMOVE:
            compile_expr(C, s->as.list_op.target);
            compile_expr(C, s->as.list_op.value);
            emit_b(C, OP_LIST_REMOVE, s->span);
            break;
        case STMT_CLEAR:
            compile_expr(C, s->as.expr_stmt.value);
            emit_b(C, OP_LIST_CLEAR, s->span);
            break;
        case STMT_CHECK: {
            compile_expr(C, s->as.expr_stmt.value);
            uint16_t dc = 0;
            bool got_src = false;
            if (C->err && s->span.file_id < C->err->file_count && s->span.line > 0) {
                const SourceFile *sf = &C->err->files[s->span.file_id];
                const char *p = sf->source;
                const char *end = sf->source + sf->len;
                uint32_t ln = 1;
                while (p < end && ln < s->span.line) {
                    if (*p == '\n') ln++;
                    p++;
                }
                const char *le = p;
                while (le < end && *le != '\n' && *le != '\r') le++;
                while (p < le && (*p == ' ' || *p == '\t')) p++;
                if ((size_t)(le - p) >= 6 && memcmp(p, "check", 5) == 0 && (p[5] == ' ' || p[5] == '\t')) {
                    p += 5;
                    while (p < le && (*p == ' ' || *p == '\t')) p++;
                }
                while (le > p && (le[-1] == ' ' || le[-1] == '\t')) le--;
                if (le > p) {
                    dc = str_const(C, p, (size_t)(le - p), s->span);
                    got_src = true;
                }
            }
            if (!got_src) {
                char dbuf[64];
                snprintf(dbuf, sizeof(dbuf), "line %u", s->span.line);
                dc = cstr_const(C, dbuf, s->span);
            }
            emit_op_u16(C, OP_CHECK, dc, s->span);
            break;
        }
        case STMT_CMD: {
            for (size_t i = 0; i < s->as.cmd.arg_count; i++) {
                compile_expr(C, s->as.cmd.args[i]);
            }
            uint16_t nc = cstr_const(C, s->as.cmd.name, s->span);
            emit_b(C, OP_CMD, s->span);
            emit_u16(C, nc, s->span);
            emit_u16(C, (uint16_t)s->as.cmd.arg_count, s->span);
            break;
        }
        case STMT_ROUTE: {
            ObjString *rn = say_string_copy(C->vm, "<route>", 7);
            ObjFunc *rf = say_func_new(C->vm, rn);
            FuncCompiler rfc;
            fc_init(C, &rfc, rf, false);
            add_local(C, "", 0);
            compile_block(C, s->as.route.body, s->as.route.body_count);
            fc_finish(C, s->span);

            uint16_t mc = cstr_const(C, s->as.route.method ? s->as.route.method : "GET", s->span);
            uint16_t pc = 0;
            if (s->as.route.path && s->as.route.path->kind == EXPR_STRING) {
                pc = str_const(C, s->as.route.path->as.str.chars, s->as.route.path->as.str.len, s->span);
            } else {
                pc = cstr_const(C, "/", s->span);
            }
            uint16_t fc_idx = make_const(C, val_obj((Obj *)rf), s->span);
            emit_b(C, OP_ROUTE, s->span);
            emit_u16(C, mc, s->span);
            emit_u16(C, pc, s->span);
            emit_u16(C, fc_idx, s->span);
            break;
        }
        case STMT_SERVE: {
            compile_expr(C, s->as.serve.port);
            if (s->as.serve.max_reqs) compile_expr(C, s->as.serve.max_reqs);
            else {
                uint16_t z = make_const(C, val_num(0), s->span);
                emit_op_u16(C, OP_CONST, z, s->span);
            }
            emit_b(C, OP_SERVE, s->span);
            break;
        }
        case STMT_USE:
            compile_use(C, s);
            break;
    }
    (void)begin_scope;
    (void)end_scope;
}

bool say_compile(SayVM *vm, const AstProgram *prog, ErrorContext *err, ObjFunc **out_func) {
    Compiler C;
    memset(&C, 0, sizeof(C));
    C.vm = vm;
    C.err = err;

    ObjString *sname = say_string_copy(vm, "<script>", 8);
    ObjFunc *script = say_func_new(vm, sname);

    FuncCompiler fc;
    fc_init(&C, &fc, script, false);
    add_local(&C, "", 0); /* reserve slot 0 */

    for (size_t i = 0; i < prog->count; i++) {
        compile_stmt(&C, prog->stmts[i]);
        if (err->had_error) {
            fc_finish(&C, (SourceSpan){0, 1, 1, 1});
            return false;
        }
    }

    SourceSpan end_sp = {0, 1, 1, 1};
    script->local_count = fc.max_locals;
    emit_b(&C, OP_HALT, end_sp);
    free(fc.locals);
    C.cur = NULL;
    say_gc_pop_temp(&vm->gc, 1);

    *out_func = script;
    return true;
}
