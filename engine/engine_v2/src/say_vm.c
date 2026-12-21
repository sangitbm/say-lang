#include "say_vm.h"
#include "say_chunk.h"
#include "say_lexer.h"
#include "say_parser.h"
#include "say_compiler.h"
#include "say_stdlib.h"
#include <ctype.h>
#include <math.h>
#include <time.h>

static uint16_t rd_u16(CallFrame *f) {
    uint16_t hi = (uint16_t)f->ip[0];
    uint16_t lo = (uint16_t)f->ip[1];
    f->ip += 2;
    return (uint16_t)((hi << 8) | lo);
}

static void stack_ensure(SayVM *vm, size_t need) {
    if (need <= vm->stack_cap) return;
    size_t nc = vm->stack_cap ? vm->stack_cap : 256;
    while (nc < need) nc *= 2;
    vm->stack = (Value *)say_xrealloc(vm->stack, nc * sizeof(Value));
    for (size_t i = vm->stack_cap; i < nc; i++) vm->stack[i] = val_nothing();
    vm->stack_cap = nc;
}

void say_vm_push(SayVM *vm, Value v) {
    if (vm->stack_top >= vm->stack_cap) stack_ensure(vm, vm->stack_top + 1);
    vm->stack[vm->stack_top++] = v;
}

Value say_vm_pop(SayVM *vm) {
    if (vm->stack_top == 0) return val_nothing();
    return vm->stack[--vm->stack_top];
}

static Value vm_peek(const SayVM *vm, size_t dist) {
    if (dist >= vm->stack_top) return val_nothing();
    return vm->stack[vm->stack_top - 1 - dist];
}

void say_vm_init(SayVM *vm, ErrorContext *err) {
    memset(vm, 0, sizeof(*vm));
    vm->err = err;
    vm->out = stdout;
    vm->max_call_depth = SAY_DEFAULT_MAX_CALL_DEPTH;
    vm->step_limit = SAY_DEFAULT_STEP_LIMIT;
    say_gc_init(&vm->gc);

    /* Allocate intern table, globals, and const flags safely (disable GC until wired) */
    vm->gc.gc_enabled = false;
    vm->gc.strings = say_map_new(vm);
    vm->globals = say_map_new(vm);
    vm->const_flags = say_map_new(vm);
    vm->gc.gc_enabled = true;

    stack_ensure(vm, 256);
    vm->frame_cap = 32;
    vm->frames = (CallFrame *)say_xcalloc(vm->frame_cap, sizeof(CallFrame));
    vm->try_cap = 16;
    vm->tries = (TryHandler *)say_xcalloc(vm->try_cap, sizeof(TryHandler));
    {
        time_t now_t = time(NULL);
        struct tm *lt = localtime(&now_t);
        char d_buf[32], n_buf[64];
        if (lt) {
            strftime(d_buf, sizeof(d_buf), "%Y-%m-%d", lt);
            strftime(n_buf, sizeof(n_buf), "%Y-%m-%d %H:%M:%S", lt);
        } else {
            snprintf(d_buf, sizeof(d_buf), "2026-01-01");
            snprintf(n_buf, sizeof(n_buf), "2026-01-01 00:00:00");
        }
        vm->gc.gc_enabled = false;
        say_map_set(vm, vm->globals, say_string_copy(vm, "today", 5), val_obj((Obj *)say_string_copy(vm, d_buf, strlen(d_buf))));
        say_map_set(vm, vm->globals, say_string_copy(vm, "now", 3), val_obj((Obj *)say_string_copy(vm, n_buf, strlen(n_buf))));
        say_map_set(vm, vm->globals, say_string_copy(vm, "pi", 2), val_num(3.14159265358979323846));
        vm->gc.gc_enabled = true;
    }
}

void say_vm_add_grant(char ***list, size_t *count, const char *value) {
    if (!value || !value[0]) return;
    size_t n = strlen(value);
    char *copy = (char *)say_xmalloc(n + 1);
    memcpy(copy, value, n + 1);
    *list = (char **)say_xrealloc(*list, (*count + 1) * sizeof(char *));
    (*list)[(*count)++] = copy;
}

static void free_grants(char **list, size_t count) {
    for (size_t i = 0; i < count; i++) free(list[i]);
    free(list);
}

void say_vm_free(SayVM *vm) {
    free_grants(vm->allow_read_dirs, vm->allow_read_count);
    free_grants(vm->allow_write_dirs, vm->allow_write_count);
    free_grants(vm->allow_env_keys, vm->allow_env_count);
    free_grants(vm->imported, vm->imported_count);
    say_gc_free_all(&vm->gc);
    free(vm->stack);
    free(vm->frames);
    free(vm->tries);
    free(vm->routes);
    sb_free(&vm->turtle.svg);
    memset(vm, 0, sizeof(*vm));
}

void say_vm_mark_roots(SayVM *vm) {
    SayGC *gc = &vm->gc;
    for (size_t i = 0; i < vm->stack_top; i++) {
        say_gc_mark_value(gc, vm->stack[i]);
    }
    for (size_t i = 0; i < vm->frame_count; i++) {
        say_gc_mark_obj(gc, (Obj *)vm->frames[i].func);
    }
    for (size_t i = 0; i < vm->try_count; i++) {
        say_gc_mark_obj(gc, (Obj *)vm->tries[i].func);
    }
    for (size_t i = 0; i < vm->route_count; i++) {
        say_gc_mark_obj(gc, (Obj *)vm->routes[i].method);
        say_gc_mark_obj(gc, (Obj *)vm->routes[i].path);
        say_gc_mark_obj(gc, (Obj *)vm->routes[i].handler);
    }
    say_gc_mark_obj(gc, (Obj *)vm->globals);
    say_gc_mark_obj(gc, (Obj *)vm->const_flags);
    say_gc_mark_obj(gc, (Obj *)vm->last_runtime_err);
    say_gc_mark_value(gc, vm->last_return);
}

static bool unwind_to_try(SayVM *vm, ObjString *err_msg) {
    if (vm->try_count == 0) return false;
    TryHandler h = vm->tries[--vm->try_count];
    vm->frame_count = h.frame_depth;
    vm->stack_top = h.stack_top;
    if (vm->stack_top < vm->frames[vm->frame_count - 1].base_slot + (size_t)vm->frames[vm->frame_count - 1].func->local_count) {
        vm->stack_top = vm->frames[vm->frame_count - 1].base_slot + (size_t)vm->frames[vm->frame_count - 1].func->local_count;
    }
    CallFrame *f = &vm->frames[vm->frame_count - 1];
    f->ip = h.handler_ip;
    Value ev = val_obj((Obj *)err_msg);
    if (h.err_slot == -2) {
        /* Global `as err` binding: push value for OP_DEF_GLOBAL */
        say_vm_push(vm, ev);
    } else if (h.err_slot >= 0) {
        size_t abs_slot = f->base_slot + (size_t)h.err_slot;
        stack_ensure(vm, abs_slot + 1);
        vm->stack[abs_slot] = ev;
    }
    vm->has_runtime_err = false;
    return true;
}

void say_vm_runtime_error(SayVM *vm, SourceSpan span, const char *msg, const char *hint) {
    ObjString *s = say_string_copy(vm, msg ? msg : "runtime error", msg ? strlen(msg) : 13);
    vm->last_runtime_err = s;
    vm->last_span = span;
    if (unwind_to_try(vm, s)) {
        return;
    }
    vm->has_runtime_err = true;
    if (vm->err && !vm->err->had_error) {
        say_err_report(vm->err, span, s->chars, hint);
    }
}

static bool val_to_num(Value v, double *out) {
    if (v.type == VAL_NUM) { *out = v.as.num; return true; }
    if (v.type == VAL_BOOL) { *out = v.as.b ? 1.0 : 0.0; return true; }
    if (is_obj_type(v, OBJ_STRING)) {
        const char *s = as_string(v)->chars;
        if (as_string(v)->len == 0) return false;
        char *end = NULL;
        double d = strtod(s, &end);
        if (end && *end == '\0') { *out = d; return true; }
    }
    return false;
}

static bool const_time_eq(const char *a, size_t la, const char *b, size_t lb) {
    unsigned char diff = (la == lb) ? 0u : 1u;
    size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0u;
}

static int cmp_values(Value a, Value b) {
    if (a.type == VAL_NUM && b.type == VAL_NUM) {
        if (a.as.num < b.as.num) return -1;
        if (a.as.num > b.as.num) return 1;
        return 0;
    }
    StrBuf sa, sb;
    sb_init(&sa);
    sb_init(&sb);
    say_val_to_str(a, &sa, 0);
    say_val_to_str(b, &sb, 0);
    int r = strcmp(sa.data ? sa.data : "", sb.data ? sb.data : "");
    sb_free(&sa);
    sb_free(&sb);
    return r;
}

static void qsort_values(Value *arr, size_t n) {
    if (n <= 1) return;
    /* Iterative quicksort to avoid C stack overflow on large lists */
    typedef struct { size_t lo, hi; } Range;
    size_t cap = 64, top = 0;
    Range *stk = (Range *)say_xmalloc(cap * sizeof(Range));
    stk[top++] = (Range){0, n - 1};
    while (top > 0) {
        Range r = stk[--top];
        if (r.lo >= r.hi) continue;
        Value pivot = arr[r.lo + (r.hi - r.lo) / 2];
        size_t i = r.lo, j = r.hi;
        while (i <= j) {
            while (cmp_values(arr[i], pivot) < 0) i++;
            while (cmp_values(arr[j], pivot) > 0) j--;
            if (i <= j) {
                Value t = arr[i]; arr[i] = arr[j]; arr[j] = t;
                i++;
                if (j == 0) break;
                j--;
            }
        }
        if (top + 2 >= cap) {
            cap *= 2;
            stk = (Range *)say_xrealloc(stk, cap * sizeof(Range));
        }
        if (r.lo < j) stk[top++] = (Range){r.lo, j};
        if (i < r.hi) stk[top++] = (Range){i, r.hi};
    }
    free(stk);
}

static ObjFunc *lookup_method(ObjBlueprint *bp, ObjString *name) {
    while (bp) {
        Value mv;
        if (say_map_get(bp->methods, name, &mv) && is_obj_type(mv, OBJ_FUNC)) {
            return as_func(mv);
        }
        bp = bp->parent;
    }
    return NULL;
}

static bool call_func(SayVM *vm, ObjFunc *fn, int argc, bool has_receiver, SourceSpan span) {
    if (vm->frame_count >= vm->max_call_depth) {
        say_vm_runtime_error(vm, span, "Recursion limit reached (too many nested task calls).",
                             "Add a base case to stop recursion.");
        return false;
    }
    if (argc < fn->min_arity || argc > fn->arity) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Task '%s' expected %d argument(s), got %d.",
                 fn->name ? fn->name->chars : "<task>", fn->arity, argc);
        say_vm_runtime_error(vm, span, msg, "Check the number of arguments passed.");
        return false;
    }
    size_t base_slot = vm->stack_top - (size_t)argc - 1;
    (void)has_receiver;

    /* Fill default values for omitted trailing parameters */
    for (int i = argc; i < fn->arity; i++) {
        Value dv = fn->defaults ? fn->defaults[i] : val_nothing();
        say_vm_push(vm, dv);
    }
    /* Reserve remaining local slots initialized to nothing */
    size_t total_needed = base_slot + (size_t)(fn->local_count > fn->arity + 1 ? fn->local_count : fn->arity + 1);
    stack_ensure(vm, total_needed);
    while (vm->stack_top < total_needed) {
        vm->stack[vm->stack_top++] = val_nothing();
    }

    if (vm->frame_count == vm->frame_cap) {
        vm->frame_cap *= 2;
        vm->frames = (CallFrame *)say_xrealloc(vm->frames, vm->frame_cap * sizeof(CallFrame));
    }
    CallFrame *nf = &vm->frames[vm->frame_count++];
    nf->func = fn;
    nf->ip = fn->chunk.code;
    nf->base_slot = base_slot;
    return true;
}

static bool call_builtin(SayVM *vm, ObjString *name_obj, int argc, SourceSpan span) {
    const char *name = name_obj->chars;
    size_t first_idx = vm->stack_top - (size_t)argc;
    Value *args = &vm->stack[first_idx];
    Value res = val_nothing();

    if (strcmp(name, "length of") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_STRING)) res = val_num((double)as_string(args[0])->len);
        else if (is_obj_type(args[0], OBJ_LIST)) res = val_num((double)as_list(args[0])->count);
        else if (is_obj_type(args[0], OBJ_MAP)) res = val_num((double)as_map(args[0])->count);
        else res = val_num(0);
    } else if (strcmp(name, "first of") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_LIST) && as_list(args[0])->count > 0)
            res = as_list(args[0])->items[0];
        else if (is_obj_type(args[0], OBJ_STRING) && as_string(args[0])->len > 0)
            res = val_obj((Obj *)say_string_copy(vm, as_string(args[0])->chars, 1));
    } else if (strcmp(name, "last of") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_LIST) && as_list(args[0])->count > 0)
            res = as_list(args[0])->items[as_list(args[0])->count - 1];
        else if (is_obj_type(args[0], OBJ_STRING) && as_string(args[0])->len > 0) {
            ObjString *s = as_string(args[0]);
            res = val_obj((Obj *)say_string_copy(vm, s->chars + s->len - 1, 1));
        }
    } else if (strcmp(name, "upper") == 0 && argc == 1) {
        StrBuf sb; sb_init(&sb); say_val_to_str(args[0], &sb, 0);
        for (size_t i = 0; i < sb.len; i++) sb.data[i] = (char)toupper((unsigned char)sb.data[i]);
        res = val_obj((Obj *)say_string_copy(vm, sb.data ? sb.data : "", sb.len));
        sb_free(&sb);
    } else if (strcmp(name, "lower") == 0 && argc == 1) {
        StrBuf sb; sb_init(&sb); say_val_to_str(args[0], &sb, 0);
        for (size_t i = 0; i < sb.len; i++) sb.data[i] = (char)tolower((unsigned char)sb.data[i]);
        res = val_obj((Obj *)say_string_copy(vm, sb.data ? sb.data : "", sb.len));
        sb_free(&sb);
    } else if (strcmp(name, "trim") == 0 && argc == 1) {
        StrBuf sb; sb_init(&sb); say_val_to_str(args[0], &sb, 0);
        size_t s = 0, e = sb.len;
        while (s < e && isspace((unsigned char)sb.data[s])) s++;
        while (e > s && isspace((unsigned char)sb.data[e - 1])) e--;
        res = val_obj((Obj *)say_string_copy(vm, (sb.data ? sb.data : "") + s, e - s));
        sb_free(&sb);
    } else if (strcmp(name, "split") == 0 && argc == 2) {
        StrBuf sa, sb; sb_init(&sa); sb_init(&sb);
        say_val_to_str(args[0], &sa, 0);
        say_val_to_str(args[1], &sb, 0);
        ObjList *list = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)list));
        const char *p = sa.data ? sa.data : "";
        const char *sep = sb.data ? sb.data : "";
        size_t sepl = sb.len;
        if (sepl == 0) {
            for (size_t i = 0; i < sa.len; i++) {
                ObjString *ch = say_string_copy(vm, p + i, 1);
                say_list_push(vm, list, val_obj((Obj *)ch));
            }
        } else {
            const char *cur = p;
            while (1) {
                const char *hit = strstr(cur, sep);
                if (!hit) {
                    ObjString *part = say_string_copy(vm, cur, strlen(cur));
                    say_list_push(vm, list, val_obj((Obj *)part));
                    break;
                }
                ObjString *part = say_string_copy(vm, cur, (size_t)(hit - cur));
                say_list_push(vm, list, val_obj((Obj *)part));
                cur = hit + sepl;
            }
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)list);
        sb_free(&sa);
        sb_free(&sb);
    } else if (strcmp(name, "join") == 0 && (argc == 1 || argc == 2)) {
        StrBuf out; sb_init(&out);
        StrBuf sep; sb_init(&sep);
        if (argc == 2) say_val_to_str(args[1], &sep, 0);
        else sb_append_s(&sep, ", ");
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *l = as_list(args[0]);
            for (size_t i = 0; i < l->count; i++) {
                if (i > 0 && sep.len > 0) sb_append_n(&out, sep.data, sep.len);
                say_val_to_str(l->items[i], &out, 0);
            }
        }
        res = val_obj((Obj *)say_string_copy(vm, out.data ? out.data : "", out.len));
        sb_free(&out);
        sb_free(&sep);
    } else if (strcmp(name, "replace") == 0 && argc == 3) {
        StrBuf src, from, to, out;
        sb_init(&src); sb_init(&from); sb_init(&to); sb_init(&out);
        say_val_to_str(args[0], &from, 0);
        say_val_to_str(args[1], &to, 0);
        say_val_to_str(args[2], &src, 0);
        const char *cur = src.data ? src.data : "";
        if (from.len == 0) {
            if (src.data && src.len > 0) sb_append_n(&out, src.data, src.len);
        } else {
            while (1) {
                const char *hit = strstr(cur, from.data);
                if (!hit) { sb_append_s(&out, cur); break; }
                sb_append_n(&out, cur, (size_t)(hit - cur));
                sb_append_n(&out, to.data ? to.data : "", to.len);
                cur = hit + from.len;
            }
        }
        res = val_obj((Obj *)say_string_copy(vm, out.data ? out.data : "", out.len));
        sb_free(&src); sb_free(&from); sb_free(&to); sb_free(&out);
    } else if (strcmp(name, "range") == 0 && argc >= 2) {
        double a = 0, b = 0, step = 1;
        val_to_num(args[0], &a);
        val_to_num(args[1], &b);
        if (argc >= 3) val_to_num(args[2], &step);
        ObjList *list = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)list));
        if (step == 0 || isnan(step) || isinf(step) || isnan(a) || isnan(b)) {
            say_gc_pop_temp(&vm->gc, 1);
            say_vm_runtime_error(vm, span, "Invalid range arguments.", NULL);
            return false;
        }
        double est = fabs((b - a) / step);
        if (est > 1000000.0) {
            say_gc_pop_temp(&vm->gc, 1);
            say_vm_runtime_error(vm, span, "Range size exceeds limit (max 1,000,000 elements).", NULL);
            return false;
        }
        if (step > 0) {
            for (double x = a; x <= b + 1e-12; x += step) say_list_push(vm, list, val_num(x));
        } else {
            for (double x = a; x >= b - 1e-12; x += step) say_list_push(vm, list, val_num(x));
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)list);
    } else if (strcmp(name, "sort") == 0 && argc == 1) {
        ObjList *out = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *src = as_list(args[0]);
            for (size_t i = 0; i < src->count; i++) say_list_push(vm, out, src->items[i]);
            qsort_values(out->items, out->count);
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)out);
    } else if (strcmp(name, "reverse") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *src = as_list(args[0]);
            ObjList *out = say_list_new(vm);
            say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
            for (size_t i = src->count; i > 0; i--) say_list_push(vm, out, src->items[i - 1]);
            say_gc_pop_temp(&vm->gc, 1);
            res = val_obj((Obj *)out);
        } else {
            StrBuf sb, rev; sb_init(&sb); sb_init(&rev);
            say_val_to_str(args[0], &sb, 0);
            for (size_t i = sb.len; i > 0; i--) sb_append_c(&rev, sb.data[i - 1]);
            res = val_obj((Obj *)say_string_copy(vm, rev.data ? rev.data : "", rev.len));
            sb_free(&sb); sb_free(&rev);
        }
    } else if (strcmp(name, "unique") == 0 && argc == 1) {
        ObjList *out = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *src = as_list(args[0]);
            for (size_t i = 0; i < src->count; i++) {
                bool seen = false;
                for (size_t j = 0; j < out->count; j++) {
                    if (say_val_equal(src->items[i], out->items[j])) { seen = true; break; }
                }
                if (!seen) say_list_push(vm, out, src->items[i]);
            }
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)out);
    } else if (strcmp(name, "sum of") == 0 && argc == 1) {
        double s = 0;
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *l = as_list(args[0]);
            for (size_t i = 0; i < l->count; i++) { double d = 0; if (val_to_num(l->items[i], &d)) s += d; }
        }
        res = val_num(s);
    } else if (strcmp(name, "average of") == 0 && argc == 1) {
        double s = 0; size_t c = 0;
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *l = as_list(args[0]);
            for (size_t i = 0; i < l->count; i++) { double d = 0; if (val_to_num(l->items[i], &d)) { s += d; c++; } }
        }
        res = val_num(c ? s / (double)c : 0);
    } else if (strcmp(name, "min of") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_LIST) && as_list(args[0])->count > 0) {
            ObjList *l = as_list(args[0]);
            res = l->items[0];
            for (size_t i = 1; i < l->count; i++) if (cmp_values(l->items[i], res) < 0) res = l->items[i];
        }
    } else if (strcmp(name, "max of") == 0 && argc == 1) {
        if (is_obj_type(args[0], OBJ_LIST) && as_list(args[0])->count > 0) {
            ObjList *l = as_list(args[0]);
            res = l->items[0];
            for (size_t i = 1; i < l->count; i++) if (cmp_values(l->items[i], res) > 0) res = l->items[i];
        }
    } else if (strcmp(name, "keys of") == 0 && argc == 1) {
        ObjList *out = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
        if (is_obj_type(args[0], OBJ_MAP)) {
            ObjMap *m = as_map(args[0]);
            for (size_t i = 0; i < m->order_count; i++) say_list_push(vm, out, val_obj((Obj *)m->order[i]));
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)out);
    } else if (strcmp(name, "counts of") == 0 && argc == 1) {
        ObjMap *m = say_map_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)m));
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *l = as_list(args[0]);
            for (size_t i = 0; i < l->count; i++) {
                StrBuf kb; sb_init(&kb);
                say_val_to_str(l->items[i], &kb, 0);
                ObjString *ks = say_string_copy(vm, kb.data ? kb.data : "", kb.len);
                sb_free(&kb);
                Value cur;
                double cnt = say_map_get(m, ks, &cur) && cur.type == VAL_NUM ? cur.as.num : 0;
                say_map_set(vm, m, ks, val_num(cnt + 1));
            }
        }
        say_gc_pop_temp(&vm->gc, 1);
        res = val_obj((Obj *)m);
    } else if (strcmp(name, "type of") == 0 && argc == 1) {
        const char *t = "nothing";
        if (args[0].type == VAL_NUM) t = "number";
        else if (args[0].type == VAL_BOOL) t = "bool";
        else if (is_obj_type(args[0], OBJ_STRING)) t = "text";
        else if (is_obj_type(args[0], OBJ_LIST)) t = "list";
        else if (is_obj_type(args[0], OBJ_MAP)) t = "map";
        else if (is_obj_type(args[0], OBJ_FUNC)) t = "task";
        else if (is_obj_type(args[0], OBJ_BLUEPRINT)) t = "blueprint";
        else if (is_obj_type(args[0], OBJ_INSTANCE)) {
            ObjInstance *inst = as_instance(args[0]);
            t = (inst->bp && inst->bp->name) ? inst->bp->name->chars : "object";
        }
        res = val_obj((Obj *)say_string_copy(vm, t, strlen(t)));
    } else if (strcmp(name, "as number") == 0 && argc == 1) {
        double d = 0;
        if (!val_to_num(args[0], &d)) {
            say_vm_runtime_error(vm, span, "Cannot convert value to a number.",
                                 "Make sure the text contains only digits.");
            return false;
        }
        res = val_num(d);
    } else if (strcmp(name, "as text") == 0 && argc == 1) {
        StrBuf sb; sb_init(&sb); say_val_to_str(args[0], &sb, 0);
        res = val_obj((Obj *)say_string_copy(vm, sb.data ? sb.data : "", sb.len));
        sb_free(&sb);
    } else if (strcmp(name, "as bool") == 0 && argc == 1) {
        res = val_bool(say_val_truthy(args[0]));
    } else if (strcmp(name, "sqrt") == 0 && argc == 1) {
        double d = 0; val_to_num(args[0], &d); res = val_num(sqrt(d));
    } else if (strcmp(name, "floor") == 0 && argc == 1) {
        double d = 0; val_to_num(args[0], &d); res = val_num(floor(d));
    } else if (strcmp(name, "ceil") == 0 && argc == 1) {
        double d = 0; val_to_num(args[0], &d); res = val_num(ceil(d));
    } else if (strcmp(name, "abs") == 0 && argc == 1) {
        double d = 0; val_to_num(args[0], &d); res = val_num(fabs(d));
    } else if (strcmp(name, "round") == 0 && argc == 1) {
        double d = 0; val_to_num(args[0], &d); res = val_num(floor(d + 0.5));
    } else if (strcmp(name, "pi") == 0 && argc == 0) {
        res = val_num(3.14159265358979323846);
    } else if (strcmp(name, "secure equals") == 0 && argc == 2) {
        StrBuf sa, sb; sb_init(&sa); sb_init(&sb);
        say_val_to_str(args[0], &sa, 0);
        say_val_to_str(args[1], &sb, 0);
        bool eq = const_time_eq(sa.data ? sa.data : "", sa.len, sb.data ? sb.data : "", sb.len);
        sb_free(&sa); sb_free(&sb);
        res = val_bool(eq);
    } else {
        bool handled = false;
        if (!say_stdlib_builtin(vm, name_obj, args, argc, span, &res, &handled)) {
            return false;
        }
        if (!handled) {
            char msg[160];
            snprintf(msg, sizeof(msg), "Unknown built-in '%s'.", name);
            say_vm_runtime_error(vm, span, msg, "Check the built-in name spelling.");
            return false;
        }
    }

    vm->stack_top = first_idx;
    say_vm_push(vm, res);
    return true;
}

static int edit_distance(const char *a, size_t la, const char *b, size_t lb) {
    if (la > 64 || lb > 64) return 99;
    int dp[65];
    for (size_t j = 0; j <= lb; j++) dp[j] = (int)j;
    for (size_t i = 1; i <= la; i++) {
        int prev = dp[0];
        dp[0] = (int)i;
        for (size_t j = 1; j <= lb; j++) {
            int tmp = dp[j];
            int cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            int del = dp[j] + 1;
            int ins = dp[j - 1] + 1;
            int sub = prev + cost;
            int m = del < ins ? del : ins;
            dp[j] = m < sub ? m : sub;
            prev = tmp;
        }
    }
    return dp[lb];
}

static const char *find_typo_suggestion(const SayVM *vm, const char *name, size_t len) {
    const ObjMap *m = vm->globals;
    if (!m || m->order_count == 0) return NULL;
    const char *best = NULL;
    int best_d = 3; /* max edit distance 2 */
    for (size_t i = 0; i < m->order_count; i++) {
        const ObjString *k = m->order[i];
        if (!k || k->len == 0) continue;
        if (k->len == len && memcmp(k->chars, name, len) == 0) continue;
        int d = edit_distance(name, len, k->chars, k->len);
        if (d < best_d) {
            best_d = d;
            best = k->chars;
        }
    }
    return best;
}

/* `say step`: show the next source line and the current variables, then wait.
   Returns false when the user chose to quit. */
static bool step_pause(SayVM *vm, SourceSpan sp) {
    const char *fname = "<script>";
    const char *line = "";
    size_t line_len = 0;
    if (vm->err && sp.file_id < vm->err->file_count) {
        const SourceFile *sf = &vm->err->files[sp.file_id];
        fname = sf->name ? sf->name : fname;
        const char *p = sf->source;
        const char *end = sf->source + sf->len;
        uint32_t cur = 1;
        while (p < end && cur < sp.line) { if (*p == '\n') cur++; p++; }
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        line = p;
        while (p < end && *p != '\n' && *p != '\r') p++;
        line_len = (size_t)(p - line);
    }
    printf("\n[step %s:%u] %.*s\n", fname, (unsigned)sp.line, (int)line_len, line);
    if (vm->globals && vm->globals->order_count > 0) {
        bool any = false;
        for (size_t i = vm->step_hide_globals; i < vm->globals->order_count; i++) {
            ObjString *k = vm->globals->order[i];
            Value v;
            if (!k || !say_map_get(vm->globals, k, &v)) continue;
            if (strcmp(k->chars, "args") == 0) continue;
            if (is_obj_type(v, OBJ_FUNC) || is_obj_type(v, OBJ_BLUEPRINT)) continue;
            StrBuf sb; sb_init(&sb);
            say_val_to_str(v, &sb, 0);
            if (!any) { printf("  vars:"); any = true; }
            printf(" %s=%.60s", k->chars, sb.data ? sb.data : "");
            sb_free(&sb);
        }
        if (any) printf("\n");
    }
    printf("  (Enter=next, c=continue, q=quit) > ");
    fflush(stdout);
    char cmd[64];
    if (!fgets(cmd, sizeof(cmd), stdin)) return false;
    if (cmd[0] == 'q' || cmd[0] == 'Q') return false;
    if (cmd[0] == 'c' || cmd[0] == 'C') vm->step_mode = false;
    return true;
}

bool say_vm_exec(SayVM *vm, ObjFunc *script) {
    vm->has_runtime_err = false;
    vm->step_count = 0;
    vm->frame_count = 0;
    vm->try_count = 0;
    vm->stack_top = 0;

    say_vm_push(vm, val_obj((Obj *)script));
    size_t init_need = (size_t)(script->local_count > 1 ? script->local_count : 1);
    stack_ensure(vm, init_need);
    while (vm->stack_top < init_need) vm->stack[vm->stack_top++] = val_nothing();

    CallFrame *f = &vm->frames[vm->frame_count++];
    f->func = script;
    f->ip = script->chunk.code;
    f->base_slot = 0;

    for (;;) {
        f = &vm->frames[vm->frame_count - 1];
        size_t off = (size_t)(f->ip - f->func->chunk.code);
        SourceSpan sp = off < f->func->chunk.count ? f->func->chunk.spans[off] : (SourceSpan){0, 1, 1, 1};
        uint8_t op = *f->ip++;

        if (vm->step_mode && sp.line > 0 && op != OP_HALT &&
            (sp.line != vm->step_last_line || sp.file_id != vm->step_last_file)) {
            vm->step_last_line = sp.line;
            vm->step_last_file = sp.file_id;
            if (!step_pause(vm, sp)) {
                vm->step_quit = true;
                return true;
            }
        }

        if (vm->safe_mode && ++vm->step_count > vm->step_limit) {
            say_vm_runtime_error(vm, sp, "Step limit exceeded in --safe mode.",
                                 "Check for an infinite loop or raise the step limit.");
            if (vm->has_runtime_err) return false;
            continue;
        }

        switch (op) {
            case OP_HALT:
                if (vm->out && (vm->checks_passed + vm->checks_failed) > 0) {
                    fprintf(vm->out, "\nChecks: %d/%d passed\n",
                            vm->checks_passed, vm->checks_passed + vm->checks_failed);
                }
                return !vm->has_runtime_err;
            case OP_CONST: {
                uint16_t idx = rd_u16(f);
                say_vm_push(vm, f->func->chunk.consts[idx]);
                break;
            }
            case OP_NOTHING: say_vm_push(vm, val_nothing()); break;
            case OP_TRUE:    say_vm_push(vm, val_bool(true)); break;
            case OP_FALSE:   say_vm_push(vm, val_bool(false)); break;
            case OP_POP:     (void)say_vm_pop(vm); break;
            case OP_DUP:     say_vm_push(vm, vm_peek(vm, 0)); break;

            case OP_GET_LOCAL: {
                uint16_t slot = rd_u16(f);
                say_vm_push(vm, vm->stack[f->base_slot + slot]);
                break;
            }
            case OP_SET_LOCAL: {
                uint16_t slot = rd_u16(f);
                Value v = say_vm_pop(vm);
                size_t abs = f->base_slot + slot;
                stack_ensure(vm, abs + 1);
                vm->stack[abs] = v;
                break;
            }
            case OP_GET_GLOBAL: {
                uint16_t nc = rd_u16(f);
                ObjString *name = as_string(f->func->chunk.consts[nc]);
                Value v;
                if (!say_map_get(vm->globals, name, &v)) {
                    char msg[160];
                    char hint[224];
                    snprintf(msg, sizeof(msg), "I don't know what '%s' is.", name->chars);
                    const char *sug = find_typo_suggestion(vm, name->chars, name->len);
                    if (sug) {
                        snprintf(hint, sizeof(hint), "Did you mean \"%s\"? (Or create it with: set %s = ...)", sug, name->chars);
                    } else {
                        snprintf(hint, sizeof(hint), "Define it first with: set %s = value", name->chars);
                    }
                    say_vm_runtime_error(vm, sp, msg, hint);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, v);
                break;
            }
            case OP_DEF_GLOBAL: {
                uint16_t nc = rd_u16(f);
                ObjString *name = as_string(f->func->chunk.consts[nc]);
                Value flag;
                if (say_map_get(vm->const_flags, name, &flag) && say_val_truthy(flag)) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "Cannot change constant '%s' created with 'keep'.", name->chars);
                    say_vm_runtime_error(vm, sp, msg, "Use 'set' instead of 'keep' if this value needs to change.");
                    if (vm->has_runtime_err) return false;
                    break;
                }
                Value v = say_vm_pop(vm);
                say_map_set(vm, vm->globals, name, v);
                break;
            }
            case OP_DEF_CONST: {
                uint16_t nc = rd_u16(f);
                ObjString *name = as_string(f->func->chunk.consts[nc]);
                Value flag;
                if (say_map_get(vm->const_flags, name, &flag) && say_val_truthy(flag)) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "Constant '%s' is already defined with 'keep'.", name->chars);
                    say_vm_runtime_error(vm, sp, msg, "Constants cannot be redefined.");
                    if (vm->has_runtime_err) return false;
                    break;
                }
                Value v = say_vm_pop(vm);
                if (is_obj_type(v, OBJ_LIST)) as_list(v)->is_const = true;
                say_map_set(vm, vm->globals, name, v);
                say_map_set(vm, vm->const_flags, name, val_bool(true));
                break;
            }
            case OP_SET_GLOBAL: {
                uint16_t nc = rd_u16(f);
                ObjString *name = as_string(f->func->chunk.consts[nc]);
                Value v = say_vm_pop(vm);
                say_map_set(vm, vm->globals, name, v);
                break;
            }

            case OP_BUILD_LIST: {
                uint16_t count = rd_u16(f);
                ObjList *list = say_list_new(vm);
                say_gc_push_temp(&vm->gc, val_obj((Obj *)list));
                size_t start = vm->stack_top - count;
                for (uint16_t i = 0; i < count; i++) {
                    say_list_push(vm, list, vm->stack[start + i]);
                }
                vm->stack_top = start;
                say_gc_pop_temp(&vm->gc, 1);
                say_vm_push(vm, val_obj((Obj *)list));
                break;
            }
            case OP_BUILD_MAP: {
                uint16_t pairs = rd_u16(f);
                ObjMap *map = say_map_new(vm);
                say_gc_push_temp(&vm->gc, val_obj((Obj *)map));
                size_t start = vm->stack_top - (size_t)pairs * 2;
                for (uint16_t i = 0; i < pairs; i++) {
                    Value k = vm->stack[start + i * 2];
                    Value v = vm->stack[start + i * 2 + 1];
                    StrBuf kb; sb_init(&kb);
                    say_val_to_str(k, &kb, 0);
                    ObjString *ks = say_string_copy(vm, kb.data ? kb.data : "", kb.len);
                    sb_free(&kb);
                    say_map_set(vm, map, ks, v);
                }
                vm->stack_top = start;
                say_gc_pop_temp(&vm->gc, 1);
                say_vm_push(vm, val_obj((Obj *)map));
                break;
            }
            case OP_BUILD_STR: {
                uint16_t parts = rd_u16(f);
                StrBuf out; sb_init(&out);
                size_t start = vm->stack_top - parts;
                for (uint16_t i = 0; i < parts; i++) {
                    say_val_to_str(vm->stack[start + i], &out, 0);
                }
                vm->stack_top = start;
                ObjString *s = say_string_copy(vm, out.data ? out.data : "", out.len);
                sb_free(&out);
                say_vm_push(vm, val_obj((Obj *)s));
                break;
            }
            case OP_INDEX_GET: {
                Value idx = say_vm_pop(vm);
                Value base = say_vm_pop(vm);
                if (is_obj_type(base, OBJ_LIST) && idx.type == VAL_NUM) {
                    ObjList *l = as_list(base);
                    long i = (long)floor(idx.as.num);
                    if (i < 0) i += (long)l->count;
                    if (i < 0 || (size_t)i >= l->count) {
                        say_vm_runtime_error(vm, sp, "List index out of range.",
                                             "Check the list length with 'length of'.");
                        if (vm->has_runtime_err) return false;
                        break;
                    }
                    say_vm_push(vm, l->items[i]);
                } else if (is_obj_type(base, OBJ_STRING) && idx.type == VAL_NUM) {
                    ObjString *s = as_string(base);
                    long i = (long)floor(idx.as.num);
                    if (i < 0) i += (long)s->len;
                    if (i < 0 || (size_t)i >= s->len) {
                        say_vm_runtime_error(vm, sp, "Text index out of range.", NULL);
                        if (vm->has_runtime_err) return false;
                        break;
                    }
                    say_vm_push(vm, val_obj((Obj *)say_string_copy(vm, s->chars + i, 1)));
                } else if (is_obj_type(base, OBJ_MAP)) {
                    StrBuf kb; sb_init(&kb);
                    say_val_to_str(idx, &kb, 0);
                    ObjString *ks = say_string_copy(vm, kb.data ? kb.data : "", kb.len);
                    sb_free(&kb);
                    Value v;
                    say_vm_push(vm, say_map_get(as_map(base), ks, &v) ? v : val_nothing());
                } else {
                    say_vm_push(vm, val_nothing());
                }
                break;
            }
            case OP_SLICE: {
                Value ev = say_vm_pop(vm);
                Value sv = say_vm_pop(vm);
                Value base = say_vm_pop(vm);
                long s = sv.type == VAL_NUM ? (long)floor(sv.as.num) : 0;
                long e = ev.type == VAL_NUM ? (long)floor(ev.as.num) : 0;
                if (is_obj_type(base, OBJ_LIST)) {
                    ObjList *l = as_list(base);
                    if (s < 0) s = 0;
                    if (e > (long)l->count) e = (long)l->count;
                    ObjList *out = say_list_new(vm);
                    say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
                    for (long i = s; i < e; i++) say_list_push(vm, out, l->items[i]);
                    say_gc_pop_temp(&vm->gc, 1);
                    say_vm_push(vm, val_obj((Obj *)out));
                } else if (is_obj_type(base, OBJ_STRING)) {
                    ObjString *str = as_string(base);
                    if (s < 0) s = 0;
                    if (e > (long)str->len) e = (long)str->len;
                    size_t n = (e > s) ? (size_t)(e - s) : 0;
                    say_vm_push(vm, val_obj((Obj *)say_string_copy(vm, str->chars + s, n)));
                } else {
                    say_vm_push(vm, val_nothing());
                }
                break;
            }
            case OP_GET_PROP: {
                uint16_t nc = rd_u16(f);
                ObjString *prop = as_string(f->func->chunk.consts[nc]);
                Value obj = say_vm_pop(vm);
                Value v = val_nothing();
                if (is_obj_type(obj, OBJ_INSTANCE)) {
                    if (!say_map_get(as_instance(obj)->fields, prop, &v)) v = val_nothing();
                } else if (is_obj_type(obj, OBJ_MAP)) {
                    if (!say_map_get(as_map(obj), prop, &v)) v = val_nothing();
                } else if (is_obj_type(obj, OBJ_LIST) && strcmp(prop->chars, "length") == 0) {
                    v = val_num((double)as_list(obj)->count);
                } else if (is_obj_type(obj, OBJ_STRING) && strcmp(prop->chars, "length") == 0) {
                    v = val_num((double)as_string(obj)->len);
                }
                say_vm_push(vm, v);
                break;
            }
            case OP_SET_PROP: {
                uint16_t nc = rd_u16(f);
                ObjString *prop = as_string(f->func->chunk.consts[nc]);
                Value val = say_vm_pop(vm);
                Value obj = say_vm_pop(vm);
                if (is_obj_type(obj, OBJ_INSTANCE)) {
                    say_map_set(vm, as_instance(obj)->fields, prop, val);
                } else if (is_obj_type(obj, OBJ_MAP)) {
                    say_map_set(vm, as_map(obj), prop, val);
                } else {
                    say_vm_runtime_error(vm, sp, "Cannot set property on this value.",
                                         "Only objects and maps have writable properties.");
                    if (vm->has_runtime_err) return false;
                }
                break;
            }
            case OP_LIST_ADD: {
                Value v = say_vm_pop(vm);
                Value t = say_vm_pop(vm);
                if (!is_obj_type(t, OBJ_LIST)) {
                    say_vm_runtime_error(vm, sp, "Cannot 'add' to a non-list value.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                ObjList *l = as_list(t);
                if (l->is_const) {
                    say_vm_runtime_error(vm, sp, "Cannot modify a list locked with 'keep'.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_list_push(vm, l, v);
                break;
            }
            case OP_LIST_REMOVE: {
                Value v = say_vm_pop(vm);
                Value t = say_vm_pop(vm);
                if (is_obj_type(t, OBJ_LIST)) {
                    ObjList *l = as_list(t);
                    if (l->is_const) {
                        say_vm_runtime_error(vm, sp, "Cannot modify a list locked with 'keep'.", NULL);
                        if (vm->has_runtime_err) return false;
                        break;
                    }
                    for (size_t i = 0; i < l->count; i++) {
                        if (say_val_equal(l->items[i], v)) {
                            memmove(&l->items[i], &l->items[i + 1], (l->count - i - 1) * sizeof(Value));
                            l->count--;
                            break;
                        }
                    }
                } else if (is_obj_type(t, OBJ_MAP)) {
                    StrBuf kb; sb_init(&kb); say_val_to_str(v, &kb, 0);
                    ObjString *ks = say_string_copy(vm, kb.data ? kb.data : "", kb.len);
                    sb_free(&kb);
                    say_map_delete(as_map(t), ks);
                }
                break;
            }
            case OP_LIST_CLEAR: {
                Value t = say_vm_pop(vm);
                if (is_obj_type(t, OBJ_LIST)) {
                    if (as_list(t)->is_const) {
                        say_vm_runtime_error(vm, sp, "Cannot clear a list locked with 'keep'.", NULL);
                        if (vm->has_runtime_err) return false;
                        break;
                    }
                    as_list(t)->count = 0;
                }
                break;
            }
            case OP_NEW_INSTANCE: {
                uint16_t argc = rd_u16(f);
                size_t bp_idx = vm->stack_top - argc - 1;
                Value bpv = vm->stack[bp_idx];
                if (!is_obj_type(bpv, OBJ_BLUEPRINT)) {
                    say_vm_runtime_error(vm, sp, "Cannot use 'new' on something that isn't a blueprint.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                ObjBlueprint *bp = as_blueprint(bpv);
                /* Lazily link parent blueprint chain from globals */
                ObjBlueprint *walk = bp;
                int depth_guard = 0;
                while (walk && !walk->parent && walk->parent_name && depth_guard++ < 64) {
                    Value pv;
                    if (say_map_get(vm->globals, walk->parent_name, &pv) && is_obj_type(pv, OBJ_BLUEPRINT)) {
                        walk->parent = as_blueprint(pv);
                        walk = walk->parent;
                    } else {
                        break;
                    }
                }
                ObjInstance *inst = say_instance_new(vm, bp);
                say_gc_push_temp(&vm->gc, val_obj((Obj *)inst));
                for (int i = 0; i < bp->param_count && i < argc; i++) {
                    say_map_set(vm, inst->fields, bp->param_names[i], vm->stack[bp_idx + 1 + i]);
                }
                say_gc_pop_temp(&vm->gc, 1);
                vm->stack_top = bp_idx;
                say_vm_push(vm, val_obj((Obj *)inst));
                break;
            }
            case OP_INVOKE_METHOD: {
                uint16_t nc = rd_u16(f);
                uint16_t argc = rd_u16(f);
                ObjString *mname = as_string(f->func->chunk.consts[nc]);
                size_t recv_idx = vm->stack_top - argc - 1;
                Value recv = vm->stack[recv_idx];
                if (is_obj_type(recv, OBJ_INSTANCE)) {
                    ObjFunc *mf = lookup_method(as_instance(recv)->bp, mname);
                    if (!mf) {
                        char msg[160];
                        snprintf(msg, sizeof(msg), "Object has no method '%s'.", mname->chars);
                        say_vm_runtime_error(vm, sp, msg, NULL);
                        if (vm->has_runtime_err) return false;
                        break;
                    }
                    if (!call_func(vm, mf, argc, true, sp) && vm->has_runtime_err) return false;
                } else {
                    say_vm_runtime_error(vm, sp, "Cannot call a method on this value.", NULL);
                    if (vm->has_runtime_err) return false;
                }
                break;
            }

            case OP_NEG: {
                double d = 0;
                if (!val_to_num(say_vm_pop(vm), &d)) {
                    say_vm_runtime_error(vm, sp, "Cannot negate a non-number value.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num(-d));
                break;
            }
            case OP_NOT: say_vm_push(vm, val_bool(!say_val_truthy(say_vm_pop(vm)))); break;
            case OP_BIT_NOT: {
                double d = 0; val_to_num(say_vm_pop(vm), &d);
                say_vm_push(vm, val_num((double)(~((int64_t)d))));
                break;
            }
            case OP_ADD: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                if (a.type == VAL_NUM && b.type == VAL_NUM) {
                    say_vm_push(vm, val_num(a.as.num + b.as.num));
                } else {
                    StrBuf sa, sb; sb_init(&sa); sb_init(&sb);
                    say_val_to_str(a, &sa, 0);
                    say_val_to_str(b, &sb, 0);
                    sb_append_n(&sa, sb.data ? sb.data : "", sb.len);
                    ObjString *s = say_string_copy(vm, sa.data ? sa.data : "", sa.len);
                    sb_free(&sa); sb_free(&sb);
                    say_vm_push(vm, val_obj((Obj *)s));
                }
                break;
            }
            case OP_SUB: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                say_vm_push(vm, val_num(da - db));
                break;
            }
            case OP_MUL: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                say_vm_push(vm, val_num(da * db));
                break;
            }
            case OP_DIV: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                if (db == 0.0) {
                    say_vm_runtime_error(vm, sp, "Cannot divide by zero.",
                                         "Check that the divisor is not 0 before dividing.");
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num(da / db));
                break;
            }
            case OP_IDIV: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                if (db == 0.0) {
                    say_vm_runtime_error(vm, sp, "Cannot divide by zero.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num(floor(da / db)));
                break;
            }
            case OP_MOD: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                if (db == 0.0) {
                    say_vm_runtime_error(vm, sp, "Cannot take mod by zero.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num(fmod(da, db)));
                break;
            }
            case OP_POW: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                double rv = pow(da, db);
                if (isnan(rv) || isinf(rv)) {
                    say_vm_runtime_error(vm, sp, "Power result is invalid (NaN or Infinity).", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num(rv));
                break;
            }
            case OP_BIT_AND: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                say_vm_push(vm, val_num((double)(((int64_t)da) & ((int64_t)db))));
                break;
            }
            case OP_BIT_OR: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                say_vm_push(vm, val_num((double)(((int64_t)da) | ((int64_t)db))));
                break;
            }
            case OP_BIT_XOR: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                say_vm_push(vm, val_num((double)(((int64_t)da) ^ ((int64_t)db))));
                break;
            }
            case OP_SHL: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                if (db < 0 || db >= 64 || isnan(db) || isinf(db)) {
                    say_vm_runtime_error(vm, sp, "Bit shift count must be between 0 and 63.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num((double)((uint64_t)(int64_t)da << (int)db)));
                break;
            }
            case OP_SHR: {
                Value b = say_vm_pop(vm), a = say_vm_pop(vm);
                double da = 0, db = 0; val_to_num(a, &da); val_to_num(b, &db);
                if (db < 0 || db >= 64 || isnan(db) || isinf(db)) {
                    say_vm_runtime_error(vm, sp, "Bit shift count must be between 0 and 63.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                say_vm_push(vm, val_num((double)((int64_t)da >> (int)db)));
                break;
            }
            case OP_EQ:  { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(say_val_equal(a, b))); break; }
            case OP_NEQ: { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(!say_val_equal(a, b))); break; }
            case OP_LT:  { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(cmp_values(a, b) < 0)); break; }
            case OP_LTE: { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(cmp_values(a, b) <= 0)); break; }
            case OP_GT:  { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(cmp_values(a, b) > 0)); break; }
            case OP_GTE: { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(cmp_values(a, b) >= 0)); break; }
            case OP_SAME:     { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(say_val_same(a, b))); break; }
            case OP_NOT_SAME: { Value b = say_vm_pop(vm), a = say_vm_pop(vm); say_vm_push(vm, val_bool(!say_val_same(a, b))); break; }
            case OP_IN:
            case OP_NOT_IN: {
                Value container = say_vm_pop(vm), needle = say_vm_pop(vm);
                bool found = false;
                if (is_obj_type(container, OBJ_LIST)) {
                    ObjList *l = as_list(container);
                    for (size_t i = 0; i < l->count; i++) if (say_val_equal(l->items[i], needle)) { found = true; break; }
                } else if (is_obj_type(container, OBJ_STRING)) {
                    StrBuf nb; sb_init(&nb); say_val_to_str(needle, &nb, 0);
                    found = (strstr(as_string(container)->chars, nb.data ? nb.data : "") != NULL);
                    sb_free(&nb);
                } else if (is_obj_type(container, OBJ_MAP)) {
                    StrBuf nb; sb_init(&nb); say_val_to_str(needle, &nb, 0);
                    ObjString *ks = say_string_copy(vm, nb.data ? nb.data : "", nb.len);
                    sb_free(&nb);
                    found = say_map_get(as_map(container), ks, NULL);
                }
                say_vm_push(vm, val_bool(op == OP_IN ? found : !found));
                break;
            }
            case OP_IS_NOTHING: { Value v = say_vm_pop(vm); say_vm_push(vm, val_bool(v.type == VAL_NOTHING)); break; }
            case OP_IS_EMPTY: {
                Value v = say_vm_pop(vm);
                bool e = (v.type == VAL_NOTHING);
                if (is_obj_type(v, OBJ_STRING)) e = as_string(v)->len == 0;
                else if (is_obj_type(v, OBJ_LIST)) e = as_list(v)->count == 0;
                else if (is_obj_type(v, OBJ_MAP)) e = as_map(v)->count == 0;
                say_vm_push(vm, val_bool(e));
                break;
            }

            case OP_JUMP: {
                uint16_t dist = rd_u16(f);
                f->ip += dist;
                break;
            }
            case OP_JUMP_IF_FALSE: {
                uint16_t dist = rd_u16(f);
                if (!say_val_truthy(say_vm_pop(vm))) f->ip += dist;
                break;
            }
            case OP_JUMP_IF_TRUE: {
                uint16_t dist = rd_u16(f);
                if (say_val_truthy(say_vm_pop(vm))) f->ip += dist;
                break;
            }
            case OP_LOOP: {
                uint16_t dist = rd_u16(f);
                f->ip -= dist;
                break;
            }

            case OP_CALL: {
                uint16_t argc = rd_u16(f);
                Value callee = vm_peek(vm, argc);
                if (!is_obj_type(callee, OBJ_FUNC)) {
                    say_vm_runtime_error(vm, sp, "Cannot call a value that isn't a task.", NULL);
                    if (vm->has_runtime_err) return false;
                    break;
                }
                if (!call_func(vm, as_func(callee), argc, false, sp) && vm->has_runtime_err) return false;
                break;
            }
            case OP_RETURN: {
                Value ret = say_vm_pop(vm);
                size_t old_base = f->base_slot;
                vm->frame_count--;
                if (vm->frame_count == 0) { vm->last_return = ret; return !vm->has_runtime_err; }
                vm->stack_top = old_base;
                say_vm_push(vm, ret);
                break;
            }
            case OP_PUSH_TRY: {
                uint16_t fail_off = rd_u16(f);
                uint16_t err_slot = rd_u16(f);
                if (vm->try_count == vm->try_cap) {
                    vm->try_cap *= 2;
                    vm->tries = (TryHandler *)say_xrealloc(vm->tries, vm->try_cap * sizeof(TryHandler));
                }
                TryHandler *h = &vm->tries[vm->try_count++];
                h->frame_depth = vm->frame_count;
                h->stack_top = vm->stack_top;
                h->handler_ip = f->ip + fail_off;
                h->err_slot = (err_slot == 0xFFFF) ? -1 : (err_slot == 0xFFFE ? -2 : (int32_t)err_slot);
                h->func = f->func;
                break;
            }
            case OP_POP_TRY:
                if (vm->try_count > 0) vm->try_count--;
                break;
            case OP_THROW: {
                Value ev = say_vm_pop(vm);
                StrBuf sb; sb_init(&sb); say_val_to_str(ev, &sb, 0);
                say_vm_runtime_error(vm, sp, sb.data ? sb.data : "error", NULL);
                sb_free(&sb);
                if (vm->has_runtime_err) return false;
                break;
            }

            case OP_SHOW: {
                Value v = say_vm_pop(vm);
                StrBuf sb; sb_init(&sb);
                say_val_to_str(v, &sb, 0);
                if (vm->out) {
                    fprintf(vm->out, "%s\n", sb.data ? sb.data : "");
                }
                sb_free(&sb);
                break;
            }
            case OP_CHECK: {
                uint16_t dc = rd_u16(f);
                ObjString *desc = as_string(f->func->chunk.consts[dc]);
                Value v = say_vm_pop(vm);
                if (say_val_truthy(v)) {
                    vm->checks_passed++;
                    if (vm->out) fprintf(vm->out, "PASS  %s\n", desc->chars);
                } else {
                    vm->checks_failed++;
                    if (vm->out) fprintf(vm->out, "FAIL  %s\n", desc->chars);
                }
                break;
            }
            case OP_BUILTIN: {
                uint16_t nc = rd_u16(f);
                uint16_t argc = rd_u16(f);
                ObjString *bname = as_string(f->func->chunk.consts[nc]);
                if (!call_builtin(vm, bname, argc, sp) && vm->has_runtime_err) return false;
                break;
            }
            case OP_CMD: {
                uint16_t nc = rd_u16(f);
                uint16_t argc = rd_u16(f);
                ObjString *cname = as_string(f->func->chunk.consts[nc]);
                size_t first_idx = vm->stack_top - argc;
                bool ok = say_stdlib_cmd(vm, cname, &vm->stack[first_idx], argc, sp);
                if (ok) vm->stack_top = first_idx;
                else if (vm->has_runtime_err) return false;
                break;
            }
            case OP_ROUTE: {
                uint16_t mc = rd_u16(f);
                uint16_t pc = rd_u16(f);
                uint16_t fc_idx = rd_u16(f);
                if (vm->route_count == vm->route_cap) {
                    size_t nc = vm->route_cap ? vm->route_cap * 2 : 8;
                    vm->routes = (HttpRoute *)say_xrealloc(vm->routes, nc * sizeof(HttpRoute));
                    vm->route_cap = nc;
                }
                HttpRoute *rt = &vm->routes[vm->route_count++];
                rt->method = as_string(f->func->chunk.consts[mc]);
                rt->path = as_string(f->func->chunk.consts[pc]);
                rt->handler = as_func(f->func->chunk.consts[fc_idx]);
                break;
            }
            case OP_SERVE: {
                Value mv = say_vm_pop(vm);
                Value pv = say_vm_pop(vm);
                double port = 8080, maxr = 0;
                val_to_num(pv, &port);
                val_to_num(mv, &maxr);
                if (!say_http_serve(vm, (int)port, (int)maxr, sp) && vm->has_runtime_err) return false;
                break;
            }
            default:
                say_vm_runtime_error(vm, sp, "Unknown bytecode instruction.", NULL);
                return false;
        }
    }
}

bool say_vm_run_source(SayVM *vm, const char *filename, const char *source, size_t len) {
    ErrorContext *err = vm->err;
    say_err_reset(err);
    uint16_t fid = say_err_add_file(err, filename, source, len);

    TokenList tl;
    if (!say_lex(err, fid, source, len, &tl)) {
        return false;
    }
    AstProgram prog;
    bool ok = say_parse(err, &tl, NULL, &prog);
    say_tokens_free(&tl);
    if (!ok) {
        say_ast_program_free(&prog);
        return false;
    }
    ObjFunc *script = NULL;
    ok = say_compile(vm, &prog, err, &script);
    say_ast_program_free(&prog);
    if (!ok) return false;

    say_gc_push_temp(&vm->gc, val_obj((Obj *)script));
    ok = say_vm_exec(vm, script);
    say_gc_pop_temp(&vm->gc, 1);
    return ok;
}

bool say_vm_call_handler(SayVM *vm, ObjFunc *handler, Value *out_ret) {
    /* Save outer frame/stack/try state so OP_SERVE stays intact across requests */
    size_t saved_frame_count = vm->frame_count;
    CallFrame *saved_frames = NULL;
    if (saved_frame_count > 0) {
        saved_frames = (CallFrame *)say_xmalloc(saved_frame_count * sizeof(CallFrame));
        memcpy(saved_frames, vm->frames, saved_frame_count * sizeof(CallFrame));
    }
    size_t saved_stack_top = vm->stack_top;
    Value *saved_stack = NULL;
    if (saved_stack_top > 0) {
        saved_stack = (Value *)say_xmalloc(saved_stack_top * sizeof(Value));
        memcpy(saved_stack, vm->stack, saved_stack_top * sizeof(Value));
    }
    size_t saved_try_count = vm->try_count;
    TryHandler *saved_tries = NULL;
    if (saved_try_count > 0) {
        saved_tries = (TryHandler *)say_xmalloc(saved_try_count * sizeof(TryHandler));
        memcpy(saved_tries, vm->tries, saved_try_count * sizeof(TryHandler));
    }
    bool saved_suppress = vm->err ? vm->err->suppress_output : false;
    bool saved_had_err = vm->err ? vm->err->had_error : false;
    if (vm->err) {
        vm->err->suppress_output = true;
        vm->err->had_error = false;
    }

    vm->last_return = val_nothing();
    bool ok = say_vm_exec(vm, handler);
    if (out_ret) *out_ret = vm->last_return;

    /* Restore outer state */
    if (vm->err) {
        vm->err->suppress_output = saved_suppress;
        vm->err->had_error = saved_had_err;
    }
    vm->has_runtime_err = false;
    vm->frame_count = saved_frame_count;
    if (saved_frames) {
        memcpy(vm->frames, saved_frames, saved_frame_count * sizeof(CallFrame));
        free(saved_frames);
    }
    vm->stack_top = saved_stack_top;
    if (saved_stack) {
        memcpy(vm->stack, saved_stack, saved_stack_top * sizeof(Value));
        free(saved_stack);
    }
    vm->try_count = saved_try_count;
    if (saved_tries) {
        memcpy(vm->tries, saved_tries, saved_try_count * sizeof(TryHandler));
        free(saved_tries);
    }
    return ok;
}
