/*
 * Say v0.2.0 — Standalone Native Interpreter (C99, zero external dependencies)
 * Features:
 *   - Variables & constants (`set`, `keep`), interpolation ("Hi {name}")
 *   - Numbers, text, booleans (`yes`/`no`), `nothing`, lists `[...]`
 *   - Math (`+`, `-`, `*`, `/`, `mod`), comparisons, logic (`and`, `or`, `not`)
 *   - Control flow (`if`/`otherwise if`/`otherwise`, `repeat`, `while`, `for each`, `stop`, `skip`)
 *   - Functions (`define task name(a, b = default):` + `give back value`) with local scopes
 *   - Built-in tests (`check ... equals ...`, `check ... is nothing`)
 *   - Interactive REPL (run `say` with no arguments)
 *   - Plain-English Error Coach
 */

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES    4096
#define MAX_LINE_LEN 1024
#define MAX_VARS     256
#define MAX_FRAMES   64
#define MAX_FUNCS    128
#define MAX_PARAMS   16
#define MAX_STR      1024

typedef enum {
    VAL_NOTHING = 0,
    VAL_NUM,
    VAL_BOOL,
    VAL_STR,
    VAL_LIST
} ValType;

typedef struct Value Value;

typedef struct {
    Value *items;
    int count;
    int cap;
} List;

struct Value {
    ValType type;
    double num;
    bool b;
    char str[MAX_STR];
    List list;
};

typedef struct {
    char name[64];
    Value val;
    bool is_const;
} Var;

typedef struct {
    Var vars[MAX_VARS];
    int count;
} Frame;

typedef struct {
    char name[64];
    char params[MAX_PARAMS][64];
    char defaults[MAX_PARAMS][256];
    bool has_default[MAX_PARAMS];
    int param_count;
    int body_start;
    int body_end;
} Func;

static Frame g_frames[MAX_FRAMES];
static int g_frame_top = 0;

static Func g_funcs[MAX_FUNCS];
static int g_func_count = 0;

static char *g_lines[MAX_LINES];
static int g_line_count = 0;

static int g_checks_passed = 0;
static int g_checks_failed = 0;

static bool g_break = false;
static bool g_continue = false;
static bool g_returning = false;
static Value g_return_val;
static bool g_had_error = false;

static void error_coach(int line_no, const char *msg, const char *hint) {
    if (line_no > 0) {
        fprintf(stderr, "\nSay Error Coach (Line %d):\n  %s\n", line_no, msg);
    } else {
        fprintf(stderr, "\nSay Error Coach:\n  %s\n", msg);
    }
    if (hint && hint[0]) fprintf(stderr, "  Hint: %s\n", hint);
    g_had_error = true;
}

static Value make_nothing(void) {
    Value v;
    memset(&v, 0, sizeof(v));
    v.type = VAL_NOTHING;
    return v;
}

static Value make_num(double n) {
    Value v = make_nothing();
    v.type = VAL_NUM;
    v.num = n;
    return v;
}

static Value make_bool(bool b) {
    Value v = make_nothing();
    v.type = VAL_BOOL;
    v.b = b;
    return v;
}

static Value make_str(const char *s) {
    Value v = make_nothing();
    v.type = VAL_STR;
    strncpy(v.str, s, MAX_STR - 1);
    v.str[MAX_STR - 1] = '\0';
    return v;
}

static Value make_list(void) {
    Value v = make_nothing();
    v.type = VAL_LIST;
    v.list.cap = 16;
    v.list.count = 0;
    v.list.items = (Value *)calloc((size_t)v.list.cap, sizeof(Value));
    return v;
}

static void list_push(Value *list_val, Value item) {
    if (list_val->type != VAL_LIST) return;
    if (list_val->list.count >= list_val->list.cap) {
        list_val->list.cap *= 2;
        list_val->list.items = (Value *)realloc(
            list_val->list.items,
            (size_t)list_val->list.cap * sizeof(Value)
        );
    }
    list_val->list.items[list_val->list.count++] = item;
}

static void value_to_str(const Value *v, char *out, size_t out_sz) {
    if (v->type == VAL_NOTHING) {
        snprintf(out, out_sz, "nothing");
    } else if (v->type == VAL_BOOL) {
        snprintf(out, out_sz, "%s", v->b ? "yes" : "no");
    } else if (v->type == VAL_NUM) {
        if (fabs(v->num - round(v->num)) < 1e-9) snprintf(out, out_sz, "%.0f", v->num);
        else snprintf(out, out_sz, "%g", v->num);
    } else if (v->type == VAL_STR) {
        snprintf(out, out_sz, "%s", v->str);
    } else if (v->type == VAL_LIST) {
        size_t pos = 0;
        pos += (size_t)snprintf(out + pos, out_sz - pos, "[");
        for (int i = 0; i < v->list.count && pos < out_sz - 2; i++) {
            char tmp[256];
            value_to_str(&v->list.items[i], tmp, sizeof(tmp));
            if (i > 0) pos += (size_t)snprintf(out + pos, out_sz - pos, ", ");
            if (v->list.items[i].type == VAL_STR) pos += (size_t)snprintf(out + pos, out_sz - pos, "\"%s\"", tmp);
            else pos += (size_t)snprintf(out + pos, out_sz - pos, "%s", tmp);
        }
        snprintf(out + pos, out_sz - pos, "]");
    }
}

static bool values_equal(const Value *a, const Value *b) {
    if (a->type != b->type) return false;
    switch (a->type) {
        case VAL_NOTHING: return true;
        case VAL_BOOL:    return a->b == b->b;
        case VAL_NUM:     return fabs(a->num - b->num) < 1e-9;
        case VAL_STR:     return strcmp(a->str, b->str) == 0;
        case VAL_LIST:
            if (a->list.count != b->list.count) return false;
            for (int i = 0; i < a->list.count; i++) {
                if (!values_equal(&a->list.items[i], &b->list.items[i])) return false;
            }
            return true;
    }
    return false;
}

static bool value_truthy(const Value *v) {
    if (v->type == VAL_NOTHING) return false;
    if (v->type == VAL_BOOL) return v->b;
    if (v->type == VAL_NUM) return v->num != 0.0;
    if (v->type == VAL_STR) return v->str[0] != '\0';
    if (v->type == VAL_LIST) return v->list.count > 0;
    return false;
}

static Var *find_var(const char *name) {
    /* Search current local frame first, then global frame (0) */
    for (int i = 0; i < g_frames[g_frame_top].count; i++) {
        if (strcmp(g_frames[g_frame_top].vars[i].name, name) == 0)
            return &g_frames[g_frame_top].vars[i];
    }
    if (g_frame_top > 0) {
        for (int i = 0; i < g_frames[0].count; i++) {
            if (strcmp(g_frames[0].vars[i].name, name) == 0)
                return &g_frames[0].vars[i];
        }
    }
    return NULL;
}

static void set_var_in_frame(int frame_idx, const char *name, Value val, bool is_const, int line_no) {
    Frame *f = &g_frames[frame_idx];
    for (int i = 0; i < f->count; i++) {
        if (strcmp(f->vars[i].name, name) == 0) {
            if (f->vars[i].is_const) {
                char msg[160], hint[160];
                snprintf(msg, sizeof(msg), "You tried to change \"%s\", but it was locked with \"keep\".", name);
                snprintf(hint, sizeof(hint), "Use \"set %s = ...\" instead of \"keep\".", name);
                error_coach(line_no, msg, hint);
                return;
            }
            f->vars[i].val = val;
            if (is_const) f->vars[i].is_const = true;
            return;
        }
    }
    if (f->count >= MAX_VARS) {
        error_coach(line_no, "Too many variables in this scope.", "Reuse variable names or split into smaller tasks.");
        return;
    }
    strncpy(f->vars[f->count].name, name, 63);
    f->vars[f->count].name[63] = '\0';
    f->vars[f->count].val = val;
    f->vars[f->count].is_const = is_const;
    f->count++;
}

static void set_var(const char *name, Value val, bool is_const, int line_no) {
    set_var_in_frame(g_frame_top, name, val, is_const, line_no);
}

static Func *find_func(const char *name) {
    for (int i = 0; i < g_func_count; i++) {
        if (strcmp(g_funcs[i].name, name) == 0) return &g_funcs[i];
    }
    return NULL;
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) s[--len] = '\0';
    return s;
}

static void strip_comment(char *line) {
    char in_str = 0;
    for (int i = 0; line[i]; i++) {
        if (in_str) {
            if (line[i] == '\\' && line[i + 1]) { i++; continue; }
            if (line[i] == in_str) in_str = 0;
        } else {
            if (line[i] == '"' || line[i] == '\'') in_str = line[i];
            else if (line[i] == '#') { line[i] = '\0'; return; }
        }
    }
}

static int count_indent(const char *line) {
    int n = 0;
    while (line[n] == ' ') n++;
    return n;
}

static Value eval_expr(const char *raw, int line_no);
static void exec_block(int start, int end);

static void interpolate_str(const char *src, char *dst, size_t dst_sz, int line_no) {
    size_t pos = 0;
    for (int i = 0; src[i] && pos < dst_sz - 1; i++) {
        if (src[i] == '{') {
            int j = i + 1;
            while (src[j] && src[j] != '}') j++;
            if (src[j] == '}') {
                char expr[256];
                int elen = j - (i + 1);
                if (elen >= (int)sizeof(expr)) elen = (int)sizeof(expr) - 1;
                strncpy(expr, src + i + 1, (size_t)elen);
                expr[elen] = '\0';
                Value ev = eval_expr(expr, line_no);
                char buf[256];
                value_to_str(&ev, buf, sizeof(buf));
                pos += (size_t)snprintf(dst + pos, dst_sz - pos, "%s", buf);
                i = j;
                continue;
            }
        }
        dst[pos++] = src[i];
    }
    dst[pos] = '\0';
}

static int find_op_right(const char *s, const char *op) {
    size_t oplen = strlen(op);
    int depth_p = 0, depth_b = 0;
    char in_str = 0;
    int last = -1;
    for (int i = 0; s[i]; i++) {
        char c = s[i];
        if (in_str) {
            if (c == '\\' && s[i + 1]) { i++; continue; }
            if (c == in_str) in_str = 0;
            continue;
        }
        if (c == '"' || c == '\'') { in_str = c; continue; }
        if (c == '(') depth_p++;
        else if (c == ')') depth_p--;
        else if (c == '[') depth_b++;
        else if (c == ']') depth_b--;
        else if (depth_p == 0 && depth_b == 0) {
            if (strncmp(s + i, op, oplen) == 0) last = i;
        }
    }
    return last;
}

static Value call_func(Func *fn, const char *args_raw, int line_no) {
    Value arg_vals[MAX_PARAMS];
    int arg_count = 0;

    char abuf[MAX_LINE_LEN];
    strncpy(abuf, args_raw, sizeof(abuf) - 1);
    abuf[sizeof(abuf) - 1] = '\0';
    char *inner = trim(abuf);

    if (inner[0]) {
        char *p = inner;
        char *start = p;
        char in_str = 0;
        int depth_p = 0, depth_b = 0;
        while (1) {
            char c = *p;
            if (!c || (c == ',' && !in_str && depth_p == 0 && depth_b == 0)) {
                char saved = *p;
                *p = '\0';
                if (arg_count < MAX_PARAMS) {
                    arg_vals[arg_count++] = eval_expr(start, line_no);
                }
                *p = saved;
                if (!saved) break;
                start = p + 1;
            } else if (in_str) {
                if (c == '\\' && p[1]) p++;
                else if (c == in_str) in_str = 0;
            } else {
                if (c == '"' || c == '\'') in_str = c;
                else if (c == '(') depth_p++;
                else if (c == ')') depth_p--;
                else if (c == '[') depth_b++;
                else if (c == ']') depth_b--;
            }
            p++;
        }
    }

    if (g_frame_top + 1 >= MAX_FRAMES) {
        error_coach(line_no, "Too many nested task calls (possible infinite recursion).", "Add a stopping condition with `if ...: give back ...`.");
        return make_nothing();
    }

    int next_frame = g_frame_top + 1;
    g_frames[next_frame].count = 0;

    for (int i = 0; i < fn->param_count; i++) {
        if (i < arg_count) {
            set_var_in_frame(next_frame, fn->params[i], arg_vals[i], false, line_no);
        } else if (fn->has_default[i]) {
            Value def_val = eval_expr(fn->defaults[i], line_no);
            set_var_in_frame(next_frame, fn->params[i], def_val, false, line_no);
        } else {
            char msg[160], hint[160];
            snprintf(msg, sizeof(msg), "Task \"%s\" is missing argument \"%s\".", fn->name, fn->params[i]);
            snprintf(hint, sizeof(hint), "Pass %d value(s) when calling %s(...).", fn->param_count, fn->name);
            error_coach(line_no, msg, hint);
            return make_nothing();
        }
    }

    bool prev_returning = g_returning;
    Value prev_ret = g_return_val;
    g_returning = false;
    g_return_val = make_nothing();

    g_frame_top = next_frame;
    exec_block(fn->body_start, fn->body_end);
    Value result = g_returning ? g_return_val : make_nothing();
    g_frame_top = next_frame - 1;

    g_returning = prev_returning;
    g_return_val = prev_ret;
    return result;
}

static Value eval_expr(const char *raw, int line_no) {
    char buf[MAX_LINE_LEN];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *s = trim(buf);
    if (!s[0]) return make_nothing();

    int idx;
    if ((idx = find_op_right(s, " or ")) >= 0 && !(idx >= 4 && strncmp(s + idx - 4, " bit", 4) == 0)) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        if (value_truthy(&l)) return make_bool(true);
        Value r = eval_expr(s + idx + 4, line_no);
        return make_bool(value_truthy(&r));
    }
    if ((idx = find_op_right(s, " and ")) >= 0 && !(idx >= 4 && strncmp(s + idx - 4, " bit", 4) == 0)) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        if (!value_truthy(&l)) return make_bool(false);
        Value r = eval_expr(s + idx + 5, line_no);
        return make_bool(value_truthy(&r));
    }
    if (strncmp(s, "not ", 4) == 0) {
        Value r = eval_expr(s + 4, line_no);
        return make_bool(!value_truthy(&r));
    }

    /* Identity operators: is not same as, is same as */
    if ((idx = find_op_right(s, " is not same as ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 16, line_no);
        bool same = (l.type == VAL_LIST && r.type == VAL_LIST)
            ? (l.list.items == r.list.items)
            : values_equal(&l, &r);
        return make_bool(!same);
    }
    if ((idx = find_op_right(s, " is same as ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 12, line_no);
        bool same = (l.type == VAL_LIST && r.type == VAL_LIST)
            ? (l.list.items == r.list.items)
            : values_equal(&l, &r);
        return make_bool(same);
    }

    /* Membership operators: not in, in */
    if ((idx = find_op_right(s, " not in ")) >= 0) {
        s[idx] = '\0';
        Value item = eval_expr(s, line_no);
        Value col = eval_expr(s + idx + 8, line_no);
        bool found = false;
        if (col.type == VAL_LIST) {
            for (int k = 0; k < col.list.count; k++) {
                if (values_equal(&col.list.items[k], &item)) { found = true; break; }
            }
        } else if (col.type == VAL_STR && item.type == VAL_STR) {
            found = strstr(col.str, item.str) != NULL;
        }
        return make_bool(!found);
    }
    if ((idx = find_op_right(s, " in ")) >= 0) {
        s[idx] = '\0';
        Value item = eval_expr(s, line_no);
        Value col = eval_expr(s + idx + 4, line_no);
        bool found = false;
        if (col.type == VAL_LIST) {
            for (int k = 0; k < col.list.count; k++) {
                if (values_equal(&col.list.items[k], &item)) { found = true; break; }
            }
        } else if (col.type == VAL_STR && item.type == VAL_STR) {
            found = strstr(col.str, item.str) != NULL;
        }
        return make_bool(found);
    }

    const char *cmps[] = {
        " is greater than ", " is less than ", " is at least ", " is at most ",
        " is not ", " equals "
    };
    for (int k = 0; k < 6; k++) {
        if ((idx = find_op_right(s, cmps[k])) >= 0) {
            size_t clen = strlen(cmps[k]);
            s[idx] = '\0';
            Value l = eval_expr(s, line_no);
            Value r = eval_expr(s + idx + clen, line_no);
            if (k == 0) return make_bool(l.num > r.num);
            if (k == 1) return make_bool(l.num < r.num);
            if (k == 2) return make_bool(l.num >= r.num);
            if (k == 3) return make_bool(l.num <= r.num);
            if (k == 4) return make_bool(!values_equal(&l, &r));
            if (k == 5) return make_bool(values_equal(&l, &r));
        }
    }

    size_t slen = strlen(s);
    if (slen > 11 && strcmp(s + slen - 11, " is nothing") == 0) {
        s[slen - 11] = '\0';
        Value v = eval_expr(s, line_no);
        return make_bool(v.type == VAL_NOTHING);
    }
    if (slen > 9 && strcmp(s + slen - 9, " is empty") == 0) {
        s[slen - 9] = '\0';
        Value v = eval_expr(s, line_no);
        if (v.type == VAL_STR) return make_bool(v.str[0] == '\0');
        if (v.type == VAL_LIST) return make_bool(v.list.count == 0);
        return make_bool(v.type == VAL_NOTHING);
    }

    /* Bitwise operators (lowest to highest precedence) */
    if ((idx = find_op_right(s, " bit or ")) >= 0 || (idx = find_op_right(s, " | ")) >= 0) {
        size_t olen = (strncmp(s + idx, " bit or ", 8) == 0) ? 8 : 3;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        return make_num((double)((long long)l.num | (long long)r.num));
    }
    if ((idx = find_op_right(s, " bit xor ")) >= 0 || (idx = find_op_right(s, " ^ ")) >= 0) {
        size_t olen = (strncmp(s + idx, " bit xor ", 9) == 0) ? 9 : 3;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        return make_num((double)((long long)l.num ^ (long long)r.num));
    }
    if ((idx = find_op_right(s, " bit and ")) >= 0 || (idx = find_op_right(s, " & ")) >= 0) {
        size_t olen = (strncmp(s + idx, " bit and ", 9) == 0) ? 9 : 3;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        return make_num((double)((long long)l.num & (long long)r.num));
    }
    if ((idx = find_op_right(s, " shift left ")) >= 0 || (idx = find_op_right(s, " << ")) >= 0) {
        size_t olen = (strncmp(s + idx, " shift left ", 12) == 0) ? 12 : 4;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        return make_num((double)((long long)l.num << (long long)r.num));
    }
    if ((idx = find_op_right(s, " shift right ")) >= 0 || (idx = find_op_right(s, " >> ")) >= 0) {
        size_t olen = (strncmp(s + idx, " shift right ", 13) == 0) ? 13 : 4;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        return make_num((double)((long long)l.num >> (long long)r.num));
    }

    if ((idx = find_op_right(s, " + ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 3, line_no);
        if (l.type == VAL_STR || r.type == VAL_STR) {
            char ls[MAX_STR], rs[MAX_STR], out[MAX_STR];
            value_to_str(&l, ls, sizeof(ls));
            value_to_str(&r, rs, sizeof(rs));
            size_t ll = strlen(ls); if (ll >= sizeof(out)) ll = sizeof(out) - 1; memcpy(out, ls, ll); size_t rl = strlen(rs); if (ll + rl >= sizeof(out)) rl = sizeof(out) - 1 - ll; memcpy(out + ll, rs, rl); out[ll + rl] = '\0';
            return make_str(out);
        }
        return make_num(l.num + r.num);
    }
    if ((idx = find_op_right(s, " - ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 3, line_no);
        return make_num(l.num - r.num);
    }
    if ((idx = find_op_right(s, " * ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 3, line_no);
        return make_num(l.num * r.num);
    }
    if ((idx = find_op_right(s, " / ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 3, line_no);
        if (r.num == 0.0) {
            error_coach(line_no, "Cannot divide by zero.", "Check `if b is not 0:` before dividing.");
            return make_nothing();
        }
        return make_num(l.num / r.num);
    }
    if ((idx = find_op_right(s, " whole divide ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 14, line_no);
        if (r.num == 0.0) {
            error_coach(line_no, "Cannot divide by zero.", "Check `if b is not 0:` before dividing.");
            return make_nothing();
        }
        return make_num(floor(l.num / r.num));
    }
    if ((idx = find_op_right(s, " mod ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 5, line_no);
        return make_num(fmod(l.num, r.num));
    }
    if ((idx = find_op_right(s, " power ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 7, line_no);
        return make_num(pow(l.num, r.num));
    }
    if (strncmp(s, "bit not ", 8) == 0) {
        Value r = eval_expr(s + 8, line_no);
        return make_num((double)(~(long long)r.num));
    }
    if (s[0] == '~') {
        Value r = eval_expr(s + 1, line_no);
        return make_num((double)(~(long long)r.num));
    }

    if (strncmp(s, "length of ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        if (v.type == VAL_LIST) return make_num(v.list.count);
        if (v.type == VAL_STR) return make_num((double)strlen(v.str));
        return make_num(0);
    }
    if (strncmp(s, "first of ", 9) == 0) {
        Value v = eval_expr(s + 9, line_no);
        if (v.type == VAL_LIST && v.list.count > 0) return v.list.items[0];
        return make_nothing();
    }
    if (strncmp(s, "last of ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        if (v.type == VAL_LIST && v.list.count > 0) return v.list.items[v.list.count - 1];
        return make_nothing();
    }

    if (strncmp(s, "ask number ", 11) == 0) {
        Value prompt = eval_expr(s + 11, line_no);
        printf("%s ", prompt.str);
        fflush(stdout);
        char input[128] = {0};
        if (fgets(input, sizeof(input), stdin)) return make_num(atof(input));
        return make_num(0);
    }
    if (strncmp(s, "ask ", 4) == 0) {
        Value prompt = eval_expr(s + 4, line_no);
        printf("%s ", prompt.str);
        fflush(stdout);
        char input[MAX_STR] = {0};
        if (fgets(input, sizeof(input), stdin)) return make_str(trim(input));
        return make_str("");
    }

    if (s[0] == '(' && s[slen - 1] == ')') {
        int depth = 0;
        bool wraps_all = true;
        for (size_t i = 0; i < slen - 1; i++) {
            if (s[i] == '(') depth++;
            else if (s[i] == ')') depth--;
            if (depth == 0) { wraps_all = false; break; }
        }
        if (wraps_all) {
            s[slen - 1] = '\0';
            return eval_expr(s + 1, line_no);
        }
    }

    if (strcmp(s, "yes") == 0) return make_bool(true);
    if (strcmp(s, "no") == 0) return make_bool(false);
    if (strcmp(s, "nothing") == 0) return make_nothing();

    if ((s[0] == '"' && s[slen - 1] == '"') || (s[0] == '\'' && s[slen - 1] == '\'')) {
        char quote = s[0];
        s[slen - 1] = '\0';
        if (quote == '"') {
            char out[MAX_STR];
            interpolate_str(s + 1, out, sizeof(out), line_no);
            return make_str(out);
        }
        return make_str(s + 1);
    }

    if (s[0] == '[' && s[slen - 1] == ']') {
        Value list = make_list();
        s[slen - 1] = '\0';
        char *inner = trim(s + 1);
        if (inner[0]) {
            char *p = inner;
            char in_str = 0;
            char *start = p;
            while (1) {
                if (!*p || (*p == ',' && !in_str)) {
                    char saved = *p;
                    *p = '\0';
                    list_push(&list, eval_expr(start, line_no));
                    *p = saved;
                    if (!saved) break;
                    start = p + 1;
                } else if (*p == '"' || *p == '\'') {
                    if (!in_str) in_str = *p;
                    else if (in_str == *p) in_str = 0;
                }
                p++;
            }
        }
        return list;
    }

    /* Function call: name(args...) */
    char *open_p = strchr(s, '(');
    if (open_p && s[slen - 1] == ')') {
        size_t name_len = (size_t)(open_p - s);
        if (name_len > 0 && name_len < 63) {
            bool valid_name = isalpha((unsigned char)s[0]) || s[0] == '_';
            for (size_t k = 1; k < name_len && valid_name; k++) {
                if (!isalnum((unsigned char)s[k]) && s[k] != '_') valid_name = false;
            }
            if (valid_name) {
                char fname[64];
                memcpy(fname, s, name_len);
                fname[name_len] = '\0';
                Func *fn = find_func(fname);
                if (!fn) {
                    char msg[160], hint[160];
                    snprintf(msg, sizeof(msg), "Unknown task \"%s\".", fname);
                    snprintf(hint, sizeof(hint), "Define it first with: define task %s(...):", fname);
                    error_coach(line_no, msg, hint);
                    return make_nothing();
                }
                s[slen - 1] = '\0';
                return call_func(fn, open_p + 1, line_no);
            }
        }
    }

    char *endptr = NULL;
    double n = strtod(s, &endptr);
    if (endptr != s && *trim(endptr) == '\0') return make_num(n);

    Var *var = find_var(s);
    if (var) return var->val;

    char msg[160], hint[160];
    snprintf(msg, sizeof(msg), "Unknown name or expression: \"%s\".", s);
    snprintf(hint, sizeof(hint), "Create it first with: set %s = ...", s);
    error_coach(line_no, msg, hint);
    return make_nothing();
}

static int find_block_end(int start_idx, int base_indent) {
    int i = start_idx;
    while (i < g_line_count) {
        char copy[MAX_LINE_LEN];
        strncpy(copy, g_lines[i], sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        strip_comment(copy);
        if (!trim(copy)[0]) { i++; continue; }
        if (count_indent(copy) <= base_indent) break;
        i++;
    }
    return i;
}

static void register_task(char *header, int body_start, int body_end, int line_no) {
    char *open_p = strchr(header, '(');
    char *close_p = strrchr(header, ')');
    if (!open_p || !close_p || close_p < open_p) {
        error_coach(line_no, "Invalid task definition.", "Write: define task name(a, b):");
        return;
    }
    if (g_func_count >= MAX_FUNCS) {
        error_coach(line_no, "Too many tasks defined.", "Keep fewer than 128 tasks per file.");
        return;
    }
    *open_p = '\0';
    *close_p = '\0';
    Func *fn = &g_funcs[g_func_count++];
    memset(fn, 0, sizeof(*fn));
    strncpy(fn->name, trim(header), 63);
    fn->body_start = body_start;
    fn->body_end = body_end;

    char *pbuf = trim(open_p + 1);
    if (pbuf[0]) {
        char *tok = strtok(pbuf, ",");
        while (tok && fn->param_count < MAX_PARAMS) {
            char *eq = strchr(tok, '=');
            if (eq) {
                *eq = '\0';
                fn->has_default[fn->param_count] = true;
                strncpy(fn->defaults[fn->param_count], trim(eq + 1), 255);
            }
            /* Strip optional type annotation: name: type */
            char *colon = strchr(tok, ':');
            if (colon) *colon = '\0';
            strncpy(fn->params[fn->param_count], trim(tok), 63);
            fn->param_count++;
            tok = strtok(NULL, ",");
        }
    }
}

static bool split_assign(char *body, char **out_name, char **out_val) {
    char in_str = 0;
    for (char *p = body; *p; p++) {
        if (*p == '"' || *p == '\'') {
            if (!in_str) in_str = *p;
            else if (in_str == *p) in_str = 0;
        } else if (!in_str) {
            if (*p == '=') {
                *p = '\0';
                *out_name = trim(body);
                *out_val = trim(p + 1);
                return (*out_name)[0] && (*out_val)[0];
            }
            if (strncmp(p, " to ", 4) == 0) {
                *p = '\0';
                *out_name = trim(body);
                *out_val = trim(p + 4);
                return (*out_name)[0] && (*out_val)[0];
            }
        }
    }
    return false;
}

static bool load_file(const char *path);

static void exec_block(int start, int end) {
    int i = start;
    while (i < end && !g_had_error && !g_break && !g_continue && !g_returning) {
        int line_no = i + 1;
        char copy[MAX_LINE_LEN];
        strncpy(copy, g_lines[i], sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        strip_comment(copy);
        int indent = count_indent(copy);
        char *s = trim(copy);
        if (!s[0]) { i++; continue; }

        if (strcmp(s, "stop") == 0) { g_break = true; return; }
        if (strcmp(s, "skip") == 0) { g_continue = true; return; }

        /* define task name(params) [-> type]: */
        if (strncmp(s, "define task ", 12) == 0 && s[strlen(s) - 1] == ':') {
            int bend = find_block_end(i + 1, indent);
            s[strlen(s) - 1] = '\0';
            register_task(s + 12, i + 1, bend, line_no);
            i = bend;
            continue;
        }

        /* give back <expr> */
        if (strncmp(s, "give back ", 10) == 0) {
            g_return_val = eval_expr(s + 10, line_no);
            g_returning = true;
            return;
        }

        if (strncmp(s, "keep ", 5) == 0) {
            char *vname = NULL, *vexpr = NULL;
            if (!split_assign(s + 5, &vname, &vexpr)) {
                error_coach(line_no, "Missing \"=\" in keep statement.", "Write: keep name = value");
                return;
            }
            set_var(vname, eval_expr(vexpr, line_no), true, line_no);
            i++; continue;
        }

        if (strncmp(s, "set ", 4) == 0) {
            char *vname = NULL, *vexpr = NULL;
            if (!split_assign(s + 4, &vname, &vexpr)) {
                error_coach(line_no, "Missing \"=\" in set statement.", "Write: set name = value");
                return;
            }
            set_var(vname, eval_expr(vexpr, line_no), false, line_no);
            i++; continue;
        }

        /* Compound assignment operators: +=, -=, *=, /= */
        {
            const char *cops[] = { " += ", " -= ", " *= ", " /= " };
            bool matched_cop = false;
            for (int ck = 0; ck < 4; ck++) {
                char *cp = strstr(s, cops[ck]);
                if (cp) {
                    *cp = '\0';
                    char *vname = trim(s);
                    Var *vv = find_var(vname);
                    if (!vv) {
                        char hint[160];
                        snprintf(hint, sizeof(hint), "Create it first with: set %s = 0", vname);
                        error_coach(line_no, "Cannot update a variable that does not exist yet.", hint);
                        return;
                    }
                    if (vv->is_const) {
                        error_coach(line_no, "Cannot modify a constant created with \"keep\".", "Use \"set\" instead of \"keep\" for changeable variables.");
                        return;
                    }
                    Value rhs = eval_expr(cp + 4, line_no);
                    if (ck == 0) vv->val = make_num(vv->val.num + rhs.num);
                    if (ck == 1) vv->val = make_num(vv->val.num - rhs.num);
                    if (ck == 2) vv->val = make_num(vv->val.num * rhs.num);
                    if (ck == 3) {
                        if (rhs.num == 0.0) {
                            error_coach(line_no, "Cannot divide by zero.", "Check `if b is not 0:` before dividing.");
                            return;
                        }
                        vv->val = make_num(vv->val.num / rhs.num);
                    }
                    matched_cop = true;
                    break;
                }
            }
            if (matched_cop) { i++; continue; }
        }

        if (strncmp(s, "show ", 5) == 0) {
            Value v = eval_expr(s + 5, line_no);
            char out[MAX_STR];
            value_to_str(&v, out, sizeof(out));
            printf("%s\n", out);
            i++; continue;
        }

        if (strncmp(s, "add ", 4) == 0) {
            char *to = strstr(s + 4, " to ");
            if (!to) { error_coach(line_no, "Missing \"to\" in add statement.", "Write: add item to list_name"); return; }
            *to = '\0';
            Value item = eval_expr(s + 4, line_no);
            Var *list_var = find_var(trim(to + 4));
            if (!list_var || list_var->val.type != VAL_LIST) {
                error_coach(line_no, "Target of \"add\" must be a list.", "Create a list first with: set items to []");
                return;
            }
            list_push(&list_var->val, item);
            i++; continue;
        }

        if (strncmp(s, "remove ", 7) == 0) {
            char *from = strstr(s + 7, " from ");
            if (!from) { error_coach(line_no, "Missing \"from\" in remove statement.", "Write: remove item from list_name"); return; }
            *from = '\0';
            Value target = eval_expr(s + 7, line_no);
            Var *list_var = find_var(trim(from + 6));
            if (!list_var || list_var->val.type != VAL_LIST) {
                error_coach(line_no, "Target of \"remove\" must be a list.", "Create a list first with: set items = []");
                return;
            }
            int found = -1;
            for (int k = 0; k < list_var->val.list.count; k++) {
                if (values_equal(&list_var->val.list.items[k], &target)) { found = k; break; }
            }
            if (found >= 0) {
                for (int k = found; k < list_var->val.list.count - 1; k++) {
                    list_var->val.list.items[k] = list_var->val.list.items[k + 1];
                }
                list_var->val.list.count--;
            }
            i++; continue;
        }

        if (strcmp(s, "clear") == 0) {
            printf("\033[2J\033[H");
            fflush(stdout);
            i++; continue;
        }

        if (strncmp(s, "check ", 6) == 0) {
            char *eq = strstr(s + 6, " equals ");
            if (eq) {
                char label[256];
                strncpy(label, s + 6, sizeof(label) - 1);
                label[sizeof(label) - 1] = '\0';
                *eq = '\0';
                Value l = eval_expr(s + 6, line_no);
                Value r = eval_expr(eq + 8, line_no);
                if (values_equal(&l, &r)) { g_checks_passed++; printf("PASS  %s\n", label); }
                else { g_checks_failed++; printf("FAIL  %s\n", label); }
                i++; continue;
            }
            size_t sl = strlen(s);
            if (sl > 16 && strcmp(s + sl - 11, " is nothing") == 0) {
                char label[256];
                strncpy(label, s + 6, sizeof(label) - 1);
                label[sizeof(label) - 1] = '\0';
                s[sl - 11] = '\0';
                Value v = eval_expr(s + 6, line_no);
                if (v.type == VAL_NOTHING) { g_checks_passed++; printf("PASS  %s\n", label); }
                else { g_checks_failed++; printf("FAIL  %s\n", label); }
                i++; continue;
            }
        }

        if (strncmp(s, "if ", 3) == 0 && s[strlen(s) - 1] == ':') {
            bool matched = false;
            int cur = i;
            while (cur < end) {
                char hc[MAX_LINE_LEN];
                strncpy(hc, g_lines[cur], sizeof(hc) - 1);
                hc[sizeof(hc) - 1] = '\0';
                strip_comment(hc);
                char *ht = trim(hc);
                int h_indent = count_indent(hc);
                if (h_indent != indent) break;

                int bend = find_block_end(cur + 1, indent);
                if (cur == i) {
                    ht[strlen(ht) - 1] = '\0';
                    Value cond = eval_expr(ht + 3, cur + 1);
                    if (value_truthy(&cond)) { exec_block(cur + 1, bend); matched = true; }
                    cur = bend;
                } else if (strncmp(ht, "otherwise if ", 13) == 0 && ht[strlen(ht) - 1] == ':') {
                    if (!matched) {
                        ht[strlen(ht) - 1] = '\0';
                        Value cond = eval_expr(ht + 13, cur + 1);
                        if (value_truthy(&cond)) { exec_block(cur + 1, bend); matched = true; }
                    }
                    cur = bend;
                } else if (strcmp(ht, "otherwise:") == 0) {
                    if (!matched) exec_block(cur + 1, bend);
                    cur = bend;
                    break;
                } else {
                    break;
                }
            }
            i = cur;
            continue;
        }

        if (strncmp(s, "repeat ", 7) == 0 && strstr(s, " times:")) {
            char *times = strstr(s, " times:");
            *times = '\0';
            int n = (int)eval_expr(s + 7, line_no).num;
            int bend = find_block_end(i + 1, indent);
            for (int k = 0; k < n && !g_had_error && !g_returning; k++) {
                exec_block(i + 1, bend);
                if (g_break) { g_break = false; break; }
                if (g_continue) { g_continue = false; continue; }
            }
            i = bend;
            continue;
        }

        if (strncmp(s, "while ", 6) == 0 && s[strlen(s) - 1] == ':') {
            s[strlen(s) - 1] = '\0';
            int bend = find_block_end(i + 1, indent);
            while (!g_had_error && !g_returning) {
                Value cond = eval_expr(s + 6, line_no);
                if (!value_truthy(&cond)) break;
                exec_block(i + 1, bend);
                if (g_break) { g_break = false; break; }
                if (g_continue) { g_continue = false; continue; }
            }
            i = bend;
            continue;
        }

        if (strncmp(s, "for each ", 9) == 0 && s[strlen(s) - 1] == ':') {
            s[strlen(s) - 1] = '\0';
            char *in_kw = strstr(s + 9, " in ");
            if (!in_kw) { error_coach(line_no, "Missing \"in\" in for each loop.", "Write: for each item in items:"); return; }
            *in_kw = '\0';
            char *vname = trim(s + 9);
            Value col = eval_expr(in_kw + 4, line_no);
            int bend = find_block_end(i + 1, indent);
            if (col.type == VAL_LIST) {
                for (int k = 0; k < col.list.count && !g_had_error && !g_returning; k++) {
                    set_var(vname, col.list.items[k], false, line_no);
                    exec_block(i + 1, bend);
                    if (g_break) { g_break = false; break; }
                    if (g_continue) { g_continue = false; continue; }
                }
            }
            i = bend;
            continue;
        }

        /* Allow standalone function call statement: greet("Asha") */
        if (strchr(s, '(') && s[strlen(s) - 1] == ')') {
            (void)eval_expr(s, line_no);
            i++; continue;
        }

        char msg[200];
        snprintf(msg, sizeof(msg), "I don't understand this line yet: \"%s\"", s);
        error_coach(line_no, msg, "Supported: set, keep, show, add, if, repeat, while, for each, define task, give back, check.");
        return;
    }
}

static bool load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[MAX_LINE_LEN];
    while (fgets(buf, sizeof(buf), f) && g_line_count < MAX_LINES) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        g_lines[g_line_count] = (char *)malloc(len + 1);
        memcpy(g_lines[g_line_count], buf, len + 1);
        g_line_count++;
    }
    fclose(f);
    return true;
}

static void run_repl(void) {
    printf("Say 0.4.0 Interactive REPL (type \"exit\" to quit, \"clear\" to clear, or \"run file.say\")\n");
    char buf[MAX_LINE_LEN];
    while (1) {
        printf("say> ");
        fflush(stdout);
        if (!fgets(buf, sizeof(buf), stdin)) break;
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        char *cmd = trim(buf);
        if (strcmp(cmd, "exit") == 0 || strcmp(cmd, "quit") == 0) break;
        if (!cmd[0]) continue;
        if (strncmp(cmd, "run ", 4) == 0) {
            char *fname = trim(cmd + 4);
            if (fname[0] == '"') {
                size_t fl = strlen(fname);
                if (fl >= 2 && fname[fl - 1] == '"') { fname[fl - 1] = '\0'; fname++; }
            }
            int prev_count = g_line_count;
            g_had_error = false;
            if (!load_file(fname)) {
                fprintf(stderr, "Say Error Coach: Could not open \"%s\".\n", fname);
                continue;
            }
            exec_block(prev_count, g_line_count);
            continue;
        }

        g_had_error = false;
        g_lines[g_line_count] = (char *)malloc(len + 1);
        memcpy(g_lines[g_line_count], buf, len + 1);
        exec_block(g_line_count, g_line_count + 1);
        g_line_count++;
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        run_repl();
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("Say 0.4.0 (native C99 engine)\n");
        return 0;
    }

    const char *file = (strcmp(argv[1], "run") == 0 && argc >= 3) ? argv[2] : argv[1];
    if (!load_file(file)) {
        fprintf(stderr, "Say Error Coach: Could not open \"%s\".\n", file);
        return 1;
    }

    exec_block(0, g_line_count);

    if (g_checks_passed + g_checks_failed > 0) {
        printf("\nChecks: %d/%d passed\n", g_checks_passed, g_checks_passed + g_checks_failed);
        if (g_checks_failed > 0) return 1;
    }
    return g_had_error ? 1 : 0;
}
