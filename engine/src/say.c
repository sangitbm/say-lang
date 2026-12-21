/*
 * Say v0.6.0 — Standalone Native Interpreter (C99, zero external dependencies)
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

#ifdef _WIN32
#define _CRT_RAND_S
#else
#if defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#else
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#include <limits.h>
#endif
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#include <direct.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
#define SAY_MKDIR(p) _mkdir(p)
typedef SOCKET say_sock_t;
#define SAY_INVALID_SOCK INVALID_SOCKET
#define SAY_CLOSE_SOCK(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#define SAY_MKDIR(p) mkdir((p), 0755)
typedef int say_sock_t;
#define SAY_INVALID_SOCK (-1)
#define SAY_CLOSE_SOCK(s) close(s)
#endif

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
    VAL_LIST,
    VAL_MAP
} ValType;

typedef struct Value Value;

typedef struct {
    Value *items;
    int count;
    int cap;
} List;

typedef struct {
    char (*keys)[64];
    Value *vals;
    int count;
    int cap;
} Map;

struct Value {
    ValType type;
    double num;
    bool b;
    char str[MAX_STR];
    List *list;
    Map *map;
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
#define MAX_BLUEPRINTS 64
#define MAX_METHODS    16

typedef struct {
    char name[64];
    char params[MAX_PARAMS][64];
    int param_count;
    Func methods[MAX_METHODS];
    int method_count;
} Blueprint;

static Blueprint g_blueprints[MAX_BLUEPRINTS];
static int g_bp_count = 0;

static Blueprint *find_blueprint(const char *name) {
    for (int i = 0; i < g_bp_count; i++) {
        if (strcmp(g_blueprints[i].name, name) == 0) return &g_blueprints[i];
    }
    return NULL;
}

static Func *find_bp_method(Blueprint *bp, const char *mname) {
    if (!bp) return NULL;
    for (int i = 0; i < bp->method_count; i++) {
        if (strcmp(bp->methods[i].name, mname) == 0) return &bp->methods[i];
    }
    return NULL;
}
static Value make_list(void);
static void list_push(Value *list_val, Value item);
static Value parse_json_val(const char **pp);
static char *trim(char *s);
/* --- Turtle SVG Graphics State --- */
static double g_tx = 200.0, g_ty = 200.0, g_tangle = 0.0;
static char g_tcolor[32] = "#2563eb";
static char g_tsvg[16384] = "";

static void turtle_reset(void) {
    g_tx = 200.0; g_ty = 200.0; g_tangle = 0.0;
    snprintf(g_tcolor, sizeof(g_tcolor), "#2563eb");
    g_tsvg[0] = '\0';
}

static void turtle_forward(double dist) {
    double rad = g_tangle * 3.141592653589793 / 180.0;
    double nx = g_tx + cos(rad) * dist;
    double ny = g_ty + sin(rad) * dist;
    size_t cur = strlen(g_tsvg);
    if (cur + 180 < sizeof(g_tsvg)) {
        snprintf(g_tsvg + cur, sizeof(g_tsvg) - cur,
            "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"%s\" stroke-width=\"3\" stroke-linecap=\"round\"/>\n",
            g_tx, g_ty, nx, ny, g_tcolor);
    }
    g_tx = nx; g_ty = ny;
}

static void error_coach(int line_no, const char *msg, const char *hint);
#define MAX_DB_ROWS 100000
static Value db_load_all(const char *path) {
    Value rows = make_list();
    FILE *f = fopen(path, "r");
    if (!f) return rows;
    char line[MAX_LINE_LEN];
    while (fgets(line, sizeof(line), f)) {
        char *t = trim(line);
        if (!t[0]) continue;
        if (rows.list->count >= MAX_DB_ROWS) {
            error_coach(0, "Database row limit exceeded (100,000 rows).", "Split large datasets into smaller database files.");
            break;
        }
        const char *p = t;
        list_push(&rows, parse_json_val(&p));
    }
    fclose(f);
    return rows;
}



static char *g_lines[MAX_LINES];
static char *g_line_files[MAX_LINES];
static int g_line_nums[MAX_LINES];
static int g_line_count = 0;
static bool g_step_mode = false;
static bool g_step_quit = false;

static int g_checks_passed = 0;
static int g_checks_failed = 0;

static bool g_break = false;
static bool g_continue = false;
static bool g_returning = false;
static Value g_return_val;
static bool g_had_error = false;
static bool g_safe_mode = false;
static long g_safe_steps = 0;
#define MAX_SAFE_STEPS 100000L
static int g_re_steps = 0;
#define MAX_RE_STEPS 10000

static int g_expr_depth = 0;
#define MAX_EXPR_DEPTH 24
static int g_json_depth = 0;
#define MAX_JSON_DEPTH 64
#define MAX_RANGE_ITEMS 100000
static int g_ser_depth = 0;
#define MAX_SER_DEPTH 64

/* --- Mark-and-Sweep Garbage Collector --- */
typedef struct GcNode {
    void *ptr;
    bool marked;
    struct GcNode *next;
} GcNode;

static GcNode *g_gc_head = NULL;
static int g_gc_count = 0;
static int g_gc_threshold = 256;
static Value *g_gc_roots[128];
static int g_gc_root_count = 0;

static void gc_track(void *ptr) {
    if (!ptr) return;
    GcNode *n = (GcNode *)malloc(sizeof(GcNode));
    if (!n) { fprintf(stderr, "Say Error Coach: Out of memory.\n"); exit(1); }
    n->ptr = ptr;
    n->marked = false;
    n->next = g_gc_head;
    g_gc_head = n;
    g_gc_count++;
}

static void gc_update(void *old_ptr, void *new_ptr) {
    if (!old_ptr || old_ptr == new_ptr) return;
    for (GcNode *n = g_gc_head; n; n = n->next) {
        if (n->ptr == old_ptr) { n->ptr = new_ptr; return; }
    }
    gc_track(new_ptr);
}

static void gc_mark_ptr(void *ptr) {
    if (!ptr) return;
    for (GcNode *n = g_gc_head; n; n = n->next) {
        if (n->ptr == ptr) { n->marked = true; return; }
    }
}

static void gc_mark_value(const Value *v, int depth) {
    if (!v || depth >= MAX_SER_DEPTH) return;
    if (v->type == VAL_LIST && v->list) {
        gc_mark_ptr(v->list);
        if (v->list->items) {
            gc_mark_ptr(v->list->items);
            for (int i = 0; i < v->list->count; i++) gc_mark_value(&v->list->items[i], depth + 1);
        }
    } else if (v->type == VAL_MAP && v->map) {
        gc_mark_ptr(v->map);
        if (v->map->keys) gc_mark_ptr(v->map->keys);
        if (v->map->vals) {
            gc_mark_ptr(v->map->vals);
            for (int i = 0; i < v->map->count; i++) gc_mark_value(&v->map->vals[i], depth + 1);
        }
    }
}

static void gc_collect(void) {
    for (GcNode *n = g_gc_head; n; n = n->next) n->marked = false;
    for (int f = 0; f <= g_frame_top; f++) {
        for (int i = 0; i < g_frames[f].count; i++) {
            gc_mark_value(&g_frames[f].vars[i].val, 0);
        }
    }
    gc_mark_value(&g_return_val, 0);
    for (int r = 0; r < g_gc_root_count; r++) gc_mark_value(g_gc_roots[r], 0);
    GcNode **pp = &g_gc_head;
    while (*pp) {
        GcNode *cur = *pp;
        if (!cur->marked) {
            *pp = cur->next;
            free(cur->ptr);
            free(cur);
            g_gc_count--;
        } else {
            pp = &cur->next;
        }
    }
    g_gc_threshold = (g_gc_count * 2 > 256) ? (g_gc_count * 2) : 256;
}

static void gc_free_all(void) {
    GcNode *cur = g_gc_head;
    while (cur) {
        GcNode *next = cur->next;
        free(cur->ptr);
        free(cur);
        cur = next;
    }
    g_gc_head = NULL;
    g_gc_count = 0;
}

static void safe_appendf(char *buf, size_t sz, size_t *pos, const char *fmt, ...) {
    if (!buf || sz == 0 || *pos >= sz - 1) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, sz - *pos, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sz - *pos) *pos = sz - 1;
    else *pos += (size_t)n;
}

static void *xmalloc(size_t sz) {
    void *p = malloc(sz ? sz : 1);
    if (!p) { fprintf(stderr, "Say Error Coach: Out of memory.\n"); exit(1); }
    return p;
}

static void *xcalloc(size_t n, size_t sz) {
    void *p = calloc(n, sz);
    if (!p) { fprintf(stderr, "Say Error Coach: Out of memory.\n"); exit(1); }
    return p;
}

static void *xrealloc(void *ptr, size_t sz) {
    void *p = realloc(ptr, sz);
    if (!p) { fprintf(stderr, "Say Error Coach: Out of memory.\n"); exit(1); }
    return p;
}

static bool is_valid_color(const char *s) {
    if (!s || !s[0]) return false;
    if (s[0] == '#') {
        size_t len = strlen(s + 1);
        if (len != 3 && len != 6) return false;
        for (size_t i = 1; i <= len; i++) if (!isxdigit((unsigned char)s[i])) return false;
        return true;
    }
    for (const char *p = s; *p; p++) if (!isalpha((unsigned char)*p)) return false;
    return true;
}

static bool secure_token_hex(int hex_len, char *out, size_t out_sz) {
    if (hex_len < 1) hex_len = 1;
    if ((size_t)hex_len >= out_sz) hex_len = (int)out_sz - 1;
    int nbytes = (hex_len + 1) / 2;
    uint8_t buf[512];
    if (nbytes > (int)sizeof(buf)) nbytes = (int)sizeof(buf);
    bool got = false;
#ifdef _WIN32
    got = true;
    for (int i = 0; i < nbytes; i += 4) {
        unsigned int r = 0;
        if (rand_s(&r) != 0) { got = false; break; }
        for (int b = 0; b < 4 && (i + b) < nbytes; b++) buf[i + b] = (uint8_t)((r >> (b * 8)) & 0xff);
    }
#else
    FILE *ur = fopen("/dev/urandom", "rb");
    if (ur) {
        if ((int)fread(buf, 1, (size_t)nbytes, ur) == nbytes) got = true;
        fclose(ur);
    }
#endif
    if (!got) {
        out[0] = '\0';
        return false;
    }
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < hex_len; i++) {
        uint8_t byte = buf[i / 2];
        out[i] = (i % 2 == 0) ? hx[(byte >> 4) & 0xf] : hx[byte & 0xf];
    }
    out[hex_len] = '\0';
    return true;
}


#define MAX_ALLOW_RULES 32
static char g_allow_read[MAX_ALLOW_RULES][256];
static int g_allow_read_count = 0;
static char g_allow_write[MAX_ALLOW_RULES][256];
static int g_allow_write_count = 0;
static char g_allow_env[MAX_ALLOW_RULES][128];
static int g_allow_env_count = 0;

static const char *strip_dot_slash(const char *p) {
    while (p[0] == '.' && (p[1] == '/' || p[1] == '\\')) p += 2;
    return p;
}

static bool resolve_path_safe(const char *path, char *out, size_t out_sz) {
    if (!path || !path[0] || out_sz == 0) return false;
#ifdef _WIN32
    return _fullpath(out, path, out_sz) != NULL;
#else
    char tmp[4096];
    if (realpath(path, tmp) != NULL) {
        snprintf(out, out_sz, "%s", tmp);
        return true;
    }
    /* File may not exist yet (e.g., save/write): resolve parent directory + basename */
    const char *slash = strrchr(path, '/');
    char parent[4096], base[512];
    if (slash) {
        size_t plen = (size_t)(slash - path);
        if (plen == 0) snprintf(parent, sizeof(parent), "/");
        else {
            if (plen >= sizeof(parent)) plen = sizeof(parent) - 1;
            memcpy(parent, path, plen);
            parent[plen] = '\0';
        }
        snprintf(base, sizeof(base), "%s", slash + 1);
    } else {
        snprintf(parent, sizeof(parent), ".");
        snprintf(base, sizeof(base), "%s", path);
    }
    if (!base[0] || strcmp(base, "..") == 0) return false;
    if (realpath(parent, tmp) == NULL) return false;
    if (strcmp(tmp, "/") == 0) snprintf(out, out_sz, "/%s", base);
    else snprintf(out, out_sz, "%.3500s/%.500s", tmp, base);
    return true;
#endif
}

static bool path_is_allowed(const char *path, char rules[][256], int count) {
    if (!path || !path[0] || strstr(path, "..") != NULL) return false;
    char resolved_path[4096];
    const char *np = resolve_path_safe(path, resolved_path, sizeof(resolved_path)) ? resolved_path : strip_dot_slash(path);
    for (int i = 0; i < count; i++) {
        char resolved_rule[4096];
        const char *nr = resolve_path_safe(rules[i], resolved_rule, sizeof(resolved_rule)) ? resolved_rule : strip_dot_slash(rules[i]);
        size_t rlen = strlen(nr);
        if (rlen == 0) continue;
        while (rlen > 1 && (nr[rlen - 1] == '/' || nr[rlen - 1] == '\\')) rlen--;
        if (strncmp(np, nr, rlen) == 0 && (np[rlen] == '\0' || np[rlen] == '/' || np[rlen] == '\\' || (rlen == 1 && (nr[0] == '/' || nr[0] == '\\')))) {
            return true;
        }
    }
    return false;
}

static bool require_fs_permission(int line_no, const char *action) {
    if (g_safe_mode) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Sandbox blocked \"%s\" (--safe mode active).", action);
        error_coach(line_no, msg, "Run without --safe only if you trust this script.");
        return false;
    }
    return true;
}

static bool require_read_permission(int line_no, const char *action, const char *path) {
    if (!g_safe_mode) return true;
    if (path_is_allowed(path, g_allow_read, g_allow_read_count)) return true;
    char msg[220];
    snprintf(msg, sizeof(msg), "Sandbox blocked \"%s\" on \"%.100s\" (--safe mode active).", action, path ? path : "");
    error_coach(line_no, msg, "Pass --allow-read=<folder> or run without --safe.");
    return false;
}

static bool require_write_permission(int line_no, const char *action, const char *path) {
    if (!g_safe_mode) return true;
    if (path_is_allowed(path, g_allow_write, g_allow_write_count)) return true;
    char msg[220];
    snprintf(msg, sizeof(msg), "Sandbox blocked \"%s\" on \"%.100s\" (--safe mode active).", action, path ? path : "");
    error_coach(line_no, msg, "Pass --allow-write=<folder> or run without --safe.");
    return false;
}

static bool require_env_permission(int line_no, const char *key) {
    if (!g_safe_mode) return true;
    if (key && key[0]) {
        for (int i = 0; i < g_allow_env_count; i++) {
            if (strcmp(g_allow_env[i], key) == 0) return true;
        }
    }
    char msg[200];
    snprintf(msg, sizeof(msg), "Sandbox blocked \"env\" for \"%.80s\" (--safe mode active).", key ? key : "");
    error_coach(line_no, msg, "Pass --allow-env=<KEY> or run without --safe.");
    return false;
}

static bool g_allow_net = false;

static bool require_net_permission(int line_no, const char *action) {
    if (!g_safe_mode || g_allow_net) return true;
    char msg[180];
    snprintf(msg, sizeof(msg), "Sandbox blocked \"%s\" (--safe mode active).", action);
    error_coach(line_no, msg, "Pass --allow-net or run without --safe.");
    return false;
}

#define MAX_ROUTES 64
#define MAX_HTTP_REQ 16384
typedef struct {
    char method[8];
    char path[256];
    int body_start;
    int body_end;
} HttpRoute;

static HttpRoute g_routes[MAX_ROUTES];
static int g_route_count = 0;

static bool is_safe_math_expr(const char *s) {
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (isdigit(c) || isspace(c) || c == '.' || c == '+' || c == '-' ||
            c == '*' || c == '/' || c == '(' || c == ')') {
            continue;
        }
        if (strncmp(p, "mod", 3) == 0 && !isalnum((unsigned char)p[3])) { p += 2; continue; }
        if (strncmp(p, "power", 5) == 0 && !isalnum((unsigned char)p[5])) { p += 4; continue; }
        return false;
    }
    return true;
}

static void html_escape(const char *in, char *out, size_t out_sz) {
    size_t pos = 0;
    for (const char *p = in; *p && pos + 7 < out_sz; p++) {
        if (*p == '&') { memcpy(out + pos, "&amp;", 5); pos += 5; }
        else if (*p == '<') { memcpy(out + pos, "&lt;", 4); pos += 4; }
        else if (*p == '>') { memcpy(out + pos, "&gt;", 4); pos += 4; }
        else if (*p == '"') { memcpy(out + pos, "&quot;", 6); pos += 6; }
        else if (*p == '\'') { memcpy(out + pos, "&#39;", 5); pos += 5; }
        else { out[pos++] = *p; }
    }
    out[pos] = '\0';
}

static void json_escape(const char *in, char *out, size_t out_sz) {
    size_t pos = 0;
    for (const char *p = in; *p && pos + 7 < out_sz; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') { out[pos++] = '\\'; out[pos++] = (char)c; }
        else if (c == '\n') { out[pos++] = '\\'; out[pos++] = 'n'; }
        else if (c == '\r') { out[pos++] = '\\'; out[pos++] = 'r'; }
        else if (c == '\t') { out[pos++] = '\\'; out[pos++] = 't'; }
        else if (c == '\b') { out[pos++] = '\\'; out[pos++] = 'b'; }
        else if (c == '\f') { out[pos++] = '\\'; out[pos++] = 'f'; }
        else if (c < 0x20) {
            int n = snprintf(out + pos, out_sz - pos, "\\u%04x", (unsigned int)c);
            if (n > 0 && (size_t)n < out_sz - pos) pos += (size_t)n;
        }
        else { out[pos++] = (char)c; }
    }
    out[pos] = '\0';
}

static bool const_time_eq(const char *a, const char *b) {
    size_t la = strlen(a), lb = strlen(b);
    size_t maxl = la > lb ? la : lb;
    unsigned char diff = (la != lb) ? 1 : 0;
    for (size_t i = 0; i < maxl; i++) {
        unsigned char ca = (i < la) ? (unsigned char)a[i] : 0;
        unsigned char cb = (i < lb) ? (unsigned char)b[i] : 0;
        diff |= (unsigned char)(ca ^ cb);
    }
    return diff == 0;
}

/* FIPS 180-4 SHA-256 (zero external dependencies) */
static uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha256_raw(const uint8_t *data, size_t len, uint8_t out[32]) {
    static const uint32_t k[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t h[8] = {
        0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
        0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
    };
    size_t padded = ((len + 9 + 63) / 64) * 64;
    uint8_t *msg = (uint8_t *)xcalloc(padded, 1);
    if (len > 0) memcpy(msg, data, len);
    msg[len] = 0x80;
    uint64_t bit_len = (uint64_t)len * 8ULL;
    for (int i = 0; i < 8; i++) msg[padded - 1 - i] = (uint8_t)((bit_len >> (i * 8)) & 0xff);

    for (size_t off = 0; off < padded; off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)msg[off + i*4] << 24) | ((uint32_t)msg[off + i*4 + 1] << 16) |
                   ((uint32_t)msg[off + i*4 + 2] << 8) | (uint32_t)msg[off + i*4 + 3];
        }
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
            uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
            w[i] = w[i-16] + s0 + w[i-7] + s1;
        }
        uint32_t a=h[0], b=h[1], c=h[2], d=h[3], e=h[4], f=h[5], g=h[6], hh=h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        h[0]+=a; h[1]+=b; h[2]+=c; h[3]+=d; h[4]+=e; h[5]+=f; h[6]+=g; h[7]+=hh;
    }
    free(msg);
    for (int i = 0; i < 8; i++) {
        out[i*4]     = (uint8_t)((h[i] >> 24) & 0xff);
        out[i*4 + 1] = (uint8_t)((h[i] >> 16) & 0xff);
        out[i*4 + 2] = (uint8_t)((h[i] >> 8) & 0xff);
        out[i*4 + 3] = (uint8_t)(h[i] & 0xff);
    }
}

static void sha256_hex(const char *data, char out_hex[65]) {
    uint8_t digest[32];
    sha256_raw((const uint8_t *)data, strlen(data), digest);
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i*2]     = hx[(digest[i] >> 4) & 0xf];
        out_hex[i*2 + 1] = hx[digest[i] & 0xf];
    }
    out_hex[64] = '\0';
}

static void hmac_sha256(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[32]) {
    uint8_t kbuf[64];
    memset(kbuf, 0, sizeof(kbuf));
    if (klen > 64) sha256_raw(key, klen, kbuf);
    else if (klen > 0) memcpy(kbuf, key, klen);
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) { ipad[i] = kbuf[i] ^ 0x36; opad[i] = kbuf[i] ^ 0x5c; }
    uint8_t *inner = (uint8_t *)xmalloc(64 + mlen);
    memcpy(inner, ipad, 64);
    if (mlen > 0) memcpy(inner + 64, msg, mlen);
    uint8_t ihash[32];
    sha256_raw(inner, 64 + mlen, ihash);
    free(inner);
    uint8_t outer[96];
    memcpy(outer, opad, 64);
    memcpy(outer + 64, ihash, 32);
    sha256_raw(outer, 96, out);
}

static void pbkdf2_hmac_sha256_hex(const char *pw, const char *salt_hex, int iters, char out_hex[65]) {
    size_t slen = strlen(salt_hex);
    uint8_t *sbuf = (uint8_t *)xmalloc(slen + 4);
    memcpy(sbuf, salt_hex, slen);
    sbuf[slen] = 0; sbuf[slen + 1] = 0; sbuf[slen + 2] = 0; sbuf[slen + 3] = 1;
    uint8_t u[32], t[32];
    hmac_sha256((const uint8_t *)pw, strlen(pw), sbuf, slen + 4, u);
    free(sbuf);
    memcpy(t, u, 32);
    for (int i = 1; i < iters; i++) {
        hmac_sha256((const uint8_t *)pw, strlen(pw), u, 32, u);
        for (int j = 0; j < 32; j++) t[j] ^= u[j];
    }
    static const char hx[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++) {
        out_hex[i*2]     = hx[(t[i] >> 4) & 0xf];
        out_hex[i*2 + 1] = hx[t[i] & 0xf];
    }
    out_hex[64] = '\0';
}

static int g_try_depth = 0;
static char g_last_error[256] = "";
static char g_imports[64][256];
static int g_import_count = 0;

static int edit_distance(const char *a, const char *b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 60) la = 60;
    if (lb > 60) lb = 60;
    int dp[64][64];
    for (int i = 0; i <= la; i++) dp[i][0] = i;
    for (int j = 0; j <= lb; j++) dp[0][j] = j;
    for (int i = 1; i <= la; i++) {
        for (int j = 1; j <= lb; j++) {
            int cost = (tolower((unsigned char)a[i - 1]) == tolower((unsigned char)b[j - 1])) ? 0 : 1;
            int del = dp[i - 1][j] + 1;
            int ins = dp[i][j - 1] + 1;
            int sub = dp[i - 1][j - 1] + cost;
            int m = del < ins ? del : ins;
            dp[i][j] = sub < m ? sub : m;
        }
    }
    return dp[la][lb];
}

static const char *suggest_keyword(const char *word) {
    static const char *kws[] = {
        "set", "keep", "show", "ask", "add", "remove", "clear", "if",
        "otherwise", "repeat", "while", "for", "define", "give", "check",
        "try", "use", "save", "append", "stop", "skip", NULL
    };
    const char *best = NULL;
    int best_d = 3;
    for (int i = 0; kws[i]; i++) {
        int d = edit_distance(word, kws[i]);
        if (d > 0 && d < best_d) { best_d = d; best = kws[i]; }
    }
    return best;
}

static const char *suggest_var(const char *name) {
    if (!name || !name[0]) return NULL;
    const char *best = NULL;
    int best_d = 3;
    int frames_to_check[2] = { g_frame_top, 0 };
    for (int fi = 0; fi < 2; fi++) {
        int f = frames_to_check[fi];
        if (fi == 1 && f == frames_to_check[0]) break;
        for (int i = 0; i < g_frames[f].count; i++) {
            int d = edit_distance(name, g_frames[f].vars[i].name);
            if (d > 0 && d < best_d) {
                best_d = d;
                best = g_frames[f].vars[i].name;
            }
        }
    }
    return best;
}

static void error_coach(int line_no, const char *msg, const char *hint) {
    if (g_had_error && g_try_depth == 0) return;
    strncpy(g_last_error, msg, sizeof(g_last_error) - 1);
    g_last_error[sizeof(g_last_error) - 1] = '\0';
    g_had_error = true;
    if (g_try_depth > 0) return;
    if (line_no > 0 && line_no <= g_line_count) {
        int idx = line_no - 1;
        const char *fname = g_line_files[idx];
        int real_ln = g_line_nums[idx] > 0 ? g_line_nums[idx] : line_no;
        if (fname && fname[0]) {
            fprintf(stderr, "\nSay Error Coach (%s, Line %d):\n", fname, real_ln);
        } else {
            fprintf(stderr, "\nSay Error Coach (Line %d):\n", real_ln);
        }
        if (g_lines[idx] && g_lines[idx][0]) {
            fprintf(stderr, "  > %s\n", g_lines[idx]);
        }
        fprintf(stderr, "  %s\n", msg);
    } else if (line_no > 0) {
        fprintf(stderr, "\nSay Error Coach (Line %d):\n  %s\n", line_no, msg);
    } else {
        fprintf(stderr, "\nSay Error Coach:\n  %s\n", msg);
    }
    if (hint && hint[0]) fprintf(stderr, "  Hint: %s\n", hint);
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
    size_t slen = strlen(s);
    if (slen >= MAX_STR) slen = MAX_STR - 1;
    memcpy(v.str, s, slen);
    v.str[slen] = '\0';
    return v;
}

static Value make_list(void) {
    Value v = make_nothing();
    v.type = VAL_LIST;
    v.list = (List *)xcalloc(1, sizeof(List));
    gc_track(v.list);
    v.list->cap = 16;
    v.list->count = 0;
    v.list->items = (Value *)xcalloc((size_t)v.list->cap, sizeof(Value));
    gc_track(v.list->items);
    return v;
}

static void list_push(Value *list_val, Value item) {
    if (list_val->type != VAL_LIST) return;
    if (list_val->list->count >= list_val->list->cap) {
        void *old_items = list_val->list->items;
        list_val->list->cap *= 2;
        list_val->list->items = (Value *)xrealloc(
            old_items,
            (size_t)list_val->list->cap * sizeof(Value)
        );
        gc_update(old_items, list_val->list->items);
    }
    list_val->list->items[list_val->list->count++] = item;
}
static Value make_map(void) {
    Value v = make_nothing();
    v.type = VAL_MAP;
    v.map = (Map *)xcalloc(1, sizeof(Map));
    gc_track(v.map);
    v.map->cap = 16;
    v.map->count = 0;
    v.map->keys = (char (*)[64])xcalloc((size_t)v.map->cap, 64);
    v.map->vals = (Value *)xcalloc((size_t)v.map->cap, sizeof(Value));
    gc_track(v.map->keys);
    gc_track(v.map->vals);
    return v;
}

static void map_set(Value *m, const char *key, Value val) {
    if (m->type != VAL_MAP) return;
    for (int i = 0; i < m->map->count; i++) {
        if (strcmp(m->map->keys[i], key) == 0) {
            m->map->vals[i] = val;
            return;
        }
    }
    if (m->map->count >= m->map->cap) {
        void *old_k = m->map->keys, *old_v = m->map->vals;
        m->map->cap *= 2;
        m->map->keys = (char (*)[64])xrealloc(old_k, (size_t)m->map->cap * 64);
        m->map->vals = (Value *)xrealloc(old_v, (size_t)m->map->cap * sizeof(Value));
        gc_update(old_k, m->map->keys);
        gc_update(old_v, m->map->vals);
    }
    strncpy(m->map->keys[m->map->count], key, 63);
    m->map->keys[m->map->count][63] = '\0';
    m->map->vals[m->map->count] = val;
    m->map->count++;
}

static Value *map_get(Value *m, const char *key) {
    if (m->type != VAL_MAP) return NULL;
    for (int i = 0; i < m->map->count; i++) {
        if (strcmp(m->map->keys[i], key) == 0) return &m->map->vals[i];
    }
    return NULL;
}


static void value_to_str(const Value *v, char *out, size_t out_sz) {
    if (out_sz == 0) return;
    if (g_ser_depth >= MAX_SER_DEPTH) {
        snprintf(out, out_sz, "...");
        return;
    }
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
        g_ser_depth++;
        size_t pos = 0;
        out[0] = '\0';
        safe_appendf(out, out_sz, &pos, "[");
        for (int i = 0; i < v->list->count && pos < out_sz - 2; i++) {
            char tmp[256];
            value_to_str(&v->list->items[i], tmp, sizeof(tmp));
            if (i > 0) safe_appendf(out, out_sz, &pos, ", ");
            if (v->list->items[i].type == VAL_STR) safe_appendf(out, out_sz, &pos, "\"%s\"", tmp);
            else safe_appendf(out, out_sz, &pos, "%s", tmp);
        }
        safe_appendf(out, out_sz, &pos, "]");
        g_ser_depth--;
    } else if (v->type == VAL_MAP) {
        g_ser_depth++;
        size_t pos = 0;
        out[0] = '\0';
        safe_appendf(out, out_sz, &pos, "{ ");
        for (int i = 0; i < v->map->count && pos < out_sz - 4; i++) {
            char tmp[256];
            value_to_str(&v->map->vals[i], tmp, sizeof(tmp));
            if (i > 0) safe_appendf(out, out_sz, &pos, ", ");
            if (v->map->vals[i].type == VAL_STR) safe_appendf(out, out_sz, &pos, "%s: \"%s\"", v->map->keys[i], tmp);
            else safe_appendf(out, out_sz, &pos, "%s: %s", v->map->keys[i], tmp);
        }
        safe_appendf(out, out_sz, &pos, " }");
        g_ser_depth--;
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
            if (a->list->count != b->list->count) return false;
            for (int i = 0; i < a->list->count; i++) {
                if (!values_equal(&a->list->items[i], &b->list->items[i])) return false;
            }
            return true;
        case VAL_MAP:
            if (a->map->count != b->map->count) return false;
            for (int i = 0; i < a->map->count; i++) {
                Value *bv = map_get((Value *)b, a->map->keys[i]);
                if (!bv || !values_equal(&a->map->vals[i], bv)) return false;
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
    if (v->type == VAL_LIST) return v->list->count > 0;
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
        if (src[i] == '\\' && src[i + 1] == '"') {
            dst[pos++] = '"';
            i++;
            continue;
        }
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
                safe_appendf(dst, dst_sz, &pos, "%s", buf);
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
    int depth_p = 0, depth_b = 0, depth_c = 0;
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
        else if (c == '{') depth_c++;
        else if (c == '}') depth_c--;
        else if (depth_p == 0 && depth_b == 0 && depth_c == 0) {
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
        int depth_p = 0, depth_b = 0, depth_c = 0;
        while (1) {
            char c = *p;
            if (!c || (c == ',' && !in_str && depth_p == 0 && depth_b == 0 && depth_c == 0)) {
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
                else if (c == '{') depth_c++;
                else if (c == '}') depth_c--;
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


/* --- Portable C99 RegEx (works on Windows, macOS, Linux, zero deps) --- */
static bool re_match_class(const char *p, char c, const char **next_p) {
    bool neg = false;
    if (*p == '^') { neg = true; p++; }
    bool hit = false;
    while (*p && *p != ']') {
        if (p[1] == '-' && p[2] && p[2] != ']') {
            if ((unsigned char)c >= (unsigned char)p[0] && (unsigned char)c <= (unsigned char)p[2]) hit = true;
            p += 3;
        } else {
            if (c == *p) hit = true;
            p++;
        }
    }
    if (*p == ']') p++;
    *next_p = p;
    return neg ? !hit : hit;
}

static bool re_match_atom(const char *p, char c, const char **next_p) {
    if (!c) return false;
    if (*p == '.') { *next_p = p + 1; return true; }
    if (*p == '\\' && p[1]) {
        *next_p = p + 2;
        if (p[1] == 'd') return isdigit((unsigned char)c) != 0;
        if (p[1] == 'w') return isalnum((unsigned char)c) || c == '_';
        if (p[1] == 's') return isspace((unsigned char)c) != 0;
        return c == p[1];
    }
    if (*p == '[') return re_match_class(p + 1, c, next_p);
    *next_p = p + 1;
    return c == *p;
}

static bool re_match_here(const char *p, const char *t) {
    if (++g_re_steps > MAX_RE_STEPS) return false;
    if (*p == '\0') return true;
    if (p[0] == '$' && p[1] == '\0') return *t == '\0';
    const char *np = p;
    if (*p == '[') {
        const char *q = p + 1;
        if (*q == '^') q++;
        while (*q && *q != ']') q++;
        np = (*q == ']') ? q + 1 : q;
    } else if (*p == '\\' && p[1]) {
        np = p + 2;
    } else {
        np = p + 1;
    }
    if (*np == '*' || *np == '+' || *np == '?') {
        char quant = *np;
        const char *rest = np + 1;
        if (quant == '?') {
            const char *dummy;
            if (*t && re_match_atom(p, *t, &dummy) && re_match_here(rest, t + 1)) return true;
            return re_match_here(rest, t);
        }
        int min_cnt = (quant == '+') ? 1 : 0;
        const char *cur = t;
        int cnt = 0;
        while (*cur) {
            const char *dummy;
            if (!re_match_atom(p, *cur, &dummy)) break;
            cur++; cnt++;
        }
        while (cnt >= min_cnt) {
            if (re_match_here(rest, t + cnt)) return true;
            cnt--;
        }
        return false;
    }
    const char *after;
    if (*t && re_match_atom(p, *t, &after)) return re_match_here(after, t + 1);
    return false;
}

static bool regex_search(const char *pattern, const char *text) {
    g_re_steps = 0;
    if (*pattern == '^') return re_match_here(pattern + 1, text);
    do {
        if (re_match_here(pattern, text)) return true;
    } while (*text++ != '\0');
    return false;
}

/* --- JSON serializer & parser --- */
static void value_to_json(const Value *v, char *out, size_t out_sz) {
    if (out_sz == 0) return;
    if (g_ser_depth >= MAX_SER_DEPTH) {
        snprintf(out, out_sz, "null");
        if (!g_had_error) error_coach(0, "JSON serialization exceeds maximum depth (64).", "Keep nested lists and maps within 64 levels.");
        return;
    }
    if (v->type == VAL_NOTHING) {
        snprintf(out, out_sz, "null");
    } else if (v->type == VAL_BOOL) {
        snprintf(out, out_sz, "%s", v->b ? "true" : "false");
    } else if (v->type == VAL_NUM) {
        if (fabs(v->num - round(v->num)) < 1e-9) snprintf(out, out_sz, "%.0f", v->num);
        else snprintf(out, out_sz, "%g", v->num);
    } else if (v->type == VAL_STR) {
        char esc[MAX_STR];
        json_escape(v->str, esc, sizeof(esc));
        snprintf(out, out_sz, "\"%.900s\"", esc);
    } else if (v->type == VAL_LIST) {
        g_ser_depth++;
        size_t pos = 0;
        out[0] = '\0';
        safe_appendf(out, out_sz, &pos, "[");
        for (int i = 0; i < v->list->count && pos < out_sz - 2; i++) {
            char tmp[256];
            value_to_json(&v->list->items[i], tmp, sizeof(tmp));
            if (i > 0) safe_appendf(out, out_sz, &pos, ", ");
            safe_appendf(out, out_sz, &pos, "%s", tmp);
        }
        safe_appendf(out, out_sz, &pos, "]");
        g_ser_depth--;
    } else if (v->type == VAL_MAP) {
        g_ser_depth++;
        size_t pos = 0;
        out[0] = '\0';
        safe_appendf(out, out_sz, &pos, "{");
        for (int i = 0; i < v->map->count && pos < out_sz - 2; i++) {
            char tmp[256];
            char ekey[192];
            value_to_json(&v->map->vals[i], tmp, sizeof(tmp));
            json_escape(v->map->keys[i], ekey, sizeof(ekey));
            if (i > 0) safe_appendf(out, out_sz, &pos, ", ");
            safe_appendf(out, out_sz, &pos, "\"%s\": %s", ekey, tmp);
        }
        safe_appendf(out, out_sz, &pos, "}");
        g_ser_depth--;
    }
}

static Value parse_json_val(const char **pp);
static void skip_ws(const char **pp) { while (**pp && isspace((unsigned char)**pp)) (*pp)++; }

static void parse_json_str(const char **pp, char *buf, size_t bsz) {
    size_t k = 0;
    if (**pp == '"') (*pp)++;
    while (**pp && **pp != '"') {
        if (**pp == '\\' && (*pp)[1]) { (*pp)++; }
        if (k + 1 < bsz) buf[k++] = **pp;
        (*pp)++;
    }
    if (**pp == '"') (*pp)++;
    buf[k] = '\0';
}

static Value parse_json_val_inner(const char **pp);
static Value parse_json_val(const char **pp) {
    if (g_json_depth >= MAX_JSON_DEPTH) {
        if (!g_had_error) error_coach(0, "JSON nesting exceeds maximum depth (64).", "Keep JSON objects and arrays within 64 levels of nesting.");
        return make_nothing();
    }
    g_json_depth++;
    Value v = parse_json_val_inner(pp);
    g_json_depth--;
    return v;
}
static Value parse_json_val_inner(const char **pp) {
    skip_ws(pp);
    if (**pp == '"') {
        char buf[MAX_STR];
        parse_json_str(pp, buf, sizeof(buf));
        return make_str(buf);
    }
    if (strncmp(*pp, "true", 4) == 0) { *pp += 4; return make_bool(true); }
    if (strncmp(*pp, "false", 5) == 0) { *pp += 5; return make_bool(false); }
    if (strncmp(*pp, "null", 4) == 0) { *pp += 4; return make_nothing(); }
    if (**pp == '[') {
        (*pp)++;
        Value lst = make_list();
        skip_ws(pp);
        if (**pp == ']') { (*pp)++; return lst; }
        while (**pp) {
            list_push(&lst, parse_json_val(pp));
            skip_ws(pp);
            if (**pp == ',') { (*pp)++; continue; }
            if (**pp == ']') { (*pp)++; break; }
            break;
        }
        return lst;
    }
    if (**pp == '{') {
        (*pp)++;
        Value m = make_map();
        skip_ws(pp);
        if (**pp == '}') { (*pp)++; return m; }
        while (**pp) {
            skip_ws(pp);
            char key[64];
            parse_json_str(pp, key, sizeof(key));
            skip_ws(pp);
            if (**pp == ':') (*pp)++;
            map_set(&m, key, parse_json_val(pp));
            skip_ws(pp);
            if (**pp == ',') { (*pp)++; continue; }
            if (**pp == '}') { (*pp)++; break; }
            break;
        }
        return m;
    }
    char *endp = NULL;
    double d = strtod(*pp, &endp);
    if (endp && endp != *pp) { *pp = endp; return make_num(d); }
    return make_nothing();
}

static int find_arith_op_right(const char *s, char op) {
    int len = (int)strlen(s);
    int paren = 0, brack = 0, brace = 0;
    char in_str = 0;
    for (int i = len - 1; i >= 0; i--) {
        char c = s[i];
        if (c == '"' || c == '\'') {
            int bs = 0;
            while (i - 1 - bs >= 0 && s[i - 1 - bs] == '\\') bs++;
            if (bs % 2 == 1) continue;
            if (!in_str) in_str = c;
            else if (in_str == c) in_str = 0;
            continue;
        }
        if (in_str) continue;
        if (c == ')') paren++;
        else if (c == '(') paren--;
        else if (c == ']') brack++;
        else if (c == '[') brack--;
        else if (c == '}') brace++;
        else if (c == '{') brace--;
        if (paren == 0 && brack == 0 && brace == 0 && c == op) {
            /* Skip unary +/- or compound operators */
            int j = i - 1;
            while (j >= 0 && isspace((unsigned char)s[j])) j--;
            if (j < 0) continue;
            char prev = s[j];
            if (prev == '(' || prev == '[' || prev == ',' || prev == '+' || prev == '-' ||
                prev == '*' || prev == '/' || prev == '=' || prev == '&' || prev == '|' ||
                prev == '^' || prev == '<' || prev == '>' || prev == '~' || prev == ':') {
                continue;
            }
            /* Avoid splitting inside +=, -=, *=, /= */
            if (s[i + 1] == '=') continue;
            /* Avoid splitting negative literal after prefix keywords like `abs -9` or `round -3.7` */
            if (c == '-' && i > 0 && isspace((unsigned char)s[i - 1]) && !isspace((unsigned char)s[i + 1])) {
                continue;
            }
            return i;
        }
    }
    return -1;
}

static Value eval_expr_inner(const char *raw, int line_no);
static Value eval_expr(const char *raw, int line_no) {
    if (g_had_error) return make_nothing();
    if (g_expr_depth >= MAX_EXPR_DEPTH) {
        error_coach(line_no, "Expression nesting too deep.", "Break complex expressions into smaller lines.");
        return make_nothing();
    }
    g_expr_depth++;
    Value v = eval_expr_inner(raw, line_no);
    g_expr_depth--;
    return v;
}
static Value eval_expr_inner(const char *raw, int line_no) {
    char buf[MAX_LINE_LEN];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    char *s = trim(buf);
    if (!s[0]) return make_nothing();

    int idx;
    /* Inline ternary: <then_val> if <cond> otherwise <else_val> */
    {
        int oth_idx = find_op_right(s, " otherwise ");
        if (oth_idx > 0) {
            char left_part[MAX_LINE_LEN];
            memcpy(left_part, s, (size_t)oth_idx);
            left_part[oth_idx] = '\0';
            int if_idx = find_op_right(left_part, " if ");
            if (if_idx > 0) {
                left_part[if_idx] = '\0';
                Value cond = eval_expr(left_part + if_idx + 4, line_no);
                if (value_truthy(&cond)) return eval_expr(left_part, line_no);
                return eval_expr(s + oth_idx + 11, line_no);
            }
        }
    }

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
            ? (l.list->items == r.list->items)
            : values_equal(&l, &r);
        return make_bool(!same);
    }
    if ((idx = find_op_right(s, " is same as ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 12, line_no);
        bool same = (l.type == VAL_LIST && r.type == VAL_LIST)
            ? (l.list->items == r.list->items)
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
            for (int k = 0; k < col.list->count; k++) {
                if (values_equal(&col.list->items[k], &item)) { found = true; break; }
            }
        } else if (col.type == VAL_MAP && item.type == VAL_STR) {
            found = map_get(&col, item.str) != NULL;
        } else if (col.type == VAL_STR && item.type == VAL_STR) {
            found = strstr(col.str, item.str) != NULL;
        }
        return make_bool(!found);
    }
    if (strncmp(s, "replace ", 8) != 0 && (idx = find_op_right(s, " in ")) >= 0) {
        s[idx] = '\0';
        Value item = eval_expr(s, line_no);
        Value col = eval_expr(s + idx + 4, line_no);
        bool found = false;
        if (col.type == VAL_LIST) {
            for (int k = 0; k < col.list->count; k++) {
                if (values_equal(&col.list->items[k], &item)) { found = true; break; }
            }
        } else if (col.type == VAL_MAP && item.type == VAL_STR) {
            found = map_get(&col, item.str) != NULL;
        } else if (col.type == VAL_STR && item.type == VAL_STR) {
            found = strstr(col.str, item.str) != NULL;
        }
        return make_bool(found);
    }

    /* Constant-time secret comparison: hash1 secure equals hash2 */
    if ((idx = find_op_right(s, " secure equals ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 15, line_no);
        char ls[MAX_STR], rs[MAX_STR];
        value_to_str(&l, ls, sizeof(ls));
        value_to_str(&r, rs, sizeof(rs));
        return make_bool(const_time_eq(ls, rs));
    }

    /* RegEx match operator: text matches "pattern" */
    if ((idx = find_op_right(s, " matches ")) >= 0) {
        s[idx] = '\0';
        Value txt = eval_expr(s, line_no);
        Value pat = eval_expr(s + idx + 9, line_no);
        return make_bool(regex_search(pat.str, txt.str));
    }

    const char *cmps[] = {
        " is greater than ", " is less than ", " is at least ", " is at most ",
        " is not ", " equals "
    };
    if (strncmp(s, "db find ", 8) != 0)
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
        if (v.type == VAL_LIST) return make_bool(v.list->count == 0);
        if (v.type == VAL_MAP) return make_bool(v.map->count == 0);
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
        long long sh = (long long)r.num;
        if (sh < 0 || sh >= 64) { error_coach(line_no, "Bit shift amount must be between 0 and 63.", "Use a shift count from 0 to 63."); return make_num(0); }
        return make_num((double)((long long)((uint64_t)(long long)l.num << (unsigned int)sh)));
    }
    if ((idx = find_op_right(s, " shift right ")) >= 0 || (idx = find_op_right(s, " >> ")) >= 0) {
        size_t olen = (strncmp(s + idx, " shift right ", 13) == 0) ? 13 : 4;
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + olen, line_no);
        long long sh = (long long)r.num;
        if (sh < 0 || sh >= 64) { error_coach(line_no, "Bit shift amount must be between 0 and 63.", "Use a shift count from 0 to 63."); return make_num(0); }
        return make_num((double)((long long)l.num >> (unsigned int)sh));
    }

    {
        int ip = find_arith_op_right(s, '+');
        int im = find_arith_op_right(s, '-');
        if (ip >= 0 || im >= 0) {
            bool is_plus = (ip > im);
            idx = is_plus ? ip : im;
            s[idx] = '\0';
            Value l = eval_expr(s, line_no);
            Value r = eval_expr(s + idx + 1, line_no);
            if (is_plus && (l.type == VAL_STR || r.type == VAL_STR)) {
                char ls[MAX_STR], rs[MAX_STR], out[MAX_STR];
                value_to_str(&l, ls, sizeof(ls));
                value_to_str(&r, rs, sizeof(rs));
                size_t ll = strlen(ls); if (ll >= sizeof(out)) ll = sizeof(out) - 1;
                memcpy(out, ls, ll);
                size_t rl = strlen(rs); if (ll + rl >= sizeof(out)) rl = sizeof(out) - 1 - ll;
                memcpy(out + ll, rs, rl);
                out[ll + rl] = '\0';
                return make_str(out);
            }
            return make_num(is_plus ? (l.num + r.num) : (l.num - r.num));
        }
    }
    {
        int imul = find_arith_op_right(s, '*');
        int idiv = find_arith_op_right(s, '/');
        if (imul >= 0 || idiv >= 0) {
            bool is_mul = (imul > idiv);
            idx = is_mul ? imul : idiv;
            s[idx] = '\0';
            Value l = eval_expr(s, line_no);
            Value r = eval_expr(s + idx + 1, line_no);
            if (!is_mul) {
                if (r.num == 0.0) {
                    error_coach(line_no, "Cannot divide by zero.", "Check `if b is not 0:` before dividing.");
                    return make_nothing();
                }
                return make_num(l.num / r.num);
            }
            return make_num(l.num * r.num);
        }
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
        if (r.num == 0.0) { error_coach(line_no, "Cannot take mod by zero.", "Check `if b is not 0:` before using mod."); return make_nothing(); }
        return make_num(fmod(l.num, r.num));
    }
    if ((idx = find_op_right(s, " power ")) >= 0) {
        s[idx] = '\0';
        Value l = eval_expr(s, line_no);
        Value r = eval_expr(s + idx + 7, line_no);
        double res = pow(l.num, r.num);
        if (isnan(res) || isinf(res)) {
            error_coach(line_no, "Power result is not a finite number.", "Avoid overflow or fractional powers of negative numbers.");
            return make_nothing();
        }
        return make_num(res);
    }
    if (strncmp(s, "bit not ", 8) == 0) {
        Value r = eval_expr(s + 8, line_no);
        return make_num((double)(~(long long)r.num));
    }
    if (s[0] == '~') {
        Value r = eval_expr(s + 1, line_no);
        return make_num((double)(~(long long)r.num));
    }

    if (strncmp(s, "solve ", 6) == 0) {
        Value expr_v = eval_expr(s + 6, line_no);
        if (expr_v.type == VAL_STR) {
            if (!is_safe_math_expr(expr_v.str)) {
                error_coach(line_no, "Blocked unsafe expression in \"solve\".", "Only numbers, parentheses, and math operators (+ - * / mod power) are allowed in solve.");
                return make_nothing();
            }
            return eval_expr(expr_v.str, line_no);
        }
        return expr_v;
    }

    if (strncmp(s, "length of ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        if (v.type == VAL_LIST) return make_num(v.list->count);
        if (v.type == VAL_MAP) return make_num(v.map->count);
        if (v.type == VAL_STR) return make_num((double)strlen(v.str));
        return make_num(0);
    }
    if (strncmp(s, "type of ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        if (v.type == VAL_NUM) return make_str("number");
        if (v.type == VAL_STR) return make_str("text");
        if (v.type == VAL_BOOL) return make_str("bool");
        if (v.type == VAL_LIST) return make_str("list");
        if (v.type == VAL_MAP) {
            Value *tp = map_get(&v, "__type__");
            if (tp && tp->type == VAL_STR) return make_str(tp->str);
            return make_str("map");
        }
        return make_str("nothing");
    }
    if (strncmp(s, "counts of ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        Value m = make_map();
        if (v.type == VAL_LIST) {
            for (int k = 0; k < v.list->count; k++) {
                char ks[64];
                value_to_str(&v.list->items[k], ks, sizeof(ks));
                Value *cur = map_get(&m, ks);
                map_set(&m, ks, make_num(cur ? (cur->num + 1.0) : 1.0));
            }
        }
        return m;
    }
    if (strncmp(s, "replace ", 8) == 0) {
        char *with = strstr(s + 8, " with ");
        char *in_kw = with ? strstr(with + 6, " in ") : NULL;
        if (with && in_kw) {
            *with = '\0';
            *in_kw = '\0';
            Value oldv = eval_expr(s + 8, line_no);
            Value newv = eval_expr(with + 6, line_no);
            Value txtv = eval_expr(in_kw + 4, line_no);
            char out[MAX_STR] = "";
            size_t pos = 0, olen = strlen(oldv.str), nlen = strlen(newv.str);
            if (olen == 0) return txtv;
            const char *p = txtv.str;
            const char *hit;
            while ((hit = strstr(p, oldv.str)) != NULL) {
                size_t chunk = (size_t)(hit - p);
                if (pos + chunk < sizeof(out) - 1) { memcpy(out + pos, p, chunk); pos += chunk; }
                if (pos + nlen < sizeof(out) - 1) { memcpy(out + pos, newv.str, nlen); pos += nlen; }
                p = hit + olen;
            }
            size_t rem = strlen(p);
            if (pos + rem >= sizeof(out)) rem = sizeof(out) - 1 - pos;
            memcpy(out + pos, p, rem);
            out[pos + rem] = '\0';
            return make_str(out);
        }
    }
    if (strcmp(s, "time ms") == 0) {
        return make_num((double)clock() * 1000.0 / (double)CLOCKS_PER_SEC);
    }
    if (strncmp(s, "new ", 4) == 0 && s[slen - 1] == ')') {
        char *lp = strchr(s + 4, '(');
        if (lp) {
            char bpname[64];
            size_t nlen = (size_t)(lp - (s + 4));
            if (nlen < sizeof(bpname)) {
                memcpy(bpname, s + 4, nlen); bpname[nlen] = '\0';
                Blueprint *bp = find_blueprint(trim(bpname));
                if (!bp) {
                    char msg[160];
                    snprintf(msg, sizeof(msg), "Unknown blueprint \"%.60s\".", bpname);
                    error_coach(line_no, msg, "Define it first with: define blueprint Name(fields):");
                    return make_nothing();
                }
                Value obj = make_map();
                map_set(&obj, "__type__", make_str(bp->name));
                char args_buf[MAX_LINE_LEN];
                size_t alen = strlen(lp + 1);
                if (alen > 0) alen--;
                if (alen >= sizeof(args_buf)) alen = sizeof(args_buf) - 1;
                memcpy(args_buf, lp + 1, alen); args_buf[alen] = '\0';
                Value arg_vals[MAX_PARAMS];
                int argc_v = 0;
                char *ap = trim(args_buf);
                if (*ap) {
                    int depth = 0; char in_s = 0; char *st = ap;
                    while (1) {
                        if (*ap == '\0' || (*ap == ',' && depth == 0 && !in_s)) {
                            char sv = *ap; *ap = '\0';
                            if (argc_v < MAX_PARAMS) arg_vals[argc_v++] = eval_expr(st, line_no);
                            *ap = sv;
                            if (!sv) break;
                            st = ap + 1;
                        } else if (in_s) {
                            if (*ap == '\\' && ap[1]) ap++;
                            else if (*ap == in_s) in_s = 0;
                        } else if (*ap == '"' || *ap == '\'') {
                            in_s = *ap;
                        } else if (!in_s) {
                            if (*ap == '(' || *ap == '[' || *ap == '{') depth++;
                            else if (*ap == ')' || *ap == ']' || *ap == '}') depth--;
                        }
                        ap++;
                    }
                }
                for (int k = 0; k < bp->param_count; k++) {
                    map_set(&obj, bp->params[k], k < argc_v ? arg_vals[k] : make_nothing());
                }
                return obj;
            }
        }
    }

    if (strncmp(s, "keys of ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        Value ks = make_list();
        if (v.type == VAL_MAP) {
            for (int k = 0; k < v.map->count; k++) list_push(&ks, make_str(v.map->keys[k]));
        }
        return ks;
    }
    if (strncmp(s, "sum of ", 7) == 0) {
        Value v = eval_expr(s + 7, line_no);
        double total = 0.0;
        if (v.type == VAL_LIST) {
            for (int k = 0; k < v.list->count; k++) total += v.list->items[k].num;
        }
        return make_num(total);
    }
    if (strncmp(s, "median of ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            double tmp[256];
            int n = v.list->count < 256 ? v.list->count : 256;
            for (int k = 0; k < n; k++) tmp[k] = v.list->items[k].num;
            for (int a = 0; a < n; a++) for (int b = a + 1; b < n; b++) if (tmp[a] > tmp[b]) { double t = tmp[a]; tmp[a] = tmp[b]; tmp[b] = t; }
            if (n % 2 == 1) return make_num(tmp[n / 2]);
            return make_num((tmp[n / 2 - 1] + tmp[n / 2]) / 2.0);
        }
        return make_num(0);
    }
    if (strncmp(s, "mode of ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            int best_c = 0; Value best_v = v.list->items[0];
            for (int a = 0; a < v.list->count; a++) {
                int cnt = 0;
                for (int b = 0; b < v.list->count; b++) if (values_equal(&v.list->items[a], &v.list->items[b])) cnt++;
                if (cnt > best_c) { best_c = cnt; best_v = v.list->items[a]; }
            }
            return best_v;
        }
        return make_nothing();
    }
    if (strncmp(s, "std dev of ", 11) == 0) {
        Value v = eval_expr(s + 11, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            double sum = 0.0;
            for (int k = 0; k < v.list->count; k++) sum += v.list->items[k].num;
            double mean = sum / v.list->count;
            double var = 0.0;
            for (int k = 0; k < v.list->count; k++) { double d = v.list->items[k].num - mean; var += d * d; }
            return make_num(sqrt(var / v.list->count));
        }
        return make_num(0);
    }
    /* Linear Regression: predict linear xs ys at x_val */
    if (strncmp(s, "predict linear ", 15) == 0) {
        char *at_kw = strstr(s + 15, " at ");
        if (at_kw) {
            *at_kw = '\0';
            double target_x = eval_expr(at_kw + 4, line_no).num;
            char *p = trim(s + 15);
            char *sp = strchr(p, ' ');
            if (sp) {
                *sp = '\0';
                Value xs = eval_expr(p, line_no);
                Value ys = eval_expr(sp + 1, line_no);
                if (xs.type == VAL_LIST && ys.type == VAL_LIST && xs.list->count > 0 && xs.list->count == ys.list->count) {
                    int n = xs.list->count;
                    double sx = 0, sy = 0, sxy = 0, sx2 = 0;
                    for (int k = 0; k < n; k++) {
                        double x = xs.list->items[k].num, y = ys.list->items[k].num;
                        sx += x; sy += y; sxy += x * y; sx2 += x * x;
                    }
                    double denom = n * sx2 - sx * sx;
                    double slope = (fabs(denom) > 1e-12) ? ((n * sxy - sx * sy) / denom) : 0.0;
                    double intercept = (sy - slope * sx) / n;
                    return make_num(slope * target_x + intercept);
                }
            }
        }
        return make_num(0);
    }
    /* Embedded DB read: db all "users.db" */
    if (strncmp(s, "db all ", 7) == 0) {
        Value p = eval_expr(s + 7, line_no);
        if (!require_read_permission(line_no, "db all", p.str)) return make_list();
        return db_load_all(p.str);
    }
    /* Embedded DB query: db find "users.db" where field equals val */
    if (strncmp(s, "db find ", 8) == 0) {
        char *wh = strstr(s + 8, " where ");
        if (wh) {
            *wh = '\0';
            Value pathv = eval_expr(s + 8, line_no);
            if (!require_read_permission(line_no, "db find", pathv.str)) return make_list();
            char *eq = strstr(wh + 7, " equals ");
            if (eq) {
                *eq = '\0';
                char *field = trim(wh + 7);
                Value target = eval_expr(eq + 8, line_no);
                Value all = db_load_all(pathv.str);
                Value out = make_list();
                for (int k = 0; k < all.list->count; k++) {
                    Value *fv = map_get(&all.list->items[k], field);
                    if (fv && values_equal(fv, &target)) list_push(&out, all.list->items[k]);
                }
                return out;
            }
        }
        return make_list();
    }

    if (strncmp(s, "average of ", 11) == 0) {
        Value v = eval_expr(s + 11, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            double total = 0.0;
            for (int k = 0; k < v.list->count; k++) total += v.list->items[k].num;
            return make_num(total / v.list->count);
        }
        return make_num(0);
    }
    if (strncmp(s, "min of ", 7) == 0) {
        Value v = eval_expr(s + 7, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            double m = v.list->items[0].num;
            for (int k = 1; k < v.list->count; k++) if (v.list->items[k].num < m) m = v.list->items[k].num;
            return make_num(m);
        }
        return make_nothing();
    }
    if (strncmp(s, "max of ", 7) == 0) {
        Value v = eval_expr(s + 7, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) {
            double m = v.list->items[0].num;
            for (int k = 1; k < v.list->count; k++) if (v.list->items[k].num > m) m = v.list->items[k].num;
            return make_num(m);
        }
        return make_nothing();
    }
    if (strncmp(s, "sort ", 5) == 0) {
        Value v = eval_expr(s + 5, line_no);
        Value res = make_list();
        if (v.type == VAL_LIST) {
            for (int k = 0; k < v.list->count; k++) list_push(&res, v.list->items[k]);
            for (int a = 0; a < res.list->count; a++) {
                for (int b = a + 1; b < res.list->count; b++) {
                    bool swap = false;
                    if (res.list->items[a].type == VAL_STR && res.list->items[b].type == VAL_STR)
                        swap = strcmp(res.list->items[a].str, res.list->items[b].str) > 0;
                    else
                        swap = res.list->items[a].num > res.list->items[b].num;
                    if (swap) {
                        Value tmp = res.list->items[a];
                        res.list->items[a] = res.list->items[b];
                        res.list->items[b] = tmp;
                    }
                }
            }
        }
        return res;
    }
    if (strncmp(s, "reverse ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        if (v.type == VAL_LIST) {
            Value res = make_list();
            for (int k = v.list->count - 1; k >= 0; k--) list_push(&res, v.list->items[k]);
            return res;
        }
        if (v.type == VAL_STR) {
            char rev[MAX_STR];
            size_t rl = strlen(v.str);
            for (size_t k = 0; k < rl; k++) rev[k] = v.str[rl - 1 - k];
            rev[rl] = '\0';
            return make_str(rev);
        }
        return v;
    }
    if (strncmp(s, "secure token ", 13) == 0) {
        int tlen = (int)eval_expr(s + 13, line_no).num;
        char tok[513];
        if (!secure_token_hex(tlen, tok, sizeof(tok))) {
            error_coach(line_no, "OS cryptographic entropy unavailable.", "Cannot generate a secure token without OS randomness.");
            return make_nothing();
        }
        return make_str(tok);
    }
    if (strncmp(s, "hash password ", 14) == 0) {
        Value v = eval_expr(s + 14, line_no);
        char pw[MAX_STR], salt[33], dk[65], out[256];
        value_to_str(&v, pw, sizeof(pw));
        if (!secure_token_hex(32, salt, sizeof(salt))) {
            error_coach(line_no, "OS cryptographic entropy unavailable.", "Cannot salt password without OS randomness.");
            return make_nothing();
        }
        pbkdf2_hmac_sha256_hex(pw, salt, 100000, dk);
        snprintf(out, sizeof(out), "pbkdf2$100000$%s$%s", salt, dk);
        return make_str(out);
    }
    if (strncmp(s, "verify password ", 16) == 0) {
        char *ag = strstr(s + 16, " against ");
        if (ag) {
            *ag = '\0';
            Value pwv = eval_expr(s + 16, line_no);
            Value hv = eval_expr(ag + 9, line_no);
            char pw[MAX_STR], stored[MAX_STR];
            value_to_str(&pwv, pw, sizeof(pw));
            value_to_str(&hv, stored, sizeof(stored));
            if (strncmp(stored, "pbkdf2$", 7) != 0) return make_bool(false);
            char *p1 = strchr(stored + 7, '$');
            char *p2 = p1 ? strchr(p1 + 1, '$') : NULL;
            if (!p1 || !p2) return make_bool(false);
            *p1 = '\0'; *p2 = '\0';
            int iters = atoi(stored + 7);
            const char *salt = p1 + 1;
            const char *expected = p2 + 1;
            if (iters < 1000 || iters > 1000000 || !salt[0] || strlen(expected) != 64) return make_bool(false);
            char computed[65];
            pbkdf2_hmac_sha256_hex(pw, salt, iters, computed);
            return make_bool(const_time_eq(computed, expected));
        }
    }
    if (strncmp(s, "sha256 ", 7) == 0) {
        Value v = eval_expr(s + 7, line_no);
        char inp[MAX_STR], hex[65];
        value_to_str(&v, inp, sizeof(inp));
        sha256_hex(inp, hex);
        return make_str(hex);
    }
    if (strncmp(s, "escape html ", 12) == 0) {
        Value v = eval_expr(s + 12, line_no);
        char esc[MAX_STR];
        html_escape(v.str, esc, sizeof(esc));
        return make_str(esc);
    }
    if (strncmp(s, "env ", 4) == 0) {
        Value v = eval_expr(s + 4, line_no);
        if (!require_env_permission(line_no, v.str)) return make_nothing();
        const char *ev = getenv(v.str);
        return ev ? make_str(ev) : make_nothing();
    }

    if (strncmp(s, "upper ", 6) == 0) {
        Value v = eval_expr(s + 6, line_no);
        char out[MAX_STR];
        strncpy(out, v.str, sizeof(out) - 1); out[sizeof(out) - 1] = '\0';
        for (size_t k = 0; out[k]; k++) out[k] = (char)toupper((unsigned char)out[k]);
        return make_str(out);
    }
    if (strncmp(s, "lower ", 6) == 0) {
        Value v = eval_expr(s + 6, line_no);
        char out[MAX_STR];
        strncpy(out, v.str, sizeof(out) - 1); out[sizeof(out) - 1] = '\0';
        for (size_t k = 0; out[k]; k++) out[k] = (char)tolower((unsigned char)out[k]);
        return make_str(out);
    }
    if (strncmp(s, "trim ", 5) == 0) {
        Value v = eval_expr(s + 5, line_no);
        char out[MAX_STR];
        strncpy(out, v.str, sizeof(out) - 1); out[sizeof(out) - 1] = '\0';
        return make_str(trim(out));
    }
    if (strncmp(s, "round ", 6) == 0) {
        return make_num(round(eval_expr(s + 6, line_no).num));
    }
    if (strncmp(s, "abs ", 4) == 0) {
        return make_num(fabs(eval_expr(s + 4, line_no).num));
    }
    if (strncmp(s, "sqrt ", 5) == 0) {
        double v = eval_expr(s + 5, line_no).num;
        if (v < 0.0) { error_coach(line_no, "Cannot take square root of a negative number.", "Use `abs` first or check `if n is at least 0:`."); return make_nothing(); }
        return make_num(sqrt(v));
    }
    if (strncmp(s, "floor ", 6) == 0) {
        return make_num(floor(eval_expr(s + 6, line_no).num));
    }
    if (strncmp(s, "ceil ", 5) == 0) {
        return make_num(ceil(eval_expr(s + 5, line_no).num));
    }
    if (strcmp(s, "pi") == 0) {
        return make_num(3.141592653589793);
    }
    /* Casting: as number, as text, as bool */
    if (strncmp(s, "as number ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        if (v.type == VAL_NUM) return v;
        if (v.type == VAL_BOOL) return make_num(v.b ? 1.0 : 0.0);
        if (v.type == VAL_STR) return make_num(strtod(v.str, NULL));
        return make_num(0);
    }
    if (strncmp(s, "as text ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        char out[MAX_STR];
        value_to_str(&v, out, sizeof(out));
        return make_str(out);
    }
    if (strncmp(s, "as bool ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        return make_bool(value_truthy(&v));
    }
    /* Range: range 1 to 5 */
    if (strncmp(s, "range ", 6) == 0) {
        char *to = strstr(s + 6, " to ");
        if (to) {
            *to = '\0';
            long long lo = (long long)eval_expr(s + 6, line_no).num;
            long long hi = (long long)eval_expr(to + 4, line_no).num;
            long long span = (hi >= lo) ? (hi - lo + 1) : (lo - hi + 1);
            if (span > MAX_RANGE_ITEMS) {
                error_coach(line_no, "Range size exceeds safety limit (100,000 items).", "Use a smaller range or a while loop.");
                return make_list();
            }
            Value res = make_list();
            if (lo <= hi) {
                for (int k = lo; k <= hi; k++) list_push(&res, make_num((double)k));
            } else {
                for (int k = lo; k >= hi; k--) list_push(&res, make_num((double)k));
            }
            return res;
        }
    }
    /* Sets (unique list): unique [1, 2, 2, 3] */
    if (strncmp(s, "unique ", 7) == 0) {
        Value v = eval_expr(s + 7, line_no);
        Value res = make_list();
        if (v.type == VAL_LIST) {
            for (int k = 0; k < v.list->count; k++) {
                bool seen = false;
                for (int j = 0; j < res.list->count; j++) {
                    if (values_equal(&res.list->items[j], &v.list->items[k])) { seen = true; break; }
                }
                if (!seen) list_push(&res, v.list->items[k]);
            }
        }
        return res;
    }
    /* Dates: today, now, current year */
    if (strcmp(s, "today") == 0) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d", tm);
        return make_str(buf);
    }
    if (strcmp(s, "now") == 0) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        char buf[32];
        strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", tm);
        return make_str(buf);
    }
    if (strcmp(s, "current year") == 0) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        return make_num((double)(tm->tm_year + 1900));
    }
    /* JSON: to json x, from json text */
    if (strncmp(s, "to json ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        char out[MAX_STR];
        value_to_json(&v, out, sizeof(out));
        return make_str(out);
    }
    if (strncmp(s, "from json ", 10) == 0) {
        Value v = eval_expr(s + 10, line_no);
        const char *p = v.str;
        return parse_json_val(&p);
    }
    if (strncmp(s, "random ", 7) == 0) {
        char *to = strstr(s + 7, " to ");
        if (to) {
            *to = '\0';
            int lo = (int)eval_expr(s + 7, line_no).num;
            int hi = (int)eval_expr(to + 4, line_no).num;
            if (hi < lo) { int t = lo; lo = hi; hi = t; }
            return make_num((double)(lo + (rand() % (hi - lo + 1))));
        }
    }
    if (strncmp(s, "split ", 6) == 0) {
        char *by = strstr(s + 6, " by ");
        if (by) {
            *by = '\0';
            Value txt = eval_expr(s + 6, line_no);
            Value sep = eval_expr(by + 4, line_no);
            Value res = make_list();
            if (sep.str[0]) {
                char *p = txt.str;
                size_t slen_sep = strlen(sep.str);
                char *hit;
                while ((hit = strstr(p, sep.str)) != NULL) {
                    char part[MAX_STR];
                    size_t plen = (size_t)(hit - p);
                    if (plen >= sizeof(part)) plen = sizeof(part) - 1;
                    memcpy(part, p, plen); part[plen] = '\0';
                    list_push(&res, make_str(part));
                    p = hit + slen_sep;
                }
                list_push(&res, make_str(p));
            }
            return res;
        }
    }
    if (strncmp(s, "join ", 5) == 0) {
        char *with = strstr(s + 5, " with ");
        if (with) {
            *with = '\0';
            Value lst = eval_expr(s + 5, line_no);
            Value sep = eval_expr(with + 6, line_no);
            char out[MAX_STR] = "";
            size_t pos = 0;
            if (lst.type == VAL_LIST) {
                for (int k = 0; k < lst.list->count && pos < sizeof(out) - 2; k++) {
                    char item_s[256];
                    value_to_str(&lst.list->items[k], item_s, sizeof(item_s));
                    if (k > 0) safe_appendf(out, sizeof(out), &pos, "%s", sep.str);
                    safe_appendf(out, sizeof(out), &pos, "%s", item_s);
                }
            }
            return make_str(out);
        }
    }
    if (strncmp(s, "file exists ", 12) == 0) {
        Value p = eval_expr(s + 12, line_no);
        if (!require_read_permission(line_no, "file exists", p.str)) return make_bool(false);
        FILE *f = fopen(p.str, "r");
        if (f) { fclose(f); return make_bool(true); }
        return make_bool(false);
    }
    if (strncmp(s, "read ", 5) == 0) {
        Value p = eval_expr(s + 5, line_no);
        if (!require_read_permission(line_no, "read", p.str)) return make_nothing();
        FILE *f = fopen(p.str, "r");
        if (!f) {
            char msg[200];
            snprintf(msg, sizeof(msg), "Could not read file \"%.150s\".", p.str);
            error_coach(line_no, msg, "Check the filename or create it first with: save \"...\" to \"file.txt\"");
            return make_nothing();
        }
        char content[MAX_STR];
        size_t n = fread(content, 1, sizeof(content) - 1, f);
        content[n] = '\0';
        fclose(f);
        return make_str(content);
    }
    if (strncmp(s, "first of ", 9) == 0) {
        Value v = eval_expr(s + 9, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) return v.list->items[0];
        return make_nothing();
    }
    if (strncmp(s, "last of ", 8) == 0) {
        Value v = eval_expr(s + 8, line_no);
        if (v.type == VAL_LIST && v.list->count > 0) return v.list->items[v.list->count - 1];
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
            int depth = 0;
            char in_str = 0;
            char *start = p;
            while (1) {
                if (!*p || (*p == ',' && depth == 0 && !in_str)) {
                    char saved = *p;
                    *p = '\0';
                    char *elem = trim(start);
                    if (elem[0]) list_push(&list, eval_expr(elem, line_no));
                    *p = saved;
                    if (!saved) break;
                    start = p + 1;
                } else if (in_str) {
                    if (*p == '\\' && p[1]) p++;
                    else if (*p == in_str) in_str = 0;
                } else if (*p == '"' || *p == '\'') {
                    in_str = *p;
                } else {
                    if (*p == '[' || *p == '{' || *p == '(') depth++;
                    else if (*p == ']' || *p == '}' || *p == ')') depth--;
                }
                p++;
            }
        }
        return list;
    }

    /* Map literal: { name: "Sangit", score: 100 } */
    if (s[0] == '{' && s[slen - 1] == '}') {
        Value m = make_map();
        char inner[MAX_LINE_LEN];
        strncpy(inner, s + 1, slen - 2);
        inner[slen - 2] = '\0';
        char *p = trim(inner);
        if (*p) {
            int depth = 0;
            char in_str = 0;
            char *start = p;
            while (1) {
                if (*p == '\0' || (*p == ',' && depth == 0 && !in_str)) {
                    char saved = *p;
                    *p = '\0';
                    char *pair = trim(start);
                    char *col = strchr(pair, ':');
                    if (col) {
                        *col = '\0';
                        char *k = trim(pair);
                        if ((k[0] == '"' && k[strlen(k) - 1] == '"') || (k[0] == '\'' && k[strlen(k) - 1] == '\'')) {
                            k[strlen(k) - 1] = '\0';
                            k++;
                        }
                        map_set(&m, k, eval_expr(col + 1, line_no));
                    }
                    *p = saved;
                    if (!saved) break;
                    start = p + 1;
                } else if (in_str) {
                    if (*p == '\\' && p[1]) p++;
                    else if (*p == in_str) in_str = 0;
                } else if (*p == '"' || *p == '\'') {
                    in_str = *p;
                } else {
                    if (*p == '[' || *p == '{' || *p == '(') depth++;
                    else if (*p == ']' || *p == '}' || *p == ')') depth--;
                }
                p++;
            }
        }
        return m;
    }

    /* Indexing: list[0], list[-1], map["key"] */
    if (s[slen - 1] == ']') {
        char *lb = strrchr(s, '[');
        if (lb && lb > s) {
            char base_s[256], idx_s[256];
            size_t blen = (size_t)(lb - s);
            if (blen < sizeof(base_s)) {
                memcpy(base_s, s, blen); base_s[blen] = '\0';
                strncpy(idx_s, lb + 1, sizeof(idx_s) - 1);
                idx_s[sizeof(idx_s) - 1] = '\0';
                idx_s[strlen(idx_s) - 1] = '\0';
                Value base = eval_expr(base_s, line_no);
                char *dots = strstr(idx_s, "..");
                if (dots) {
                    *dots = '\0';
                    int st = (int)eval_expr(idx_s, line_no).num;
                    int en = (int)eval_expr(dots + 2, line_no).num;
                    if (base.type == VAL_LIST) {
                        if (st < 0) st = base.list->count + st;
                        if (en < 0) en = base.list->count + en;
                        if (st < 0) st = 0;
                        if (en > base.list->count) en = base.list->count;
                        Value sl = make_list();
                        for (int k = st; k < en; k++) list_push(&sl, base.list->items[k]);
                        return sl;
                    }
                    if (base.type == VAL_STR) {
                        int tl = (int)strlen(base.str);
                        if (st < 0) st = tl + st;
                        if (en < 0) en = tl + en;
                        if (st < 0) st = 0;
                        if (en > tl) en = tl;
                        char sub[MAX_STR];
                        int n = (en > st) ? (en - st) : 0;
                        memcpy(sub, base.str + st, (size_t)n);
                        sub[n] = '\0';
                        return make_str(sub);
                    }
                    return make_nothing();
                }
                Value iv = eval_expr(idx_s, line_no);
                if (base.type == VAL_LIST) {
                    int k = (int)iv.num;
                    if (k < 0) k = base.list->count + k;
                    if (k >= 0 && k < base.list->count) return base.list->items[k];
                    error_coach(line_no, "List index out of range.", "Check `length of list` before indexing.");
                    return make_nothing();
                }
                if (base.type == VAL_MAP) {
                    Value *hit = map_get(&base, iv.str);
                    return hit ? *hit : make_nothing();
                }
                if (base.type == VAL_STR) {
                    int k = (int)iv.num;
                    int sl = (int)strlen(base.str);
                    if (k < 0) k = sl + k;
                    if (k >= 0 && k < sl) { char ch[2] = { base.str[k], '\0' }; return make_str(ch); }
                    return make_nothing();
                }
            }
        }
    }

    /* Blueprint method call: obj.method(args) */
    if (s[slen - 1] == ')') {
        char *lp = strchr(s, '(');
        char *dot = lp ? (char *)memchr(s, '.', (size_t)(lp - s)) : NULL;
        if (dot && dot > s && dot < lp) {
            char oname[64], mname[64];
            size_t olen = (size_t)(dot - s);
            size_t mlen = (size_t)(lp - (dot + 1));
            if (olen < sizeof(oname) && mlen < sizeof(mname)) {
                memcpy(oname, s, olen); oname[olen] = '\0';
                memcpy(mname, dot + 1, mlen); mname[mlen] = '\0';
                Var *ov = find_var(trim(oname));
                if (ov && ov->val.type == VAL_MAP) {
                    Value *tp = map_get(&ov->val, "__type__");
                    Blueprint *bp = (tp && tp->type == VAL_STR) ? find_blueprint(tp->str) : NULL;
                    Func *fn = find_bp_method(bp, trim(mname));
                    if (fn) {
                        char args_buf[MAX_LINE_LEN];
                        size_t alen = strlen(lp + 1);
                        if (alen > 0) alen--;
                        if (alen >= sizeof(args_buf)) alen = sizeof(args_buf) - 1;
                        memcpy(args_buf, lp + 1, alen); args_buf[alen] = '\0';
                        Value arg_vals[MAX_PARAMS];
                        int argc_v = 0;
                        char *ap = trim(args_buf);
                        if (*ap) {
                            int depth = 0; char in_s = 0; char *st = ap;
                            while (1) {
                                if (*ap == '\0' || (*ap == ',' && depth == 0 && !in_s)) {
                                    char sv = *ap; *ap = '\0';
                                    if (argc_v < MAX_PARAMS) arg_vals[argc_v++] = eval_expr(st, line_no);
                                    *ap = sv;
                                    if (!sv) break;
                                    st = ap + 1;
                                } else if (in_s) {
                                    if (*ap == '\\' && ap[1]) ap++;
                                    else if (*ap == in_s) in_s = 0;
                                } else if (*ap == '"' || *ap == '\'') {
                                    in_s = *ap;
                                } else if (!in_s) {
                                    if (*ap == '(' || *ap == '[' || *ap == '{') depth++;
                                    else if (*ap == ')' || *ap == ']' || *ap == '}') depth--;
                                }
                                ap++;
                            }
                        }
                        if (g_frame_top + 1 >= MAX_FRAMES) {
                            error_coach(line_no, "Maximum call depth exceeded.", "Check for infinite recursion in your blueprint method.");
                            return make_nothing();
                        }
                        if (g_frame_top + 1 < MAX_FRAMES) {
                            g_frame_top++;
                            g_frames[g_frame_top].count = 0;
                            set_var("my", ov->val, false, line_no);
                            for (int k = 0; k < fn->param_count; k++) {
                                if (k < argc_v) set_var(fn->params[k], arg_vals[k], false, line_no);
                                else if (fn->has_default[k]) set_var(fn->params[k], eval_expr(fn->defaults[k], line_no), false, line_no);
                                else set_var(fn->params[k], make_nothing(), false, line_no);
                            }
                            bool prev_ret = g_returning;
                            Value prev_val = g_return_val;
                            g_returning = false;
                            g_return_val = make_nothing();
                            exec_block(fn->body_start, fn->body_end);
                            Var *myv = find_var("my");
                            if (myv && myv->val.type == VAL_MAP) ov->val = myv->val;
                            Value res = g_return_val;
                            g_returning = prev_ret;
                            g_return_val = prev_val;
                            g_frame_top--;
                            return res;
                        }
                    }
                }
            }
        }
    }

    /* Dot property access: user.name, creators[0].name, a.b.c */
    {
        char *dot = strrchr(s, '.');
        if (dot && dot > s && !isdigit((unsigned char)s[0]) && !strchr(s, ' ') && !strchr(s, '(')) {
            char base_s[256];
            size_t blen = (size_t)(dot - s);
            if (blen < sizeof(base_s)) {
                memcpy(base_s, s, blen); base_s[blen] = '\0';
                Value base = eval_expr(base_s, line_no);
                if (base.type == VAL_MAP) {
                    Value *hit = map_get(&base, dot + 1);
                    return hit ? *hit : make_nothing();
                }
            }
        }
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
    const char *sug_v = suggest_var(s);
    if (sug_v) {
        snprintf(hint, sizeof(hint), "Did you mean \"%s\"? (Or create it with: set %s = ...)", sug_v, s);
    } else {
        snprintf(hint, sizeof(hint), "Create it first with: set %s = ...", s);
    }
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
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == in_str) in_str = 0;
        } else if (*p == '"' || *p == '\'') {
            in_str = *p;
        } else {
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

static char *find_colon_outside_str(char *s) {
    char in_str = 0;
    for (char *p = s; *p; p++) {
        if (in_str) {
            if (*p == '\\' && p[1]) { p++; continue; }
            if (*p == in_str) in_str = 0;
        } else if (*p == '"' || *p == '\'') {
            in_str = *p;
        } else if (*p == ':') {
            return p;
        }
    }
    return NULL;
}

static void exec_inline_stmt(const char *stmt, int line_no) {
    (void)line_no;
    char buf[MAX_LINE_LEN];
    strncpy(buf, stmt, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    if (g_line_count < MAX_LINES) {
        char *saved = g_lines[g_line_count];
        g_lines[g_line_count] = buf;
        int idx = g_line_count++;
        exec_block(idx, idx + 1);
        g_line_count--;
        g_lines[g_line_count] = saved;
    }
}


static void say_http_send(say_sock_t cfd, int status, const char *status_text, const char *ctype, const char *body) {
    char hdr[1024];
    size_t blen = body ? strlen(body) : 0;
    int hlen = snprintf(hdr, sizeof(hdr),
        "HTTP/1.1 %d %s\r\n"
        "Content-Type: %s\r\n"
        "Content-Length: %zu\r\n"
        "X-Content-Type-Options: nosniff\r\n"
        "X-Frame-Options: DENY\r\n"
        "Content-Security-Policy: default-src 'self'\r\n"
        "Referrer-Policy: no-referrer\r\n"
        "Connection: close\r\n\r\n",
        status, status_text, ctype, blen);
    if (hlen > 0) (void)send(cfd, hdr, (size_t)hlen, 0);
    if (blen > 0) (void)send(cfd, body, blen, 0);
}

static void say_http_serve(int port, int max_reqs, int line_no) {
    if (port < 1 || port > 65535) {
        error_coach(line_no, "Port must be between 1 and 65535.", "Example: serve on port 8080");
        return;
    }
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        error_coach(line_no, "Could not initialize Windows networking (Winsock).", "Check system network permissions.");
        return;
    }
#endif
    say_sock_t sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd == SAY_INVALID_SOCK) {
        error_coach(line_no, "Could not create server socket.", "Check system socket limits.");
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }
    int opt = 1;
    (void)setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, (const char *)&opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
#ifndef INADDR_LOOPBACK
#define INADDR_LOOPBACK 0x7f000001U
#endif
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(sfd, 16) != 0) {
        char msg[160];
        snprintf(msg, sizeof(msg), "Could not bind HTTP server on 127.0.0.1:%d.", port);
        error_coach(line_no, msg, "Port may already be in use. Try another port like 8081.");
        SAY_CLOSE_SOCK(sfd);
#ifdef _WIN32
        WSACleanup();
#endif
        return;
    }

    printf("Say 0.6.0 HTTP Server listening on http://127.0.0.1:%d\n", port);
    fflush(stdout);

    int served = 0;
    while (max_reqs <= 0 || served < max_reqs) {
        say_sock_t cfd = accept(sfd, NULL, NULL);
        if (cfd == SAY_INVALID_SOCK) break;

#ifdef _WIN32
        DWORD tv = 5000;
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof(tv));
#else
        struct timeval tv;
        tv.tv_sec = 5; tv.tv_usec = 0;
        (void)setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif

        char req[MAX_HTTP_REQ + 1];
        int n = (int)recv(cfd, req, MAX_HTTP_REQ, 0);
        if (n <= 0) {
            SAY_CLOSE_SOCK(cfd);
            continue;
        }
        if (n >= MAX_HTTP_REQ) {
            say_http_send(cfd, 413, "Payload Too Large", "application/json; charset=utf-8", "{\"error\":\"Payload Too Large\"}");
            SAY_CLOSE_SOCK(cfd);
            served++;
            continue;
        }
        req[n] = '\0';

        char method[8] = "", raw_path[256] = "";
        if (sscanf(req, "%7s %255s", method, raw_path) != 2) {
            say_http_send(cfd, 400, "Bad Request", "application/json; charset=utf-8", "{\"error\":\"Bad Request\"}");
            SAY_CLOSE_SOCK(cfd);
            served++;
            continue;
        }
        char *qmark = strchr(raw_path, '?');
        if (qmark) *qmark = '\0';

        const char *body_ptr = strstr(req, "\r\n\r\n");
        const char *req_body = body_ptr ? (body_ptr + 4) : "";

        HttpRoute *matched = NULL;
        for (int r = 0; r < g_route_count; r++) {
            if (strcmp(g_routes[r].method, method) == 0 && strcmp(g_routes[r].path, raw_path) == 0) {
                matched = &g_routes[r];
                break;
            }
        }

        if (!matched) {
            say_http_send(cfd, 404, "Not Found", "application/json; charset=utf-8", "{\"error\":\"Not Found\"}");
            SAY_CLOSE_SOCK(cfd);
            served++;
            continue;
        }

        if (g_frame_top + 1 < MAX_FRAMES) {
            g_frame_top++;
            g_frames[g_frame_top].count = 0;
            set_var("request_method", make_str(method), true, line_no);
            set_var("request_path", make_str(raw_path), true, line_no);
            set_var("request_body", make_str(req_body), true, line_no);
            bool saved_ret = g_returning;
            Value saved_rval = g_return_val;
            g_returning = false;
            g_had_error = false;
            g_return_val = make_nothing();

            exec_block(matched->body_start, matched->body_end);

            char resp_body[MAX_STR];
            value_to_str(&g_return_val, resp_body, sizeof(resp_body));
            bool failed = g_had_error;
            g_had_error = false;
            g_returning = saved_ret;
            g_return_val = saved_rval;
            g_frame_top--;

            if (failed) {
                say_http_send(cfd, 500, "Internal Server Error", "application/json; charset=utf-8", "{\"error\":\"Internal Server Error\"}");
            } else {
                const char *ctype = "text/plain; charset=utf-8";
                char *trimmed = resp_body;
                while (*trimmed && isspace((unsigned char)*trimmed)) trimmed++;
                if (*trimmed == '{' || *trimmed == '[') ctype = "application/json; charset=utf-8";
                else if (*trimmed == '<') ctype = "text/html; charset=utf-8";
                say_http_send(cfd, 200, "OK", ctype, resp_body);
            }
        } else {
            say_http_send(cfd, 500, "Internal Server Error", "application/json; charset=utf-8", "{\"error\":\"Server Busy\"}");
        }

        SAY_CLOSE_SOCK(cfd);
        served++;
        if (g_gc_count >= g_gc_threshold && g_expr_depth == 0) gc_collect();
    }

    SAY_CLOSE_SOCK(sfd);
#ifdef _WIN32
    WSACleanup();
#endif
}

static void exec_block(int start, int end) {
    int i = start;
    while (i < end && !g_had_error && !g_step_quit && !g_break && !g_continue && !g_returning) {
        if (g_gc_count >= g_gc_threshold && g_expr_depth == 0) gc_collect();
        if (g_safe_mode && ++g_safe_steps > MAX_SAFE_STEPS) {
            error_coach(i + 1, "Execution step limit reached in --safe mode.", "Check for infinite loops.");
            return;
        }
        int line_no = i + 1;
        char copy[MAX_LINE_LEN];
        strncpy(copy, g_lines[i], sizeof(copy) - 1);
        copy[sizeof(copy) - 1] = '\0';
        strip_comment(copy);
        int indent = count_indent(copy);
        char *s = trim(copy);
        if (!s[0]) { i++; continue; }

        if (g_step_mode && g_try_depth == 0) {
            const char *sf = g_line_files[i] ? g_line_files[i] : "<script>";
            int sln = g_line_nums[i] > 0 ? g_line_nums[i] : line_no;
            printf("\n[step %s:%d] %s\n", sf, sln, s);
            if (g_frames[g_frame_top].count > 0) {
                printf("  vars:");
                for (int vi = 0; vi < g_frames[g_frame_top].count; vi++) {
                    if (strcmp(g_frames[g_frame_top].vars[vi].name, "args") == 0) continue;
                    char vbuf[128];
                    value_to_str(&g_frames[g_frame_top].vars[vi].val, vbuf, sizeof(vbuf));
                    printf(" %s=%s", g_frames[g_frame_top].vars[vi].name, vbuf);
                }
                printf("\n");
            }
            printf("  (Enter=next, c=continue, q=quit) > ");
            fflush(stdout);
            char scmd[64] = {0};
            if (!fgets(scmd, sizeof(scmd), stdin)) { g_step_quit = true; return; }
            char *st = trim(scmd);
            if (strcmp(st, "q") == 0 || strcmp(st, "quit") == 0) { g_step_quit = true; return; }
            if (strcmp(st, "c") == 0 || strcmp(st, "continue") == 0) g_step_mode = false;
        }

        if (strcmp(s, "do nothing") == 0 || strcmp(s, "pass") == 0) { i++; continue; }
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
            char *dot = strchr(vname, '.');
            if (dot && dot > vname) {
                *dot = '\0';
                Var *mv = find_var(vname);
                if (mv && mv->val.type == VAL_MAP) {
                    map_set(&mv->val, dot + 1, eval_expr(vexpr, line_no));
                    i++; continue;
                }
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
            if (g_had_error) return;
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
            if (list_var && list_var->is_const) {
                error_coach(line_no, "Cannot modify a locked list (tuple) created with \"keep\".", "Use \"set\" instead of \"keep\" if you want to add items.");
                return;
            }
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
            if (list_var && list_var->is_const) {
                error_coach(line_no, "Cannot modify a locked list (tuple) created with \"keep\".", "Use \"set\" instead of \"keep\" if you want to remove items.");
                return;
            }
            if (!list_var || list_var->val.type != VAL_LIST) {
                error_coach(line_no, "Target of \"remove\" must be a list.", "Create a list first with: set items = []");
                return;
            }
            int found = -1;
            for (int k = 0; k < list_var->val.list->count; k++) {
                if (values_equal(&list_var->val.list->items[k], &target)) { found = k; break; }
            }
            if (found >= 0) {
                for (int k = found; k < list_var->val.list->count - 1; k++) {
                    list_var->val.list->items[k] = list_var->val.list->items[k + 1];
                }
                list_var->val.list->count--;
            }
            i++; continue;
        }

        if (strcmp(s, "clear") == 0) {
            printf("\033[2J\033[H");
            fflush(stdout);
            i++; continue;
        }

        /* fail "message" (custom error) */
        if (strncmp(s, "fail ", 5) == 0) {
            Value v = eval_expr(s + 5, line_no);
            char msg[200];
            value_to_str(&v, msg, sizeof(msg));
            error_coach(line_no, msg, "Caught cleanly if wrapped inside a `try:` block.");
            return;
        }

        /* make folder "path" & delete file "path" */
        if (strncmp(s, "make folder ", 12) == 0) {
            Value v = eval_expr(s + 12, line_no);
            if (!require_write_permission(line_no, "make folder", v.str)) return;
            SAY_MKDIR(v.str);
            i++; continue;
        }
        if (strncmp(s, "delete file ", 12) == 0) {
            Value v = eval_expr(s + 12, line_no);
            if (!require_write_permission(line_no, "delete file", v.str)) return;
            remove(v.str);
            i++; continue;
        }

        /* Embedded DB insert: db insert <map> into "file.db" */
        if (strncmp(s, "db insert ", 10) == 0) {
            char *into = strstr(s + 10, " into ");
            if (!into) { error_coach(line_no, "Missing \"into\" in db insert.", "Write: db insert { name: \"A\" } into \"users.db\""); return; }
            *into = '\0';
            Value rec = eval_expr(s + 10, line_no);
            Value pathv = eval_expr(into + 6, line_no);
            if (!require_write_permission(line_no, "db insert", pathv.str)) return;
            char jbuf[MAX_STR];
            value_to_json(&rec, jbuf, sizeof(jbuf));
            FILE *f = fopen(pathv.str, "a");
            if (f) { fprintf(f, "%s\n", jbuf); fclose(f); }
            i++; continue;
        }
        /* Embedded DB delete: db delete "file.db" where field equals val */
        if (strncmp(s, "db delete ", 10) == 0) {
            char *wh = strstr(s + 10, " where ");
            if (wh) {
                *wh = '\0';
                Value pathv = eval_expr(s + 10, line_no);
                if (!require_write_permission(line_no, "db delete", pathv.str)) return;
                char *eq = strstr(wh + 7, " equals ");
                if (eq) {
                    *eq = '\0';
                    char *field = trim(wh + 7);
                    Value target = eval_expr(eq + 8, line_no);
                    Value all = db_load_all(pathv.str);
                    FILE *f = fopen(pathv.str, "w");
                    if (f) {
                        for (int k = 0; k < all.list->count; k++) {
                            Value *fv = map_get(&all.list->items[k], field);
                            if (!fv || !values_equal(fv, &target)) {
                                char jbuf[MAX_STR];
                                value_to_json(&all.list->items[k], jbuf, sizeof(jbuf));
                                fprintf(f, "%s\n", jbuf);
                            }
                        }
                        fclose(f);
                    }
                }
            }
            i++; continue;
        }

        /* Turtle Graphics: turtle start | forward N | right N | left N | color "..." | save "art.svg" */
        if (strcmp(s, "turtle start") == 0) { turtle_reset(); i++; continue; }
        if (strncmp(s, "turtle forward ", 15) == 0) { turtle_forward(eval_expr(s + 15, line_no).num); i++; continue; }
        if (strncmp(s, "turtle right ", 13) == 0) { g_tangle += eval_expr(s + 13, line_no).num; i++; continue; }
        if (strncmp(s, "turtle left ", 12) == 0) { g_tangle -= eval_expr(s + 12, line_no).num; i++; continue; }
        if (strncmp(s, "turtle color ", 13) == 0) {
            Value c = eval_expr(s + 13, line_no);
            if (!is_valid_color(c.str)) {
                error_coach(line_no, "Invalid color in turtle color.", "Use a hex color like \"#10b981\" or a plain color name like \"blue\".");
                return;
            }
            snprintf(g_tcolor, sizeof(g_tcolor), "%.31s", c.str);
            i++; continue;
        }
        if (strncmp(s, "turtle save ", 12) == 0) {
            Value p = eval_expr(s + 12, line_no);
            if (!require_write_permission(line_no, "turtle save", p.str)) return;
            FILE *f = fopen(p.str, "w");
            if (f) {
                fprintf(f, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"400\" height=\"400\" style=\"background:#0f172a\">\n%s</svg>\n", g_tsvg);
                fclose(f);
            }
            i++; continue;
        }

        /* 1-Line Chart Generator: chart bar <values> labels <labels> to "out.html" */
        if (strncmp(s, "chart bar ", 10) == 0) {
            char *lb = strstr(s + 10, " labels ");
            char *to = lb ? strstr(lb + 8, " to ") : NULL;
            if (lb && to) {
                *lb = '\0'; *to = '\0';
                Value vals = eval_expr(s + 10, line_no);
                Value labs = eval_expr(lb + 8, line_no);
                Value pathv = eval_expr(to + 4, line_no);
                if (!require_write_permission(line_no, "chart bar", pathv.str)) return;
                FILE *f = fopen(pathv.str, "w");
                if (f && vals.type == VAL_LIST) {
                    double mx = 1.0;
                    for (int k = 0; k < vals.list->count; k++) if (vals.list->items[k].num > mx) mx = vals.list->items[k].num;
                    fprintf(f, "<!doctype html><html><body style=\"font-family:sans-serif;background:#0f172a;color:#e2e8f0;padding:24px\"><h2>Say Chart</h2><svg width=\"560\" height=\"280\">");
                    for (int k = 0; k < vals.list->count; k++) {
                        double h = (vals.list->items[k].num / mx) * 200.0;
                        int x = 30 + k * 90;
                        double y = 230.0 - h;
                        const char *lbl = (labs.type == VAL_LIST && k < labs.list->count) ? labs.list->items[k].str : "";
                        fprintf(f, "<rect x=\"%d\" y=\"%.1f\" width=\"54\" height=\"%.1f\" rx=\"6\" fill=\"#38bdf8\"/>", x, y, h);
                        char elbl[256]; html_escape(lbl, elbl, sizeof(elbl));
                        fprintf(f, "<text x=\"%d\" y=\"252\" fill=\"#cbd5e1\" font-size=\"12\">%s</text>", x + 8, elbl);
                        fprintf(f, "<text x=\"%d\" y=\"%.1f\" fill=\"#fff\" font-size=\"12\">%.0f</text>", x + 12, y - 6, vals.list->items[k].num);
                    }
                    fprintf(f, "</svg></body></html>\n");
                    fclose(f);
                }
            }
            i++; continue;
        }

        /* 1-Line GUI Screen Builder: build screen "Title" button "Label" to "app.html" */
        if (strncmp(s, "build screen ", 13) == 0) {
            char *bt = strstr(s + 13, " button ");
            char *to = bt ? strstr(bt + 8, " to ") : NULL;
            if (bt && to) {
                *bt = '\0'; *to = '\0';
                Value titlev = eval_expr(s + 13, line_no);
                Value btnv = eval_expr(bt + 8, line_no);
                Value pathv = eval_expr(to + 4, line_no);
                if (!require_write_permission(line_no, "build screen", pathv.str)) return;
                FILE *f = fopen(pathv.str, "w");
                if (f) {
                    char etitle[MAX_STR], ebtn[MAX_STR]; html_escape(titlev.str, etitle, sizeof(etitle)); html_escape(btnv.str, ebtn, sizeof(ebtn));
                    fprintf(f, "<!doctype html><html><body style=\"font-family:sans-serif;background:#0f172a;color:#f8fafc;display:grid;place-items:center;min-height:100vh;margin:0\"><div style=\"background:#1e293b;padding:32px;border-radius:16px;text-align:center\"><h1>%s</h1><p id=\"out\">Ready</p><button onclick=\"document.getElementById('out').innerText='Clicked!'\" style=\"background:#10b981;color:#fff;border:0;padding:12px 24px;border-radius:10px;font-size:16px;cursor:pointer\">%s</button></div></body></html>\n", etitle, ebtn);
                    fclose(f);
                }
            }
            i++; continue;
        }

        /* Native HTTP routes: on get "/path": / on post "/path": */
        if ((strncmp(s, "on get ", 7) == 0 || strncmp(s, "on post ", 8) == 0) && s[strlen(s) - 1] == ':') {
            bool is_post = (strncmp(s, "on post ", 8) == 0);
            s[strlen(s) - 1] = '\0';
            Value pathv = eval_expr(s + (is_post ? 8 : 7), line_no);
            int bend = find_block_end(i + 1, indent);
            if (g_route_count >= MAX_ROUTES) {
                error_coach(line_no, "Route limit exceeded (64 routes).", "Combine related handlers or keep routes within 64.");
                return;
            }
            snprintf(g_routes[g_route_count].method, sizeof(g_routes[g_route_count].method), "%s", is_post ? "POST" : "GET");
            snprintf(g_routes[g_route_count].path, sizeof(g_routes[g_route_count].path), "%.255s", pathv.str);
            g_routes[g_route_count].body_start = i + 1;
            g_routes[g_route_count].body_end = bend;
            g_route_count++;
            i = bend;
            continue;
        }

        /* Native HTTP server: serve on port 8080 [max N] */
        if (strncmp(s, "serve on port ", 14) == 0) {
            if (!require_net_permission(line_no, "serve")) return;
            int max_reqs = 0;
            char *mx = strstr(s + 14, " max ");
            if (mx) {
                *mx = '\0';
                max_reqs = (int)eval_expr(mx + 5, line_no).num;
            }
            int port = (int)eval_expr(s + 14, line_no).num;
            say_http_serve(port, max_reqs, line_no);
            i++; continue;
        }

        /* log <expr> */
        if (strncmp(s, "log ", 4) == 0) {
            Value v = eval_expr(s + 4, line_no);
            char out[MAX_STR];
            value_to_str(&v, out, sizeof(out));
            printf("[LOG] %s\n", out);
            i++; continue;
        }

        /* define blueprint Name(field1, field2) [from Parent]: */
        if (strncmp(s, "define blueprint ", 17) == 0 && s[strlen(s) - 1] == ':') {
            int bend = find_block_end(i + 1, indent);
            char parent_name[64] = "";
            char *from_kw = strstr(s + 17, " from ");
            if (from_kw) {
                *from_kw = '\0';
                char *pn = trim(from_kw + 6);
                size_t pnl = strlen(pn);
                if (pnl > 0 && pn[pnl - 1] == ':') pn[pnl - 1] = '\0';
                snprintf(parent_name, sizeof(parent_name), "%.63s", trim(pn));
            }
            char *lp = strchr(s + 17, '(');
            char *rp = strrchr(s + 17, ')');
            if (g_bp_count < MAX_BLUEPRINTS) {
                Blueprint *bp = &g_blueprints[g_bp_count++];
                memset(bp, 0, sizeof(*bp));
                if (parent_name[0]) {
                    Blueprint *par = find_blueprint(parent_name);
                    if (par) {
                        for (int pk = 0; pk < par->param_count && bp->param_count < MAX_PARAMS; pk++) {
                            snprintf(bp->params[bp->param_count++], 64, "%.63s", par->params[pk]);
                        }
                        for (int mk = 0; mk < par->method_count && bp->method_count < MAX_METHODS; mk++) {
                            bp->methods[bp->method_count++] = par->methods[mk];
                        }
                    }
                }
                if (lp && rp && rp > lp) {
                    size_t nlen = (size_t)(lp - (s + 17));
                    if (nlen >= sizeof(bp->name)) nlen = sizeof(bp->name) - 1;
                    memcpy(bp->name, s + 17, nlen); bp->name[nlen] = '\0';
                    char pbuf[256];
                    size_t plen = (size_t)(rp - (lp + 1));
                    if (plen >= sizeof(pbuf)) plen = sizeof(pbuf) - 1;
                    memcpy(pbuf, lp + 1, plen); pbuf[plen] = '\0';
                    char *tok = strtok(pbuf, ",");
                    while (tok && bp->param_count < MAX_PARAMS) {
                        char *pt = trim(tok);
                        if (*pt) {
                            bool exists = false;
                            for (int ep = 0; ep < bp->param_count; ep++) {
                                if (strcmp(bp->params[ep], pt) == 0) { exists = true; break; }
                            }
                            if (!exists) {
                                snprintf(bp->params[bp->param_count++], 64, "%.63s", pt);
                            }
                        }
                        tok = strtok(NULL, ",");
                    }
                } else {
                    size_t nlen = strlen(s + 17) - 1;
                    if (nlen >= sizeof(bp->name)) nlen = sizeof(bp->name) - 1;
                    memcpy(bp->name, s + 17, nlen); bp->name[nlen] = '\0';
                }
                /* Scan methods inside blueprint body */
                int cur = i + 1;
                while (cur < bend) {
                    char mc[MAX_LINE_LEN];
                    strncpy(mc, g_lines[cur], sizeof(mc) - 1); mc[sizeof(mc) - 1] = '\0';
                    strip_comment(mc);
                    char *mt = trim(mc);
                    int mind = count_indent(mc);
                    if (strncmp(mt, "define task ", 12) == 0 && mt[strlen(mt) - 1] == ':') {
                        int mbend = find_block_end(cur + 1, mind);
                        {
                            char tmp_mname[64] = "";
                            char *tmlp = strchr(mt + 12, '(');
                            if (tmlp) {
                                size_t tlen = (size_t)(tmlp - (mt + 12));
                                if (tlen >= sizeof(tmp_mname)) tlen = sizeof(tmp_mname) - 1;
                                memcpy(tmp_mname, mt + 12, tlen); tmp_mname[tlen] = '\0';
                            }
                            Func *fn = find_bp_method(bp, trim(tmp_mname));
                            if (!fn && bp->method_count < MAX_METHODS) fn = &bp->methods[bp->method_count++];
                            if (fn) {
                            memset(fn, 0, sizeof(*fn));
                            char *mlp = strchr(mt + 12, '(');
                            char *mrp = strrchr(mt + 12, ')');
                            if (mlp && mrp && mrp > mlp) {
                                size_t flen = (size_t)(mlp - (mt + 12));
                                if (flen >= sizeof(fn->name)) flen = sizeof(fn->name) - 1;
                                memcpy(fn->name, mt + 12, flen); fn->name[flen] = '\0';
                                char fpbuf[256];
                                size_t fplen = (size_t)(mrp - (mlp + 1));
                                if (fplen >= sizeof(fpbuf)) fplen = sizeof(fpbuf) - 1;
                                memcpy(fpbuf, mlp + 1, fplen); fpbuf[fplen] = '\0';
                                char *ftok = strtok(fpbuf, ",");
                                while (ftok && fn->param_count < MAX_PARAMS) {
                                    char *fpt = trim(ftok);
                                    if (*fpt) {
                                        strncpy(fn->params[fn->param_count], fpt, 63);
                                        fn->params[fn->param_count][63] = '\0';
                                        fn->param_count++;
                                    }
                                    ftok = strtok(NULL, ",");
                                }
                            }
                            fn->body_start = cur + 1;
                            fn->body_end = mbend;
                            }
                        }
                        cur = mbend;
                    } else {
                        cur++;
                    }
                }
            }
            i = bend;
            continue;
        }

        /* save <expr> to "<path>" */
        if (strncmp(s, "save ", 5) == 0) {
            char *to = strstr(s + 5, " to ");
            if (!to) { error_coach(line_no, "Missing \"to\" in save statement.", "Write: save text to \"note.txt\""); return; }
            *to = '\0';
            Value val = eval_expr(s + 5, line_no);
            Value pathv = eval_expr(to + 4, line_no);
            if (!require_write_permission(line_no, "save", pathv.str)) return;
            char out[MAX_STR];
            value_to_str(&val, out, sizeof(out));
            FILE *f = fopen(pathv.str, "w");
            if (!f) { error_coach(line_no, "Could not open file for saving.", "Check folder permissions and filename."); return; }
            fputs(out, f);
            fclose(f);
            i++; continue;
        }

        /* append <expr> to "<path>" */
        if (strncmp(s, "append ", 7) == 0) {
            char *to = strstr(s + 7, " to ");
            if (!to) { error_coach(line_no, "Missing \"to\" in append statement.", "Write: append line to \"log.txt\""); return; }
            *to = '\0';
            Value val = eval_expr(s + 7, line_no);
            Value pathv = eval_expr(to + 4, line_no);
            if (!require_write_permission(line_no, "append", pathv.str)) return;
            char out[MAX_STR];
            value_to_str(&val, out, sizeof(out));
            FILE *f = fopen(pathv.str, "a");
            if (!f) { error_coach(line_no, "Could not open file for appending.", "Check folder permissions and filename."); return; }
            fprintf(f, "%s\n", out);
            fclose(f);
            i++; continue;
        }

        /* use "helper.say" */
        if (strncmp(s, "use ", 4) == 0) {
            Value pathv = eval_expr(s + 4, line_no);
            if (!require_read_permission(line_no, "use", pathv.str)) return;
            bool already = false;
            for (int k = 0; k < g_import_count; k++) {
                if (strcmp(g_imports[k], pathv.str) == 0) { already = true; break; }
            }
            if (!already) {
                if (g_import_count >= 64) {
                    error_coach(line_no, "Import limit exceeded (64 files).", "Keep module imports within 64 files per run.");
                    return;
                }
                snprintf(g_imports[g_import_count], sizeof(g_imports[g_import_count]), "%.254s", pathv.str);
                g_import_count++;
                int prev = g_line_count;
                if (!load_file(pathv.str)) {
                    char msg[200];
                    snprintf(msg, sizeof(msg), "Could not import \"%.150s\".", pathv.str);
                    error_coach(line_no, msg, "Make sure the file path is correct relative to where you run `say`.");
                    return;
                }
                exec_block(prev, g_line_count);
            }
            i++; continue;
        }

        /* match <expr>: / case <val>: / otherwise: */
        if (strncmp(s, "match ", 6) == 0 && s[strlen(s) - 1] == ':') {
            s[strlen(s) - 1] = '\0';
            Value target = eval_expr(s + 6, line_no);
            int bend = find_block_end(i + 1, indent);
            int cur = i + 1;
            bool matched = false;
            while (cur < bend && !g_had_error && !g_returning) {
                char hc[MAX_LINE_LEN];
                strncpy(hc, g_lines[cur], sizeof(hc) - 1);
                hc[sizeof(hc) - 1] = '\0';
                strip_comment(hc);
                char *ht = trim(hc);
                if (!ht[0]) { cur++; continue; }
                int c_indent = count_indent(hc);
                char *col = find_colon_outside_str(ht);
                if (!col) { cur++; continue; }
                char *inline_act = trim(col + 1);
                bool is_inline = (inline_act[0] != '\0');
                if (strncmp(ht, "case ", 5) == 0) {
                    *col = '\0';
                    Value cv = eval_expr(ht + 5, cur + 1);
                    if (is_inline) {
                        if (!matched && values_equal(&target, &cv)) { exec_inline_stmt(inline_act, cur + 1); matched = true; }
                        cur++;
                    } else {
                        int cbend = find_block_end(cur + 1, c_indent);
                        if (!matched && values_equal(&target, &cv)) { exec_block(cur + 1, cbend); matched = true; }
                        cur = cbend;
                    }
                } else if (strncmp(ht, "otherwise", 9) == 0 && trim(ht + 9) == col) {
                    if (is_inline) {
                        if (!matched) exec_inline_stmt(inline_act, cur + 1);
                        cur++;
                    } else {
                        int cbend = find_block_end(cur + 1, c_indent);
                        if (!matched) exec_block(cur + 1, cbend);
                        cur = cbend;
                    }
                    break;
                } else {
                    cur++;
                }
            }
            i = bend;
            continue;
        }

        /* try: / if it fails as err: */
        if (strcmp(s, "try:") == 0) {
            int try_end = find_block_end(i + 1, indent);
            g_try_depth++;
            g_had_error = false;
            g_last_error[0] = '\0';
            exec_block(i + 1, try_end);
            g_try_depth--;
            bool failed = g_had_error;
            g_had_error = false;

            int next_i = try_end;
            if (try_end < end) {
                char hc[MAX_LINE_LEN];
                strncpy(hc, g_lines[try_end], sizeof(hc) - 1);
                hc[sizeof(hc) - 1] = '\0';
                strip_comment(hc);
                char *ht = trim(hc);
                if (count_indent(hc) == indent && strncmp(ht, "if it fails", 11) == 0 && ht[strlen(ht) - 1] == ':') {
                    int catch_end = find_block_end(try_end + 1, indent);
                    if (failed) {
                        if (strncmp(ht, "if it fails as ", 15) == 0) {
                            char err_var[64];
                            size_t elen = strlen(ht + 15) - 1;
                            if (elen >= sizeof(err_var)) elen = sizeof(err_var) - 1;
                            memcpy(err_var, ht + 15, elen); err_var[elen] = '\0';
                            set_var(trim(err_var), make_str(g_last_error), false, try_end + 1);
                        }
                        exec_block(try_end + 1, catch_end);
                    }
                    next_i = catch_end;
                }
            }
            if (next_i < end) {
                char ac[MAX_LINE_LEN];
                strncpy(ac, g_lines[next_i], sizeof(ac) - 1); ac[sizeof(ac) - 1] = '\0';
                strip_comment(ac);
                char *at = trim(ac);
                if (count_indent(ac) == indent && strcmp(at, "always:") == 0) {
                    int aend = find_block_end(next_i + 1, indent);
                    exec_block(next_i + 1, aend);
                    next_i = aend;
                }
            }
            i = next_i;
            continue;
        }

        if (strncmp(s, "check ", 6) == 0) {
            int eq_idx = find_op_right(s + 6, " equals ");
            char *eq = (eq_idx >= 0) ? (s + 6 + eq_idx) : NULL;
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

        if (strncmp(s, "if ", 3) == 0 && find_colon_outside_str(s) != NULL) {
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

                char *colon = find_colon_outside_str(ht);
                if (!colon) break;
                char *inline_action = trim(colon + 1);
                bool is_inline = (inline_action[0] != '\0');

                if (cur == i) {
                    *colon = '\0';
                    Value cond = eval_expr(ht + 3, cur + 1);
                    if (is_inline) {
                        if (value_truthy(&cond)) { exec_inline_stmt(inline_action, cur + 1); matched = true; }
                        cur++;
                    } else {
                        int bend = find_block_end(cur + 1, indent);
                        if (value_truthy(&cond)) { exec_block(cur + 1, bend); matched = true; }
                        cur = bend;
                    }
                } else if (strncmp(ht, "otherwise if ", 13) == 0) {
                    *colon = '\0';
                    if (is_inline) {
                        if (!matched) {
                            Value cond = eval_expr(ht + 13, cur + 1);
                            if (value_truthy(&cond)) { exec_inline_stmt(inline_action, cur + 1); matched = true; }
                        }
                        cur++;
                    } else {
                        int bend = find_block_end(cur + 1, indent);
                        if (!matched) {
                            Value cond = eval_expr(ht + 13, cur + 1);
                            if (value_truthy(&cond)) { exec_block(cur + 1, bend); matched = true; }
                        }
                        cur = bend;
                    }
                } else if (strncmp(ht, "otherwise", 9) == 0 && trim(ht + 9) == colon) {
                    if (is_inline) {
                        if (!matched) exec_inline_stmt(inline_action, cur + 1);
                        cur++;
                    } else {
                        int bend = find_block_end(cur + 1, indent);
                        if (!matched) exec_block(cur + 1, bend);
                        cur = bend;
                    }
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
                if (g_safe_mode && ++g_safe_steps > MAX_SAFE_STEPS) {
                    error_coach(line_no, "Execution limit reached (100,000 steps in --safe mode).", "Check for infinite loops or run without --safe.");
                    return;
                }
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
                if (g_safe_mode && ++g_safe_steps > MAX_SAFE_STEPS) {
                    error_coach(line_no, "Execution limit reached (100,000 steps in --safe mode).", "Check for infinite loops or run without --safe.");
                    return;
                }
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
                bool rooted = false;
                if (g_gc_root_count < 128) { g_gc_roots[g_gc_root_count++] = &col; rooted = true; }
                for (int k = 0; k < col.list->count && !g_had_error && !g_returning; k++) {
                    set_var(vname, col.list->items[k], false, line_no);
                    exec_block(i + 1, bend);
                    if (g_break) { g_break = false; break; }
                    if (g_continue) { g_continue = false; continue; }
                }
                if (rooted) g_gc_root_count--;
            }
            i = bend;
            continue;
        }

        /* Allow standalone function call statement: greet("Asha") */
        if (strchr(s, '(') && s[strlen(s) - 1] == ')') {
            (void)eval_expr(s, line_no);
            i++; continue;
        }

        char msg[200], first_w[64] = "", hint[220];
        sscanf(s, "%63s", first_w);
        const char *sug = suggest_keyword(first_w);
        snprintf(msg, sizeof(msg), "I don't understand this line yet: \"%s\"", s);
        if (sug) {
            snprintf(hint, sizeof(hint), "Did you mean \"%s\"? (Supported: set, keep, show, add, remove, if, repeat, while, for each, define task, try, use, save, check)", sug);
        } else {
            snprintf(hint, sizeof(hint), "Supported: set, keep, show, add, remove, if, repeat, while, for each, define task, give back, try, use, save, check.");
        }
        error_coach(line_no, msg, hint);
        return;
    }
}

static int bracket_delta(const char *line) {
    int delta = 0;
    char in_str = 0;
    for (int i = 0; line[i]; i++) {
        char c = line[i];
        if (in_str) {
            if (c == '\\' && line[i + 1]) { i++; continue; }
            if (c == in_str) in_str = 0;
        } else {
            if (c == '"' || c == '\'') in_str = c;
            else if (c == '#') break;
            else if (c == '[' || c == '{') delta++;
            else if (c == ']' || c == '}') delta--;
        }
    }
    return delta;
}

static bool load_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[MAX_LINE_LEN];
    int open_idx = -1;
    int open_depth = 0;
    int file_line = 0;
    size_t plen = strlen(path);
    while (fgets(buf, sizeof(buf), f) && g_line_count < MAX_LINES) {
        file_line++;
        size_t len = strlen(buf);
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
        g_line_files[g_line_count] = (char *)xmalloc(plen + 1);
        memcpy(g_line_files[g_line_count], path, plen + 1);
        g_line_nums[g_line_count] = file_line;
        if (open_idx >= 0 && open_depth > 0) {
            char stripped[MAX_LINE_LEN];
            memcpy(stripped, buf, len + 1);
            strip_comment(stripped);
            char *t = trim(stripped);
            if (t[0]) {
                size_t cur_len = strlen(g_lines[open_idx]);
                size_t add_len = strlen(t);
                if (cur_len + 1 + add_len < MAX_LINE_LEN) {
                    char *joined = (char *)xrealloc(g_lines[open_idx], cur_len + 1 + add_len + 1);
                    joined[cur_len] = ' ';
                    memcpy(joined + cur_len + 1, t, add_len + 1);
                    g_lines[open_idx] = joined;
                }
                open_depth += bracket_delta(t);
                if (open_depth <= 0) {
                    open_depth = 0;
                    open_idx = -1;
                }
            }
            /* Preserve 1-to-1 line numbers with an empty placeholder line */
            g_lines[g_line_count] = (char *)xmalloc(1);
            g_lines[g_line_count][0] = '\0';
            g_line_count++;
        } else {
            g_lines[g_line_count] = (char *)xmalloc(len + 1);
            memcpy(g_lines[g_line_count], buf, len + 1);
            int d = bracket_delta(buf);
            if (d > 0) {
                open_idx = g_line_count;
                open_depth = d;
            }
            g_line_count++;
        }
    }
    fclose(f);
    return true;
}

static void run_repl(void) {
    printf("Say 0.6.0 Interactive REPL (type \"exit\" to quit, \"clear\" to clear, or \"run file.say\")\n");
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
            if (!require_fs_permission(0, "run")) continue;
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
        g_lines[g_line_count] = (char *)xmalloc(len + 1);
        memcpy(g_lines[g_line_count], buf, len + 1);
        exec_block(g_line_count, g_line_count + 1);
        g_line_count++;
    }
}

static int scaffold_project(const char *name) {
    if (!name || !name[0] || strstr(name, "..") != NULL) {
        fprintf(stderr, "Say Error Coach: Invalid project path (\"..\" not allowed).\n");
        return 1;
    }
    char p[256];
    SAY_MKDIR(name);
    const char *dirs[] = { "data", "server", "screens", "tests", NULL };
    for (int i = 0; dirs[i]; i++) {
        snprintf(p, sizeof(p), "%s/%s", name, dirs[i]);
        SAY_MKDIR(p);
    }
    snprintf(p, sizeof(p), "%s/setup.say", name);
    FILE *f = fopen(p, "w");
    if (f) { fprintf(f, "keep app_name = \"%s\"\nkeep version = \"0.1.0\"\n", name); fclose(f); }

    snprintf(p, sizeof(p), "%s/main.say", name);
    f = fopen(p, "w");
    if (f) {
        fprintf(f, "# %s — Built with Say 0.6.0\nuse \"setup.say\"\nshow \"Welcome to {app_name} v{version}!\"\n", name);
        fclose(f);
    }

    snprintf(p, sizeof(p), "%s/tests/app_test.say", name);
    f = fopen(p, "w");
    if (f) { fprintf(f, "check (2 + 2) equals 4\n"); fclose(f); }

    printf("Created Say project \"%s/\"\n  Next: cd %s && say run main.say\n", name, name);
    return 0;
}

static void free_lines(void) {
    for (int i = 0; i < g_line_count; i++) {
        free(g_lines[i]);
        g_lines[i] = NULL;
        free(g_line_files[i]);
        g_line_files[i] = NULL;
        g_line_nums[i] = 0;
    }
    g_line_count = 0;
}

static int run_learn(void) {
    static const char *titles[10] = {
        "1/10: Variables & Constants (set / keep)",
        "2/10: Math & Expressions",
        "3/10: Strings & Interpolation",
        "4/10: Lists & Maps",
        "5/10: Conditionals (if / otherwise)",
        "6/10: Loops (repeat / for each)",
        "7/10: Reusable Tasks (define task)",
        "8/10: Error Handling & Checks (try / check)",
        "9/10: Zero-Trust Sandbox (--safe)",
        "10/10: Security-First Passwords & HTTP"
    };
    static const char *lessons[10] = {
        "  set score = 10\n  keep app = \"Say\"\n  show \"{app}: {score}\"\n  -> Use `set` for values that change, `keep` for constants.",
        "  set total = (120 + 30) * 2\n  show total\n  -> Supports +, -, *, /, mod, power, sqrt, round, abs.",
        "  set user = \"Aarav\"\n  show \"Hello, {user}!\"\n  -> Put any variable or expression inside {braces} in double quotes.",
        "  keep items = [\n      { id: 1, name: \"Pen\", price: 50 },\n      { id: 2, name: \"Book\", price: 200 }\n  ]\n  show items[0].name\n  -> Lists and maps can be nested and span multiple lines.",
        "  set age = 20\n  if age >= 18:\n      show \"Allowed\"\n  otherwise:\n      show \"Blocked\"\n  -> Indent blocks with 4 spaces.",
        "  repeat 3 times:\n      show \"Hi!\"\n  for each n in [1, 2, 3]:\n      show n * 10\n  -> Clean, readable loops with `stop` and `skip`.",
        "  define task greet(name):\n      give back \"Welcome, {name}!\"\n  show greet(\"Maya\")\n  -> Tasks return values with `give back`.",
        "  try:\n      set x = 10 / 0\n  catch err:\n      show \"Caught: {err}\"\n  check (2 + 2) equals 4\n  -> `check` lets you test your code with `say test file.say`.",
        "  say --safe run untrusted.say\n  say --safe --allow-read=./data run script.say\n  -> `--safe` blocks file, env, shell, and network access by default.",
        "  set h = hash password \"secret123\"\n  check (verify password \"secret123\" against h) equals yes\n  on get \"/health\":\n      give back \"ok\"\n  serve on port 8080\n  -> Built-in PBKDF2-HMAC-SHA256 hashing and security-hardened HTTP."
    };
    printf("Say 0.6.0 Interactive Lessons (10 short steps)\n");
    printf("Press Enter for the next lesson, or type q to exit.\n");
    for (int i = 0; i < 10; i++) {
        printf("\n--- %s ---\n%s\n", titles[i], lessons[i]);
        if (i < 9) {
            printf("\n[Enter = next, q = quit] > ");
            fflush(stdout);
            char buf[32] = {0};
            if (!fgets(buf, sizeof(buf), stdin)) break;
            if (buf[0] == 'q' || buf[0] == 'Q') break;
        }
    }
    printf("\nYou finished Say Learn! Next: try `say step examples/hello.say` or `say`.\n");
    return 0;
}

int main(int argc, char **argv) {
    srand((unsigned int)time(NULL));
    if (argc < 2) {
        run_repl();
        gc_free_all();
        free_lines();
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("Say 0.6.0 (native C99 engine)\n");
        return 0;
    }
    if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        printf("Say 0.6.0 — Simple, Short, Standalone Programming Language\n\n");
        printf("Commands:\n");
        printf("  say                  Start interactive say> prompt\n");
        printf("  say run <file.say>   Run a Say file\n");
        printf("  say test <file.say>  Run checks in a Say file\n");
        printf("  say step <file.say>  Step through a Say file line by line\n");
        printf("  say learn            Open 10 short interactive Say lessons\n");
        printf("  say --safe run <f>   Run untrusted script in sandbox (zero-trust default)\n");
        printf("  --allow-read=<dir>   Grant scoped read permission in --safe mode\n");
        printf("  --allow-write=<dir>  Grant scoped write permission in --safe mode\n");
        printf("  --allow-env=<KEY>    Grant scoped env-var permission in --safe mode\n");
        printf("  --allow-net          Allow HTTP server binding in --safe mode\n");
        printf("  say new <app-name>   Create a new Say project folder\n");
        printf("  say --version        Show installed Say version\n");
        return 0;
    }
    if (strcmp(argv[1], "learn") == 0) {
        return run_learn();
    }
    if (strcmp(argv[1], "new") == 0 && argc >= 3) {
        return scaffold_project(argv[2]);
    }

    int arg_idx = 1;
    while (arg_idx < argc && argv[arg_idx][0] == '-') {
        if (strcmp(argv[arg_idx], "--safe") == 0) {
            g_safe_mode = true;
        } else if (strncmp(argv[arg_idx], "--allow-read=", 13) == 0 && g_allow_read_count < MAX_ALLOW_RULES) {
            snprintf(g_allow_read[g_allow_read_count++], 256, "%s", argv[arg_idx] + 13);
        } else if (strncmp(argv[arg_idx], "--allow-write=", 14) == 0 && g_allow_write_count < MAX_ALLOW_RULES) {
            snprintf(g_allow_write[g_allow_write_count++], 256, "%s", argv[arg_idx] + 14);
        } else if (strncmp(argv[arg_idx], "--allow-env=", 12) == 0 && g_allow_env_count < MAX_ALLOW_RULES) {
            snprintf(g_allow_env[g_allow_env_count++], 128, "%s", argv[arg_idx] + 12);
        } else if (strcmp(argv[arg_idx], "--allow-net") == 0) {
            g_allow_net = true;
        } else {
            break;
        }
        arg_idx++;
    }
    if (arg_idx >= argc) { run_repl(); gc_free_all(); free_lines(); return 0; }
    bool has_subcmd = (strcmp(argv[arg_idx], "run") == 0 || strcmp(argv[arg_idx], "test") == 0 || strcmp(argv[arg_idx], "step") == 0) && argc > arg_idx + 1;
    if (strcmp(argv[arg_idx], "step") == 0 && argc > arg_idx + 1) g_step_mode = true;
    const char *file = has_subcmd ? argv[arg_idx + 1] : argv[arg_idx];
    if (!load_file(file)) {
        fprintf(stderr, "Say Error Coach: Could not open \"%s\".\n", file);
        return 1;
    }

    {
        Value cli_args = make_list();
        int arg_start = has_subcmd ? (arg_idx + 2) : (arg_idx + 1);
        for (int a = arg_start; a < argc; a++) list_push(&cli_args, make_str(argv[a]));
        set_var("args", cli_args, false, 0);
    }
    exec_block(0, g_line_count);

    int rc = g_had_error ? 1 : 0;
    if (g_checks_passed + g_checks_failed > 0) {
        printf("\nChecks: %d/%d passed\n", g_checks_passed, g_checks_passed + g_checks_failed);
        if (g_checks_failed > 0) rc = 1;
    }
    gc_free_all();
    free_lines();
    return rc;
}
