/*
 * Say v0.1 — Standalone Native Interpreter (C99, zero external dependencies)
 * Just like CPython runs .py files natively, this compiles into a single
 * `say` / `say.exe` binary with no Node.js or Python required.
 *
 * Build:
 *   Linux/macOS: gcc -O2 -std=c99 -Wall -o say src/say.c
 *   Windows:     gcc -O2 -std=c99 -Wall -o say.exe src/say.c
 *
 * Run:
 *   ./say run examples/hello.say
 *   ./say examples/hello.say
 *   ./say --version
 */

#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINES   4096
#define MAX_LINE_LEN 1024
#define MAX_VARS    512
#define MAX_LIST    256
#define MAX_STR     1024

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

static Var g_vars[MAX_VARS];
static int g_var_count = 0;

static char *g_lines[MAX_LINES];
static int g_line_count = 0;

static int g_checks_passed = 0;
static int g_checks_failed = 0;

static bool g_break = false;
static bool g_continue = false;
static bool g_had_error = false;

static void error_coach(int line_no, const char *msg, const char *hint) {
    fprintf(stderr, "\nSay Error Coach (Line %d):\n  %s\n", line_no, msg);
    if (hint && hint[0]) {
        fprintf(stderr, "  Hint: %s\n", hint);
    }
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
        if (fabs(v->num - round(v->num)) < 1e-9) {
            snprintf(out, out_sz, "%.0f", v->num);
        } else {
            snprintf(out, out_sz, "%g", v->num);
        }
    } else if (v->type == VAL_STR) {
        snprintf(out, out_sz, "%s", v->str);
    } else if (v->type == VAL_LIST) {
        size_t pos = 0;
        pos += (size_t)snprintf(out + pos, out_sz - pos, "[");
        for (int i = 0; i < v->list.count && pos < out_sz - 2; i++) {
            char tmp[256];
            value_to_str(&v->list.items[i], tmp, sizeof(tmp));
            if (i > 0) pos += (size_t)snprintf(out + pos, out_sz - pos, ", ");
            if (v->list.items[i].type == VAL_STR) {
                pos += (size_t)snprintf(out + pos, out_sz - pos, "\"%s\"", tmp);
            } else {
                pos += (size_t)snprintf(out + pos, out_sz - pos, "%s", tmp);
            }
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
    for (int i = 0; i < g_var_count; i++) {
        if (strcmp(g_vars[i].name, name) == 0) return &g_vars[i];
    }
    return NULL;
}

static void set_var(const char *name, Value val, bool is_const, int line_no) {
    Var *existing = find_var(name);
    if (existing) {
        if (existing->is_const) {
            char msg[160], hint[160];
            snprintf(msg, sizeof(msg), "You tried to change \"%s\", but it was locked with \"keep\".", name);
            snprintf(hint, sizeof(hint), "Use \"set %s to ...\" instead of \"keep\" if it should change later.", name);
            error_coach(line_no, msg, hint);
            return;
        }
        existing->val = val;
        if (is_const) existing->is_const = true;
        return;
    }
    if (g_var_count >= MAX_VARS) {
        error_coach(line_no, "Too many variables defined.", "Reuse variables or simplify the script.");
        return;
    }
    strncpy(g_vars[g_var_count].name, name, 63);
    g_vars[g_var_count].name[63] = '\0';
    g_vars[g_var_count].val = val;
    g_vars[g_var_count].is_const = is_const;
    g_var_count++;
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && isspace((unsigned char)s[len - 1])) {
        s[--len] = '\0';
    }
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

/* Split outside quotes and brackets for binary operator precedence */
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
            if (strncmp(s + i, op, oplen) == 0) {
                last = i;
            }
        }
    }
    return last;
}

static Value eval_expr(const char *raw, int line_no) {
    char buf[MAX_LINE_LEN];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *s = trim(buf);
    if (!s[0]) return make_nothing();

    /* Logical: or / and */
    int idx;
    if ((idx = find_op_right(s, " or ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        if (value_truthy(&l)) return make_bool(true);
        Value r = eval_expr(s + idx + 4, line_no); return make_bool(value_truthy(&r));
    }
    if ((idx = find_op_right(s, " and ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        if (!value_truthy(&l)) return make_bool(false);
        Value r = eval_expr(s + idx + 5, line_no); return make_bool(value_truthy(&r));
    }
    if (strncmp(s, "not ", 4) == 0) {
        Value r = eval_expr(s + 4, line_no); return make_bool(!value_truthy(&r));
    }

    /* Comparisons */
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

    /* Arithmetic (+, -, *, /, mod) */
    if ((idx = find_op_right(s, " + ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 3, line_no);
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
    if ((idx = find_op_right(s, " mod ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 5, line_no);
        return make_num(fmod(l.num, r.num));
    }

    /* Collection helpers */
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

    /* ask / ask number */
    if (strncmp(s, "ask number ", 11) == 0) {
        Value prompt = eval_expr(s + 11, line_no);
        printf("%s ", prompt.str);
        fflush(stdout);
        char input[128] = {0};
        if (fgets(input, sizeof(input), stdin)) {
            return make_num(atof(input));
        }
        return make_num(0);
    }
    if (strncmp(s, "ask ", 4) == 0) {
        Value prompt = eval_expr(s + 4, line_no);
        printf("%s ", prompt.str);
        fflush(stdout);
        char input[MAX_STR] = {0};
        if (fgets(input, sizeof(input), stdin)) {
            return make_str(trim(input));
        }
        return make_str("");
    }

    /* Parentheses */
    if (s[0] == '(' && s[slen - 1] == ')') {
        s[slen - 1] = '\0';
        return eval_expr(s + 1, line_no);
    }

    /* Literals */
    if (strcmp(s, "yes") == 0) return make_bool(true);
    if (strcmp(s, "no") == 0) return make_bool(false);
    if (strcmp(s, "nothing") == 0) return make_nothing();

    /* Strings */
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

    /* List literal [...] */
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

    /* Number literal */
    char *endptr = NULL;
    double n = strtod(s, &endptr);
    if (endptr != s && *trim(endptr) == '\0') {
        return make_num(n);
    }

    /* Variable lookup */
    Var *var = find_var(s);
    if (var) return var->val;

    char msg[160], hint[160];
    snprintf(msg, sizeof(msg), "Unknown name or expression: \"%s\".", s);
    snprintf(hint, sizeof(hint), "Create it first with: set %s to ...", s);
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

static void exec_block(int start, int end) {
    int i = start;
    while (i < end && !g_had_error && !g_break && !g_continue) {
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

        /* keep <name> to <expr> */
        if (strncmp(s, "keep ", 5) == 0) {
            char *to = strstr(s + 5, " to ");
            if (!to) { error_coach(line_no, "Missing \"to\" in keep statement.", "Write: keep name to value"); return; }
            *to = '\0';
            set_var(trim(s + 5), eval_expr(to + 4, line_no), true, line_no);
            i++; continue;
        }

        /* set <name> to <expr> */
        if (strncmp(s, "set ", 4) == 0) {
            char *to = strstr(s + 4, " to ");
            if (!to) { error_coach(line_no, "Missing \"to\" in set statement.", "Write: set name to value"); return; }
            *to = '\0';
            set_var(trim(s + 4), eval_expr(to + 4, line_no), false, line_no);
            i++; continue;
        }

        /* show <expr> */
        if (strncmp(s, "show ", 5) == 0) {
            Value v = eval_expr(s + 5, line_no);
            char out[MAX_STR];
            value_to_str(&v, out, sizeof(out));
            printf("%s\n", out);
            i++; continue;
        }

        /* add <expr> to <list> */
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

        /* check <expr> equals <expr>  /  check <expr> is nothing */
        if (strncmp(s, "check ", 6) == 0) {
            char *eq = strstr(s + 6, " equals ");
            if (eq) {
                char label[256];
                strncpy(label, s + 6, sizeof(label) - 1);
                label[sizeof(label) - 1] = '\0';
                *eq = '\0';
                Value l = eval_expr(s + 6, line_no);
                Value r = eval_expr(eq + 8, line_no);
                if (values_equal(&l, &r)) {
                    g_checks_passed++;
                    printf("PASS  %s\n", label);
                } else {
                    g_checks_failed++;
                    printf("FAIL  %s\n", label);
                }
                i++; continue;
            }
            size_t sl = strlen(s);
            if (sl > 16 && strcmp(s + sl - 11, " is nothing") == 0) {
                char label[256];
                strncpy(label, s + 6, sizeof(label) - 1);
                label[sizeof(label) - 1] = '\0';
                s[sl - 11] = '\0';
                Value v = eval_expr(s + 6, line_no);
                if (v.type == VAL_NOTHING) {
                    g_checks_passed++;
                    printf("PASS  %s\n", label);
                } else {
                    g_checks_failed++;
                    printf("FAIL  %s\n", label);
                }
                i++; continue;
            }
        }

        /* if / otherwise if / otherwise */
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
                    if (value_truthy(&cond)) {
                        exec_block(cur + 1, bend);
                        matched = true;
                    }
                    cur = bend;
                } else if (strncmp(ht, "otherwise if ", 13) == 0 && ht[strlen(ht) - 1] == ':') {
                    if (!matched) {
                        ht[strlen(ht) - 1] = '\0';
                        Value cond = eval_expr(ht + 13, cur + 1);
                        if (value_truthy(&cond)) {
                            exec_block(cur + 1, bend);
                            matched = true;
                        }
                    }
                    cur = bend;
                } else if (strcmp(ht, "otherwise:") == 0) {
                    if (!matched) {
                        exec_block(cur + 1, bend);
                    }
                    cur = bend;
                    break;
                } else {
                    break;
                }
            }
            i = cur;
            continue;
        }

        /* repeat <N> times: */
        if (strncmp(s, "repeat ", 7) == 0 && strstr(s, " times:")) {
            char *times = strstr(s, " times:");
            *times = '\0';
            int n = (int)eval_expr(s + 7, line_no).num;
            int bend = find_block_end(i + 1, indent);
            for (int k = 0; k < n && !g_had_error; k++) {
                exec_block(i + 1, bend);
                if (g_break) { g_break = false; break; }
                if (g_continue) { g_continue = false; continue; }
            }
            i = bend;
            continue;
        }

        /* while <cond>: */
        if (strncmp(s, "while ", 6) == 0 && s[strlen(s) - 1] == ':') {
            s[strlen(s) - 1] = '\0';
            int bend = find_block_end(i + 1, indent);
            while (!g_had_error) { Value cond = eval_expr(s + 6, line_no); if (!value_truthy(&cond)) break;
                exec_block(i + 1, bend);
                if (g_break) { g_break = false; break; }
                if (g_continue) { g_continue = false; continue; }
            }
            i = bend;
            continue;
        }

        /* for each <var> in <list>: */
        if (strncmp(s, "for each ", 9) == 0 && s[strlen(s) - 1] == ':') {
            s[strlen(s) - 1] = '\0';
            char *in_kw = strstr(s + 9, " in ");
            if (!in_kw) {
                error_coach(line_no, "Missing \"in\" in for each loop.", "Write: for each item in items:");
                return;
            }
            *in_kw = '\0';
            char *vname = trim(s + 9);
            Value col = eval_expr(in_kw + 4, line_no);
            int bend = find_block_end(i + 1, indent);
            if (col.type == VAL_LIST) {
                for (int k = 0; k < col.list.count && !g_had_error; k++) {
                    set_var(vname, col.list.items[k], false, line_no);
                    exec_block(i + 1, bend);
                    if (g_break) { g_break = false; break; }
                    if (g_continue) { g_continue = false; continue; }
                }
            }
            i = bend;
            continue;
        }

        char msg[200];
        snprintf(msg, sizeof(msg), "I don't understand this line yet: \"%s\"", s);
        error_coach(line_no, msg, "Check the Say docs for supported keywords (set, keep, show, if, repeat, for each, check).");
        return;
    }
}

static bool load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[MAX_LINE_LEN];
    while (fgets(buf, sizeof(buf), f) && g_line_count < MAX_LINES) {
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) {
            buf[--len] = '\0';
        }
        g_lines[g_line_count] = (char *)malloc(len + 1);
        memcpy(g_lines[g_line_count], buf, len + 1);
        g_line_count++;
    }
    fclose(f);
    return true;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printf("Say v0.1.0 (standalone native interpreter)\n");
        printf("Usage:\n");
        printf("  say run <file.say>\n");
        printf("  say <file.say>\n");
        printf("  say --version\n");
        return 1;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("Say 0.1.0 (native C99 engine)\n");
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
