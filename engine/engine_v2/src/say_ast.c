#include "say_ast.h"

void say_arena_init(SayArena *a, size_t default_block_size) {
    a->head = NULL;
    a->default_block_size = default_block_size ? default_block_size : 16384;
    a->total_bytes = 0;
}

void *say_arena_alloc(SayArena *a, size_t size) {
    size_t aligned = (size + 7U) & ~(size_t)7U;
    if (aligned == 0) aligned = 8;
    if (!a->head || a->head->used + aligned > a->head->cap) {
        size_t cap = aligned > a->default_block_size ? aligned : a->default_block_size;
        ArenaBlock *blk = (ArenaBlock *)say_xmalloc(sizeof(ArenaBlock) + cap);
        blk->next = a->head;
        blk->cap = cap;
        blk->used = 0;
        a->head = blk;
        a->total_bytes += sizeof(ArenaBlock) + cap;
    }
    void *ptr = a->head->data + a->head->used;
    a->head->used += aligned;
    memset(ptr, 0, aligned);
    return ptr;
}

char *say_arena_strdup_n(SayArena *a, const char *s, size_t len) {
    char *copy = (char *)say_arena_alloc(a, len + 1);
    if (len > 0 && s) memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

void say_arena_free(SayArena *a) {
    ArenaBlock *blk = a->head;
    while (blk) {
        ArenaBlock *next = blk->next;
        free(blk);
        blk = next;
    }
    a->head = NULL;
    a->total_bytes = 0;
}

void say_ast_program_free(AstProgram *prog) {
    if (!prog) return;
    say_arena_free(&prog->arena);
    prog->stmts = NULL;
    prog->count = 0;
}

static void print_indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("  ", out);
}

static void print_expr(const Expr *e, FILE *out, int depth);
static void print_stmt(const Stmt *s, FILE *out, int depth);

static void print_expr(const Expr *e, FILE *out, int depth) {
    if (!e) {
        print_indent(out, depth);
        fprintf(out, "<null>\n");
        return;
    }
    print_indent(out, depth);
    switch (e->kind) {
        case EXPR_NOTHING:
            fprintf(out, "Nothing\n");
            break;
        case EXPR_BOOL:
            fprintf(out, "Bool(%s)\n", e->as.bool_val ? "yes" : "no");
            break;
        case EXPR_NUMBER:
            fprintf(out, "Number(%.15g)\n", e->as.num_val);
            break;
        case EXPR_STRING:
            fprintf(out, "String(\"%.*s\")\n", (int)e->as.str.len, e->as.str.chars ? e->as.str.chars : "");
            break;
        case EXPR_INTERP:
            fprintf(out, "InterpString(%zu parts)\n", e->as.interp.count);
            for (size_t i = 0; i < e->as.interp.count; i++) {
                print_expr(e->as.interp.parts[i], out, depth + 1);
            }
            break;
        case EXPR_VAR:
            fprintf(out, "Var(%.*s)\n", (int)e->as.var.len, e->as.var.name);
            break;
        case EXPR_LIST:
            fprintf(out, "List(%zu)\n", e->as.list.count);
            for (size_t i = 0; i < e->as.list.count; i++) {
                print_expr(e->as.list.items[i], out, depth + 1);
            }
            break;
        case EXPR_MAP:
            fprintf(out, "Map(%zu)\n", e->as.map.count);
            for (size_t i = 0; i < e->as.map.count; i++) {
                print_indent(out, depth + 1);
                fprintf(out, "Entry:\n");
                print_expr(e->as.map.entries[i].key, out, depth + 2);
                print_expr(e->as.map.entries[i].value, out, depth + 2);
            }
            break;
        case EXPR_UNARY:
            fprintf(out, "Unary(%s)\n", e->as.unary.op);
            print_expr(e->as.unary.right, out, depth + 1);
            break;
        case EXPR_BINARY:
            fprintf(out, "Binary(%s)\n", e->as.binary.op);
            print_expr(e->as.binary.left, out, depth + 1);
            print_expr(e->as.binary.right, out, depth + 1);
            break;
        case EXPR_TERNARY:
            fprintf(out, "Ternary\n");
            print_expr(e->as.ternary.then_expr, out, depth + 1);
            print_expr(e->as.ternary.cond, out, depth + 1);
            print_expr(e->as.ternary.else_expr, out, depth + 1);
            break;
        case EXPR_POSTFIX:
            fprintf(out, "Postfix(%s)\n", e->as.postfix.op);
            print_expr(e->as.postfix.target, out, depth + 1);
            break;
        case EXPR_INDEX:
            fprintf(out, "Index\n");
            print_expr(e->as.index.base, out, depth + 1);
            print_expr(e->as.index.index, out, depth + 1);
            break;
        case EXPR_SLICE:
            fprintf(out, "Slice\n");
            print_expr(e->as.slice.base, out, depth + 1);
            print_expr(e->as.slice.start, out, depth + 1);
            print_expr(e->as.slice.end, out, depth + 1);
            break;
        case EXPR_MEMBER:
            fprintf(out, "Member(.%.*s)\n", (int)e->as.member.name_len, e->as.member.name);
            print_expr(e->as.member.base, out, depth + 1);
            break;
        case EXPR_CALL:
            fprintf(out, "Call(%zu args)\n", e->as.call.arg_count);
            print_expr(e->as.call.callee, out, depth + 1);
            for (size_t i = 0; i < e->as.call.arg_count; i++) {
                print_expr(e->as.call.args[i], out, depth + 1);
            }
            break;
        case EXPR_NEW:
            fprintf(out, "New(%.*s, %zu args)\n",
                    (int)e->as.new_obj.class_len, e->as.new_obj.class_name,
                    e->as.new_obj.arg_count);
            for (size_t i = 0; i < e->as.new_obj.arg_count; i++) {
                print_expr(e->as.new_obj.args[i], out, depth + 1);
            }
            break;
        case EXPR_BUILTIN:
            fprintf(out, "Builtin(%s, %zu args)\n", e->as.builtin.name, e->as.builtin.arg_count);
            for (size_t i = 0; i < e->as.builtin.arg_count; i++) {
                print_expr(e->as.builtin.args[i], out, depth + 1);
            }
            break;
    }
}

static void print_stmt(const Stmt *s, FILE *out, int depth) {
    if (!s) return;
    print_indent(out, depth);
    switch (s->kind) {
        case STMT_SET:
            fprintf(out, "Set(%s)\n", s->as.set.op);
            print_expr(s->as.set.target, out, depth + 1);
            print_expr(s->as.set.value, out, depth + 1);
            break;
        case STMT_KEEP:
            fprintf(out, "Keep(%.*s)\n", (int)s->as.keep.name_len, s->as.keep.name);
            print_expr(s->as.keep.value, out, depth + 1);
            break;
        case STMT_SHOW:
            fprintf(out, "Show\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_EXPR:
            fprintf(out, "ExprStmt\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_CHECK:
            fprintf(out, "Check\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_FAIL:
            fprintf(out, "Fail\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_USE:
            fprintf(out, "Use\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_RETURN:
            fprintf(out, "GiveBack\n");
            if (s->as.ret.value) print_expr(s->as.ret.value, out, depth + 1);
            break;
        case STMT_STOP:
            fprintf(out, "Stop\n");
            break;
        case STMT_SKIP:
            fprintf(out, "Skip\n");
            break;
        case STMT_NOOP:
            fprintf(out, "Noop\n");
            break;
        case STMT_LIST_ADD:
            fprintf(out, "ListAdd\n");
            print_expr(s->as.list_op.value, out, depth + 1);
            print_expr(s->as.list_op.target, out, depth + 1);
            break;
        case STMT_LIST_REMOVE:
            fprintf(out, "ListRemove\n");
            print_expr(s->as.list_op.value, out, depth + 1);
            print_expr(s->as.list_op.target, out, depth + 1);
            break;
        case STMT_CLEAR:
            fprintf(out, "Clear\n");
            print_expr(s->as.expr_stmt.value, out, depth + 1);
            break;
        case STMT_IF:
            fprintf(out, "If(%zu branches)\n", s->as.if_stmt.branch_count);
            for (size_t i = 0; i < s->as.if_stmt.branch_count; i++) {
                print_indent(out, depth + 1);
                fprintf(out, "Branch %zu:\n", i);
                print_expr(s->as.if_stmt.branches[i].cond, out, depth + 2);
                for (size_t j = 0; j < s->as.if_stmt.branches[i].body_count; j++) {
                    print_stmt(s->as.if_stmt.branches[i].body[j], out, depth + 2);
                }
            }
            if (s->as.if_stmt.else_count > 0) {
                print_indent(out, depth + 1);
                fprintf(out, "Otherwise:\n");
                for (size_t j = 0; j < s->as.if_stmt.else_count; j++) {
                    print_stmt(s->as.if_stmt.else_body[j], out, depth + 2);
                }
            }
            break;
        case STMT_MATCH:
            fprintf(out, "Match(%zu cases)\n", s->as.match_stmt.case_count);
            print_expr(s->as.match_stmt.subject, out, depth + 1);
            for (size_t i = 0; i < s->as.match_stmt.case_count; i++) {
                print_indent(out, depth + 1);
                fprintf(out, "Case:\n");
                print_expr(s->as.match_stmt.cases[i].value, out, depth + 2);
                for (size_t j = 0; j < s->as.match_stmt.cases[i].body_count; j++) {
                    print_stmt(s->as.match_stmt.cases[i].body[j], out, depth + 2);
                }
            }
            if (s->as.match_stmt.else_count > 0) {
                print_indent(out, depth + 1);
                fprintf(out, "Otherwise:\n");
                for (size_t j = 0; j < s->as.match_stmt.else_count; j++) {
                    print_stmt(s->as.match_stmt.else_body[j], out, depth + 2);
                }
            }
            break;
        case STMT_REPEAT:
            fprintf(out, "Repeat\n");
            print_expr(s->as.repeat_stmt.count, out, depth + 1);
            for (size_t i = 0; i < s->as.repeat_stmt.body_count; i++) {
                print_stmt(s->as.repeat_stmt.body[i], out, depth + 1);
            }
            break;
        case STMT_WHILE:
            fprintf(out, "While\n");
            print_expr(s->as.while_stmt.cond, out, depth + 1);
            for (size_t i = 0; i < s->as.while_stmt.body_count; i++) {
                print_stmt(s->as.while_stmt.body[i], out, depth + 1);
            }
            break;
        case STMT_FOR_EACH:
            fprintf(out, "ForEach(%.*s)\n", (int)s->as.for_each.var_len, s->as.for_each.var_name);
            print_expr(s->as.for_each.iter, out, depth + 1);
            for (size_t i = 0; i < s->as.for_each.body_count; i++) {
                print_stmt(s->as.for_each.body[i], out, depth + 1);
            }
            break;
        case STMT_TASK_DEF:
            fprintf(out, "TaskDef(%.*s, %zu params)\n",
                    (int)s->as.task_def.name_len, s->as.task_def.name,
                    s->as.task_def.param_count);
            for (size_t i = 0; i < s->as.task_def.body_count; i++) {
                print_stmt(s->as.task_def.body[i], out, depth + 1);
            }
            break;
        case STMT_BLUEPRINT:
            fprintf(out, "Blueprint(%.*s%s%.*s, %zu methods)\n",
                    (int)s->as.blueprint.name_len, s->as.blueprint.name,
                    s->as.blueprint.parent_name ? " from " : "",
                    (int)s->as.blueprint.parent_len,
                    s->as.blueprint.parent_name ? s->as.blueprint.parent_name : "",
                    s->as.blueprint.method_count);
            for (size_t i = 0; i < s->as.blueprint.method_count; i++) {
                print_stmt(s->as.blueprint.methods[i], out, depth + 1);
            }
            break;
        case STMT_TRY:
            fprintf(out, "Try(%zu body, %zu fail, %zu always)\n",
                    s->as.try_stmt.try_count, s->as.try_stmt.fail_count, s->as.try_stmt.always_count);
            for (size_t i = 0; i < s->as.try_stmt.try_count; i++) {
                print_stmt(s->as.try_stmt.try_body[i], out, depth + 1);
            }
            for (size_t i = 0; i < s->as.try_stmt.fail_count; i++) {
                print_stmt(s->as.try_stmt.fail_body[i], out, depth + 1);
            }
            for (size_t i = 0; i < s->as.try_stmt.always_count; i++) {
                print_stmt(s->as.try_stmt.always_body[i], out, depth + 1);
            }
            break;
        case STMT_ROUTE:
            fprintf(out, "Route(%s)\n", s->as.route.method);
            print_expr(s->as.route.path, out, depth + 1);
            for (size_t i = 0; i < s->as.route.body_count; i++) {
                print_stmt(s->as.route.body[i], out, depth + 1);
            }
            break;
        case STMT_SERVE:
            fprintf(out, "Serve\n");
            print_expr(s->as.serve.port, out, depth + 1);
            if (s->as.serve.max_reqs) print_expr(s->as.serve.max_reqs, out, depth + 1);
            break;
        case STMT_CMD:
            fprintf(out, "Cmd(%s, %zu args)\n", s->as.cmd.name, s->as.cmd.arg_count);
            for (size_t i = 0; i < s->as.cmd.arg_count; i++) {
                print_expr(s->as.cmd.args[i], out, depth + 1);
            }
            break;
    }
}

void say_ast_print(const AstProgram *prog, FILE *out) {
    if (!prog || !out) return;
    fprintf(out, "Program(%zu stmts)\n", prog->count);
    for (size_t i = 0; i < prog->count; i++) {
        print_stmt(prog->stmts[i], out, 1);
    }
}
