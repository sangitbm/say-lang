/* Feature macros must come before any system header (realpath on POSIX) */
#ifndef _WIN32
#if defined(__APPLE__)
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#else
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#endif
#endif
#include <limits.h>
#include "say_stdlib.h"
#include "say_vm.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#include <bcrypt.h>
#define say_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
#define say_mkdir(p) mkdir(p, 0755)
#endif

/* ---------- Sandbox Permission Checks ---------- */

/* Resolve a path to an absolute, symlink-free form. A file that does not exist yet
   (save, make folder) is resolved through its parent folder. */
static bool sandbox_resolve(const char *path, char *out, size_t out_sz) {
    if (!path || !path[0] || out_sz == 0) return false;
#ifdef _WIN32
    return _fullpath(out, path, out_sz) != NULL;
#else
    char tmp[PATH_MAX];
    if (realpath(path, tmp) != NULL) {
        snprintf(out, out_sz, "%s", tmp);
        return true;
    }
    const char *slash = strrchr(path, '/');
    char parent[PATH_MAX];
    const char *base;
    if (slash) {
        size_t plen = (size_t)(slash - path);
        if (plen == 0) plen = 1; /* "/name" -> parent "/" */
        if (plen >= sizeof(parent)) return false;
        memcpy(parent, path, plen);
        parent[plen] = '\0';
        base = slash + 1;
    } else {
        snprintf(parent, sizeof(parent), ".");
        base = path;
    }
    if (!base[0] || strcmp(base, ".") == 0 || strcmp(base, "..") == 0) return false;
    if (realpath(parent, tmp) == NULL) return false;
    size_t tl = strcmp(tmp, "/") == 0 ? 0 : strlen(tmp);
    size_t bl = strlen(base);
    if (tl + 1 + bl + 1 > out_sz) return false; /* too long: refuse rather than truncate */
    memcpy(out, tmp, tl);
    out[tl] = '/';
    memcpy(out + tl + 1, base, bl + 1);
    return true;
#endif
}

/* True when `path` is inside one of the granted folders (after resolving symlinks). */
static bool sandbox_path_allowed(const char *path, char **rules, size_t count) {
    if (!path || !path[0] || count == 0) return false;
    if (strstr(path, "..") != NULL) return false;
    char rp[PATH_MAX];
    if (!sandbox_resolve(path, rp, sizeof(rp))) return false;
    for (size_t i = 0; i < count; i++) {
        char rr[PATH_MAX];
        if (!sandbox_resolve(rules[i], rr, sizeof(rr))) continue;
        size_t rlen = strlen(rr);
        while (rlen > 1 && (rr[rlen - 1] == '/' || rr[rlen - 1] == '\\')) rlen--;
        if (strncmp(rp, rr, rlen) != 0) continue;
        char next = rp[rlen];
        if (next == '\0' || next == '/' || next == '\\' ||
            (rlen == 1 && (rr[0] == '/' || rr[0] == '\\'))) {
            return true;
        }
    }
    return false;
}

bool say_sandbox_read_allowed(SayVM *vm, const char *path) {
    if (!vm->safe_mode || vm->allow_read) return true;
    return sandbox_path_allowed(path, vm->allow_read_dirs, vm->allow_read_count);
}

bool say_sandbox_can_read(SayVM *vm, SourceSpan span, const char *what, const char *path) {
    if (!vm->safe_mode || vm->allow_read) return true;
    if (sandbox_path_allowed(path, vm->allow_read_dirs, vm->allow_read_count)) return true;
    char msg[256];
    snprintf(msg, sizeof(msg), "Permission denied: '%s' blocked in --safe mode (%.120s).",
             what, path ? path : "");
    say_vm_runtime_error(vm, span, msg, "Pass --allow-read=<folder> to permit reads inside that folder.");
    return false;
}

bool say_sandbox_can_write(SayVM *vm, SourceSpan span, const char *what, const char *path) {
    if (!vm->safe_mode || vm->allow_write) return true;
    if (sandbox_path_allowed(path, vm->allow_write_dirs, vm->allow_write_count)) return true;
    char msg[256];
    snprintf(msg, sizeof(msg), "Permission denied: '%s' blocked in --safe mode (%.120s).",
             what, path ? path : "");
    say_vm_runtime_error(vm, span, msg, "Pass --allow-write=<folder> to permit writes inside that folder.");
    return false;
}

bool say_sandbox_can_env(SayVM *vm, SourceSpan span, const char *name) {
    if (!vm->safe_mode || vm->allow_env) return true;
    if (name && name[0]) {
        for (size_t i = 0; i < vm->allow_env_count; i++) {
            if (strcmp(vm->allow_env_keys[i], name) == 0) return true;
        }
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "Permission denied: env('%.80s') blocked in --safe mode.",
             name ? name : "");
    say_vm_runtime_error(vm, span, msg, "Pass --allow-env=<KEY> to permit reading that variable.");
    return false;
}

bool say_sandbox_can_net(SayVM *vm, SourceSpan span, const char *what) {
    if (!vm->safe_mode || vm->allow_net) return true;
    char msg[256];
    snprintf(msg, sizeof(msg), "Permission denied: '%s' blocked in --safe mode.",
             what ? what : "network");
    say_vm_runtime_error(vm, span, msg, "Pass --allow-net to permit network operations.");
    return false;
}

/* ---------- Helper utilities ---------- */

static void val_str(Value v, StrBuf *out) {
    sb_init(out);
    say_val_to_str(v, out, 0);
}

static bool to_double(Value v, double *out) {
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

static bool ct_eq(const char *a, size_t la, const char *b, size_t lb) {
    unsigned char diff = (la == lb) ? 0u : 1u;
    size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; i++) diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0u;
}

/* ---------- SHA-256 / HMAC-SHA256 / PBKDF2 (legacy format compatible) ---------- */

static const uint32_t SHA256_K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_transform(uint32_t st[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=st[0],b=st[1],c=st[2],d=st[3],e=st[4],f=st[5],g=st[6],h=st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e,6)^rotr32(e,11)^rotr32(e,25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a,2)^rotr32(a,13)^rotr32(a,22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
    }
    st[0]+=a; st[1]+=b; st[2]+=c; st[3]+=d; st[4]+=e; st[5]+=f; st[6]+=g; st[7]+=h;
}

static void sha256_raw(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    size_t off = 0;
    while (off + 64 <= len) {
        sha256_transform(st, data + off);
        off += 64;
    }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - off;
    if (rem > 0) memcpy(tail, data + off, rem);
    tail[rem] = 0x80;
    size_t pad_len = (rem < 56) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8u;
    for (int i = 0; i < 8; i++) tail[pad_len - 1 - i] = (uint8_t)((bits >> (i * 8)) & 0xFFu);
    sha256_transform(st, tail);
    if (pad_len == 128) sha256_transform(st, tail + 64);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)((st[i] >> 24) & 0xFFu);
        out[i*4+1] = (uint8_t)((st[i] >> 16) & 0xFFu);
        out[i*4+2] = (uint8_t)((st[i] >> 8) & 0xFFu);
        out[i*4+3] = (uint8_t)(st[i] & 0xFFu);
    }
}

static void bytes_to_hex(const uint8_t *b, size_t n, char *out) {
    static const char hx[] = "0123456789abcdef";
    for (size_t i = 0; i < n; i++) {
        out[i*2]   = hx[(b[i] >> 4) & 0x0F];
        out[i*2+1] = hx[b[i] & 0x0F];
    }
    out[n*2] = '\0';
}

static void sha256_hex_str(const char *s, size_t len, char out[65]) {
    uint8_t d[32];
    sha256_raw((const uint8_t *)s, len, d);
    bytes_to_hex(d, 32, out);
}

static void hmac_sha256(const uint8_t *key, size_t klen, const uint8_t *msg, size_t mlen, uint8_t out[32]) {
    uint8_t kbuf[64];
    memset(kbuf, 0, sizeof(kbuf));
    if (klen > 64) sha256_raw(key, klen, kbuf);
    else if (klen > 0) memcpy(kbuf, key, klen);

    uint8_t *inner = (uint8_t *)say_xmalloc(64 + mlen);
    for (int i = 0; i < 64; i++) inner[i] = (uint8_t)(kbuf[i] ^ 0x36u);
    if (mlen > 0) memcpy(inner + 64, msg, mlen);
    uint8_t ih[32];
    sha256_raw(inner, 64 + mlen, ih);
    free(inner);

    uint8_t outer[96];
    for (int i = 0; i < 64; i++) outer[i] = (uint8_t)(kbuf[i] ^ 0x5Cu);
    memcpy(outer + 64, ih, 32);
    sha256_raw(outer, 96, out);
}

static void pbkdf2_hex(const char *pw, const char *salt_hex, int iters, char out[65]) {
    size_t slen = strlen(salt_hex);
    uint8_t *sbuf = (uint8_t *)say_xmalloc(slen + 4);
    memcpy(sbuf, salt_hex, slen);
    sbuf[slen] = 0; sbuf[slen+1] = 0; sbuf[slen+2] = 0; sbuf[slen+3] = 1;
    uint8_t u[32], t[32];
    hmac_sha256((const uint8_t *)pw, strlen(pw), sbuf, slen + 4, u);
    free(sbuf);
    memcpy(t, u, 32);
    for (int i = 1; i < iters; i++) {
        hmac_sha256((const uint8_t *)pw, strlen(pw), u, 32, u);
        for (int j = 0; j < 32; j++) t[j] ^= u[j];
    }
    bytes_to_hex(t, 32, out);
}

static bool csprng_bytes(uint8_t *buf, size_t len) {
#ifdef _WIN32
    return BCryptGenRandom(NULL, buf, (ULONG)len, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f) return false;
    size_t got = fread(buf, 1, len, f);
    fclose(f);
    return got == len;
#endif
}

/* ---------- Regex Matcher (handles ^ $ . * + ? \d \w \s [...] | ) ---------- */

static bool re_match_here(const char *re, const char *txt);

static bool re_char_match(const char *re, size_t *adv, char c) {
    if (re[0] == '\\' && re[1] != '\0') {
        *adv = 2;
        char e = re[1];
        if (e == 'd') return isdigit((unsigned char)c) != 0;
        if (e == 'D') return isdigit((unsigned char)c) == 0;
        if (e == 'w') return isalnum((unsigned char)c) || c == '_';
        if (e == 'W') return !(isalnum((unsigned char)c) || c == '_');
        if (e == 's') return isspace((unsigned char)c) != 0;
        if (e == 'S') return isspace((unsigned char)c) == 0;
        return c == e;
    }
    if (re[0] == '[') {
        size_t i = 1;
        bool neg = false;
        if (re[i] == '^') { neg = true; i++; }
        bool matched = false;
        while (re[i] != '\0' && re[i] != ']') {
            if (re[i+1] == '-' && re[i+2] != '\0' && re[i+2] != ']') {
                if ((unsigned char)c >= (unsigned char)re[i] &&
                    (unsigned char)c <= (unsigned char)re[i+2]) matched = true;
                i += 3;
            } else {
                if (re[i] == c) matched = true;
                i++;
            }
        }
        *adv = (re[i] == ']') ? i + 1 : i;
        return neg ? !matched : matched;
    }
    *adv = 1;
    if (re[0] == '.') return c != '\n';
    return re[0] == c;
}

static bool re_match_star(const char *atom, size_t alen, const char *rest, const char *txt, bool plus) {
    const char *p = txt;
    size_t dummy = 0;
    if (plus) {
        if (*p == '\0' || !re_char_match(atom, &dummy, *p)) return false;
        p++;
    }
    while (1) {
        if (re_match_here(rest, p)) return true;
        if (*p == '\0' || !re_char_match(atom, &dummy, *p)) return false;
        p++;
    }
    (void)alen;
}

static bool re_match_here(const char *re, const char *txt) {
    if (re[0] == '\0') return true;
    if (re[0] == '$' && re[1] == '\0') return *txt == '\0';

    size_t adv = 1;
    if (re[0] == '\\' && re[1] != '\0') adv = 2;
    else if (re[0] == '[') {
        size_t i = 1;
        while (re[i] != '\0' && re[i] != ']') i++;
        adv = (re[i] == ']') ? i + 1 : i;
    }
    char q = re[adv];
    if (q == '*') return re_match_star(re, adv, re + adv + 1, txt, false);
    if (q == '+') return re_match_star(re, adv, re + adv + 1, txt, true);
    if (q == '?') {
        size_t dummy = 0;
        if (*txt != '\0' && re_char_match(re, &dummy, *txt) && re_match_here(re + adv + 1, txt + 1))
            return true;
        return re_match_here(re + adv + 1, txt);
    }
    if (*txt != '\0') {
        size_t dummy = 0;
        if (re_char_match(re, &dummy, *txt)) return re_match_here(re + adv, txt + 1);
    }
    return false;
}

static bool re_matches(const char *txt, const char *pat) {
    if (!txt || !pat) return false;
    if (pat[0] == '^') return re_match_here(pat + 1, txt);
    do {
        if (re_match_here(pat, txt)) return true;
    } while (*txt++ != '\0');
    return false;
}

/* ---------- Safe Arithmetic-Only `solve` ---------- */

typedef struct { const char *p; bool ok; } Calc;
static double calc_expr(Calc *c);
static void calc_ws(Calc *c) { while (*c->p == ' ' || *c->p == '\t') c->p++; }

static double calc_primary(Calc *c) {
    calc_ws(c);
    if (*c->p == '+') { c->p++; return calc_primary(c); }
    if (*c->p == '-') { c->p++; return -calc_primary(c); }
    if (*c->p == '(') {
        c->p++;
        double v = calc_expr(c);
        calc_ws(c);
        if (*c->p == ')') c->p++;
        else c->ok = false;
        return v;
    }
    if (isdigit((unsigned char)*c->p) || *c->p == '.') {
        char *end = NULL;
        double v = strtod(c->p, &end);
        if (!end || end == c->p) { c->ok = false; return 0; }
        c->p = end;
        return v;
    }
    c->ok = false;
    return 0;
}

static double calc_pow(Calc *c) {
    double v = calc_primary(c);
    calc_ws(c);
    if (*c->p == '^') { c->p++; v = pow(v, calc_pow(c)); }
    return v;
}

static double calc_term(Calc *c) {
    double v = calc_pow(c);
    while (1) {
        calc_ws(c);
        if (*c->p == '*') { c->p++; v *= calc_pow(c); }
        else if (*c->p == '/') {
            c->p++;
            double d = calc_pow(c);
            if (d == 0.0) { c->ok = false; return 0; }
            v /= d;
        } else if (*c->p == '%') {
            c->p++;
            double d = calc_pow(c);
            if (d == 0.0) { c->ok = false; return 0; }
            v = fmod(v, d);
        } else break;
    }
    return v;
}

static double calc_expr(Calc *c) {
    double v = calc_term(c);
    while (1) {
        calc_ws(c);
        if (*c->p == '+') { c->p++; v += calc_term(c); }
        else if (*c->p == '-') { c->p++; v -= calc_term(c); }
        else break;
    }
    return v;
}

/* ---------- JSON Encode / Decode ---------- */

static void json_escape(const char *s, size_t len, StrBuf *out) {
    sb_append_c(out, '"');
    for (size_t i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '"') sb_append_s(out, "\\\"");
        else if (ch == '\\') sb_append_s(out, "\\\\");
        else if (ch == '\n') sb_append_s(out, "\\n");
        else if (ch == '\r') sb_append_s(out, "\\r");
        else if (ch == '\t') sb_append_s(out, "\\t");
        else sb_append_c(out, (char)ch);
    }
    sb_append_c(out, '"');
}

static bool json_encode(Value v, StrBuf *out, int depth) {
    if (depth > 64) return false;
    switch (v.type) {
        case VAL_NOTHING: sb_append_s(out, "null"); break;
        case VAL_BOOL:    sb_append_s(out, v.as.b ? "true" : "false"); break;
        case VAL_NUM: {
            char nb[64];
            say_num_to_buf(v.as.num, nb, sizeof(nb));
            sb_append_s(out, nb);
            break;
        }
        case VAL_OBJ:
            if (is_obj_type(v, OBJ_STRING)) {
                ObjString *s = as_string(v);
                json_escape(s->chars, s->len, out);
            } else if (is_obj_type(v, OBJ_LIST)) {
                ObjList *l = as_list(v);
                sb_append_c(out, '[');
                for (size_t i = 0; i < l->count; i++) {
                    if (i > 0) sb_append_c(out, ',');
                    if (!json_encode(l->items[i], out, depth + 1)) return false;
                }
                sb_append_c(out, ']');
            } else if (is_obj_type(v, OBJ_MAP)) {
                ObjMap *m = as_map(v);
                sb_append_c(out, '{');
                size_t w = 0;
                for (size_t i = 0; i < m->order_count; i++) {
                    ObjString *k = m->order[i];
                    Value val;
                    if (!say_map_get(m, k, &val)) continue;
                    if (w++ > 0) sb_append_c(out, ',');
                    json_escape(k->chars, k->len, out);
                    sb_append_c(out, ':');
                    if (!json_encode(val, out, depth + 1)) return false;
                }
                sb_append_c(out, '}');
            } else if (is_obj_type(v, OBJ_INSTANCE)) {
                return json_encode(val_obj((Obj *)as_instance(v)->fields), out, depth + 1);
            } else {
                sb_append_s(out, "null");
            }
            break;
    }
    return true;
}

typedef struct { SayVM *vm; const char *p; bool ok; int depth; } JsonP;
static void jp_ws(JsonP *j) { while (*j->p==' '||*j->p=='\t'||*j->p=='\n'||*j->p=='\r') j->p++; }
static Value jp_val(JsonP *j);

static ObjString *jp_str(JsonP *j) {
    if (*j->p != '"') { j->ok = false; return say_string_copy(j->vm, "", 0); }
    j->p++;
    StrBuf sb; sb_init(&sb);
    while (*j->p && *j->p != '"') {
        if (*j->p == '\\' && j->p[1]) {
            j->p++;
            char c = *j->p++;
            if (c == 'n') sb_append_c(&sb, '\n');
            else if (c == 'r') sb_append_c(&sb, '\r');
            else if (c == 't') sb_append_c(&sb, '\t');
            else sb_append_c(&sb, c);
        } else sb_append_c(&sb, *j->p++);
    }
    if (*j->p == '"') j->p++;
    else j->ok = false;
    ObjString *s = say_string_copy(j->vm, sb.data ? sb.data : "", sb.len);
    sb_free(&sb);
    return s;
}

static Value jp_val(JsonP *j) {
    if (++j->depth > 64) { j->ok = false; return val_nothing(); }
    jp_ws(j);
    Value res = val_nothing();
    if (*j->p == '"') {
        res = val_obj((Obj *)jp_str(j));
    } else if (*j->p == '[') {
        j->p++;
        ObjList *l = say_list_new(j->vm);
        say_gc_push_temp(&j->vm->gc, val_obj((Obj *)l));
        jp_ws(j);
        if (*j->p != ']') {
            while (j->ok) {
                Value item = jp_val(j);
                say_list_push(j->vm, l, item);
                jp_ws(j);
                if (*j->p == ',') j->p++;
                else break;
            }
        }
        if (*j->p == ']') j->p++; else j->ok = false;
        say_gc_pop_temp(&j->vm->gc, 1);
        res = val_obj((Obj *)l);
    } else if (*j->p == '{') {
        j->p++;
        ObjMap *m = say_map_new(j->vm);
        say_gc_push_temp(&j->vm->gc, val_obj((Obj *)m));
        jp_ws(j);
        if (*j->p != '}') {
            while (j->ok) {
                jp_ws(j);
                ObjString *k = jp_str(j);
                say_gc_push_temp(&j->vm->gc, val_obj((Obj *)k));
                jp_ws(j);
                if (*j->p == ':') j->p++; else { j->ok = false; say_gc_pop_temp(&j->vm->gc, 1); break; }
                Value v = jp_val(j);
                say_map_set(j->vm, m, k, v);
                say_gc_pop_temp(&j->vm->gc, 1);
                jp_ws(j);
                if (*j->p == ',') j->p++;
                else break;
            }
        }
        if (*j->p == '}') j->p++; else j->ok = false;
        say_gc_pop_temp(&j->vm->gc, 1);
        res = val_obj((Obj *)m);
    } else if (strncmp(j->p, "true", 4) == 0) { j->p += 4; res = val_bool(true); }
    else if (strncmp(j->p, "false", 5) == 0) { j->p += 5; res = val_bool(false); }
    else if (strncmp(j->p, "null", 4) == 0) { j->p += 4; res = val_nothing(); }
    else if (*j->p == '-' || isdigit((unsigned char)*j->p)) {
        char *end = NULL;
        double d = strtod(j->p, &end);
        if (!end || end == j->p) j->ok = false;
        else { j->p = end; res = val_num(d); }
    } else {
        j->ok = false;
    }
    j->depth--;
    return res;
}

/* ---------- File Helpers ---------- */

static bool file_exists_path(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static bool write_text_file(const char *path, const char *data, size_t len, bool append) {
    FILE *f = fopen(path, append ? "ab" : "wb");
    if (!f) return false;
    if (len > 0) fwrite(data, 1, len, f);
    fclose(f);
    return true;
}

static char *read_text_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) sz = 0;
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)say_xmalloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static void escape_html_str(const char *s, size_t len, StrBuf *out) {
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '&') sb_append_s(out, "&amp;");
        else if (c == '<') sb_append_s(out, "&lt;");
        else if (c == '>') sb_append_s(out, "&gt;");
        else if (c == '"') sb_append_s(out, "&quot;");
        else if (c == '\'') sb_append_s(out, "&#39;");
        else sb_append_c(out, c);
    }
}

/* ---------- DB (JSON-lines file) ---------- */

static ObjList *db_load_all(SayVM *vm, const char *path) {
    ObjList *rows = say_list_new(vm);
    say_gc_push_temp(&vm->gc, val_obj((Obj *)rows));
    size_t len = 0;
    char *txt = read_text_file(path, &len);
    if (txt) {
        char *p = txt;
        while (*p) {
            char *eol = p;
            while (*eol && *eol != '\n' && *eol != '\r') eol++;
            char saved = *eol;
            *eol = '\0';
            if (eol > p) {
                JsonP jp = { vm, p, true, 0 };
                Value rv = jp_val(&jp);
                if (jp.ok) say_list_push(vm, rows, rv);
            }
            if (saved == '\0') break;
            p = eol + 1;
            while (*p == '\n' || *p == '\r') p++;
        }
        free(txt);
    }
    say_gc_pop_temp(&vm->gc, 1);
    return rows;
}

/* ---------- Extended Stdlib Builtin Dispatch ---------- */

bool say_stdlib_builtin(SayVM *vm, ObjString *name_obj, Value *args, int argc,
                        SourceSpan span, Value *out_res, bool *handled) {
    const char *name = name_obj->chars;
    *handled = true;

    if (strcmp(name, "matches") == 0 && argc == 2) {
        StrBuf s, p; val_str(args[0], &s); val_str(args[1], &p);
        *out_res = val_bool(re_matches(s.data ? s.data : "", p.data ? p.data : ""));
        sb_free(&s); sb_free(&p);
        return true;
    }
    if (strcmp(name, "to json") == 0 && argc == 1) {
        StrBuf out; sb_init(&out);
        if (!json_encode(args[0], &out, 0)) {
            sb_free(&out);
            say_vm_runtime_error(vm, span, "JSON nesting depth limit exceeded (max 64).", NULL);
            return false;
        }
        *out_res = val_obj((Obj *)say_string_copy(vm, out.data ? out.data : "", out.len));
        sb_free(&out);
        return true;
    }
    if (strcmp(name, "from json") == 0 && argc == 1) {
        StrBuf s; val_str(args[0], &s);
        JsonP jp = { vm, s.data ? s.data : "", true, 0 };
        Value v = jp_val(&jp);
        sb_free(&s);
        if (!jp.ok) {
            say_vm_runtime_error(vm, span, "Invalid JSON text.", "Check quotes, commas, and brackets.");
            return false;
        }
        *out_res = v;
        return true;
    }
    if (strcmp(name, "sha256") == 0 && argc == 1) {
        StrBuf s; val_str(args[0], &s);
        char hex[65];
        sha256_hex_str(s.data ? s.data : "", s.len, hex);
        sb_free(&s);
        *out_res = val_obj((Obj *)say_string_copy(vm, hex, 64));
        return true;
    }
    if (strcmp(name, "secure token") == 0 && argc == 1) {
        double d = 32; to_double(args[0], &d);
        int hex_len = (int)d;
        if (hex_len < 2) hex_len = 2;
        if (hex_len > 256) hex_len = 256;
        size_t nb = (size_t)((hex_len + 1) / 2);
        uint8_t *rb = (uint8_t *)say_xmalloc(nb);
        if (!csprng_bytes(rb, nb)) {
            free(rb);
            say_vm_runtime_error(vm, span, "Could not generate cryptographically secure random bytes.", NULL);
            return false;
        }
        char *hex = (char *)say_xmalloc(nb * 2 + 1);
        bytes_to_hex(rb, nb, hex);
        hex[hex_len] = '\0';
        *out_res = val_obj((Obj *)say_string_copy(vm, hex, (size_t)hex_len));
        free(rb); free(hex);
        return true;
    }
    if (strcmp(name, "hash password") == 0 && argc == 1) {
        StrBuf pw; val_str(args[0], &pw);
        uint8_t sb_bytes[16];
        if (!csprng_bytes(sb_bytes, sizeof(sb_bytes))) {
            sb_free(&pw);
            say_vm_runtime_error(vm, span, "Could not generate password salt.", NULL);
            return false;
        }
        char salt[33], dk[65], out[128];
        bytes_to_hex(sb_bytes, 16, salt);
        pbkdf2_hex(pw.data ? pw.data : "", salt, 100000, dk);
        int n = snprintf(out, sizeof(out), "pbkdf2$100000$%s$%s", salt, dk);
        sb_free(&pw);
        *out_res = val_obj((Obj *)say_string_copy(vm, out, (size_t)n));
        return true;
    }
    if (strcmp(name, "verify password") == 0 && argc == 2) {
        StrBuf pw, stored; val_str(args[0], &pw); val_str(args[1], &stored);
        bool ok = false;
        const char *st = stored.data ? stored.data : "";
        if (strncmp(st, "pbkdf2$", 7) == 0) {
            const char *p1 = st + 7;
            const char *p2 = strchr(p1, '$');
            if (p2) {
                int iters = atoi(p1);
                const char *salt_start = p2 + 1;
                const char *p3 = strchr(salt_start, '$');
                if (p3 && iters > 0 && iters <= 10000000) {
                    size_t slen = (size_t)(p3 - salt_start);
                    if (slen > 0 && slen < 128) {
                        char salt[128];
                        memcpy(salt, salt_start, slen);
                        salt[slen] = '\0';
                        const char *hash_hex = p3 + 1;
                        char computed[65];
                        pbkdf2_hex(pw.data ? pw.data : "", salt, iters, computed);
                        ok = ct_eq(computed, strlen(computed), hash_hex, strlen(hash_hex));
                    }
                }
            }
        }
        sb_free(&pw); sb_free(&stored);
        *out_res = val_bool(ok);
        return true;
    }
    if (strcmp(name, "escape html") == 0 && argc == 1) {
        StrBuf s, out; val_str(args[0], &s); sb_init(&out);
        escape_html_str(s.data ? s.data : "", s.len, &out);
        *out_res = val_obj((Obj *)say_string_copy(vm, out.data ? out.data : "", out.len));
        sb_free(&s); sb_free(&out);
        return true;
    }
    if (strcmp(name, "solve") == 0 && argc == 1) {
        StrBuf s; val_str(args[0], &s);
        Calc c = { s.data ? s.data : "", true };
        double v = calc_expr(&c);
        calc_ws(&c);
        bool ok = c.ok && *c.p == '\0';
        sb_free(&s);
        if (!ok) {
            say_vm_runtime_error(vm, span, "Blocked unsafe expression in solve (only safe arithmetic allowed).",
                                 "Use numbers, parentheses, and + - * / % ^ only.");
            return false;
        }
        *out_res = val_num(v);
        return true;
    }
    if (strcmp(name, "file exists") == 0 && argc == 1) {
        StrBuf p; val_str(args[0], &p);
        bool exists = false;
        if (say_sandbox_can_read(vm, span, "file exists", p.data ? p.data : "")) {
            exists = file_exists_path(p.data ? p.data : "");
        } else {
            sb_free(&p);
            return false;
        }
        sb_free(&p);
        *out_res = val_bool(exists);
        return true;
    }
    if (strcmp(name, "read") == 0 && argc == 1) {
        StrBuf p; val_str(args[0], &p);
        if (!say_sandbox_can_read(vm, span, "read", p.data ? p.data : "")) {
            sb_free(&p);
            return false;
        }
        size_t flen = 0;
        char *txt = read_text_file(p.data ? p.data : "", &flen);
        if (!txt) {
            char msg[256];
            snprintf(msg, sizeof(msg), "Cannot read file '%s'.", p.data ? p.data : "");
            sb_free(&p);
            say_vm_runtime_error(vm, span, msg, "Check that the file exists and is readable.");
            return false;
        }
        sb_free(&p);
        *out_res = val_obj((Obj *)say_string_copy(vm, txt, flen));
        free(txt);
        return true;
    }
    if (strcmp(name, "db all") == 0 && argc == 1) {
        StrBuf p; val_str(args[0], &p);
        if (!say_sandbox_can_read(vm, span, "db all", p.data ? p.data : "")) {
            sb_free(&p);
            return false;
        }
        *out_res = val_obj((Obj *)db_load_all(vm, p.data ? p.data : ""));
        sb_free(&p);
        return true;
    }
    if (strcmp(name, "db find") == 0 && argc == 3) {
        StrBuf p, k; val_str(args[0], &p); val_str(args[1], &k);
        if (!say_sandbox_can_read(vm, span, "db find", p.data ? p.data : "")) {
            sb_free(&p); sb_free(&k);
            return false;
        }
        ObjList *all = db_load_all(vm, p.data ? p.data : "");
        say_gc_push_temp(&vm->gc, val_obj((Obj *)all));
        ObjList *out = say_list_new(vm);
        say_gc_push_temp(&vm->gc, val_obj((Obj *)out));
        ObjString *ks = say_string_copy(vm, k.data ? k.data : "", k.len);
        for (size_t i = 0; i < all->count; i++) {
            if (is_obj_type(all->items[i], OBJ_MAP)) {
                Value fv;
                if (say_map_get(as_map(all->items[i]), ks, &fv) && say_val_equal(fv, args[2])) {
                    say_list_push(vm, out, all->items[i]);
                }
            }
        }
        say_gc_pop_temp(&vm->gc, 2);
        sb_free(&p); sb_free(&k);
        *out_res = val_obj((Obj *)out);
        return true;
    }
    if (strcmp(name, "ask") == 0 && argc == 1) {
        StrBuf prompt; val_str(args[0], &prompt);
        if (vm->out) {
            fprintf(vm->out, "%s ", prompt.data ? prompt.data : "");
            fflush(vm->out);
        }
        sb_free(&prompt);
        FILE *in = vm->in ? vm->in : stdin;
        StrBuf line; sb_init(&line);
        int ch;
        while ((ch = fgetc(in)) != EOF && ch != '\n') {
            if (ch != '\r') sb_append_c(&line, (char)ch);
        }
        *out_res = val_obj((Obj *)say_string_copy(vm, line.data ? line.data : "", line.len));
        sb_free(&line);
        return true;
    }
    if (strcmp(name, "ask number") == 0 && argc == 1) {
        StrBuf prompt; val_str(args[0], &prompt);
        if (vm->out) {
            fprintf(vm->out, "%s ", prompt.data ? prompt.data : "");
            fflush(vm->out);
        }
        sb_free(&prompt);
        FILE *in = vm->in ? vm->in : stdin;
        StrBuf line; sb_init(&line);
        int ch;
        while ((ch = fgetc(in)) != EOF && ch != '\n') {
            if (ch != '\r') sb_append_c(&line, (char)ch);
        }
        double d = 0;
        char *end = NULL;
        d = strtod(line.data ? line.data : "", &end);
        sb_free(&line);
        *out_res = val_num(d);
        return true;
    }
    if (strcmp(name, "env") == 0 && argc == 1) {
        StrBuf k; val_str(args[0], &k);
        if (!say_sandbox_can_env(vm, span, k.data ? k.data : "")) {
            sb_free(&k);
            return false;
        }
        const char *ev = getenv(k.data ? k.data : "");
        sb_free(&k);
        *out_res = ev ? val_obj((Obj *)say_string_copy(vm, ev, strlen(ev))) : val_nothing();
        return true;
    }
    if (strcmp(name, "current year") == 0 && argc == 0) {
        time_t t = time(NULL);
        struct tm *lt = localtime(&t);
        *out_res = val_num(lt ? (double)(lt->tm_year + 1900) : 2026.0);
        return true;
    }
    if (strcmp(name, "random") == 0 && argc == 2) {
        double a = 0, b = 1;
        to_double(args[0], &a); to_double(args[1], &b);
        long lo = (long)floor(a), hi = (long)floor(b);
        if (hi < lo) { long tmp = lo; lo = hi; hi = tmp; }
        uint32_t r = 0;
        if (!csprng_bytes((uint8_t *)&r, sizeof(r))) r = (uint32_t)rand();
        long span_n = hi - lo + 1;
        long v = lo + (span_n > 0 ? (long)(r % (uint32_t)span_n) : 0);
        *out_res = val_num((double)v);
        return true;
    }
    if (strcmp(name, "median of") == 0 && argc == 1) {
        if (!is_obj_type(args[0], OBJ_LIST) || as_list(args[0])->count == 0) {
            *out_res = val_num(0); return true;
        }
        ObjList *l = as_list(args[0]);
        double *arr = (double *)say_xmalloc(l->count * sizeof(double));
        for (size_t i = 0; i < l->count; i++) { arr[i] = 0; to_double(l->items[i], &arr[i]); }
        /* simple insertion sort */
        for (size_t i = 1; i < l->count; i++) {
            double key = arr[i]; size_t j = i;
            while (j > 0 && arr[j-1] > key) { arr[j] = arr[j-1]; j--; }
            arr[j] = key;
        }
        size_t n = l->count;
        double med = (n % 2 == 1) ? arr[n/2] : (arr[n/2 - 1] + arr[n/2]) / 2.0;
        free(arr);
        *out_res = val_num(med);
        return true;
    }
    if (strcmp(name, "mode of") == 0 && argc == 1) {
        if (!is_obj_type(args[0], OBJ_LIST) || as_list(args[0])->count == 0) {
            *out_res = val_nothing(); return true;
        }
        ObjList *l = as_list(args[0]);
        Value best = l->items[0];
        size_t best_c = 0;
        for (size_t i = 0; i < l->count; i++) {
            size_t c = 0;
            for (size_t j = 0; j < l->count; j++) if (say_val_equal(l->items[i], l->items[j])) c++;
            if (c > best_c) { best_c = c; best = l->items[i]; }
        }
        *out_res = best;
        return true;
    }
    if (strcmp(name, "std dev of") == 0 && argc == 1) {
        if (!is_obj_type(args[0], OBJ_LIST) || as_list(args[0])->count == 0) {
            *out_res = val_num(0); return true;
        }
        ObjList *l = as_list(args[0]);
        double sum = 0;
        for (size_t i = 0; i < l->count; i++) { double d=0; to_double(l->items[i], &d); sum += d; }
        double mean = sum / (double)l->count;
        double var = 0;
        for (size_t i = 0; i < l->count; i++) { double d=0; to_double(l->items[i], &d); var += (d-mean)*(d-mean); }
        *out_res = val_num(sqrt(var / (double)l->count));
        return true;
    }
    if (strcmp(name, "predict linear") == 0 && argc == 3) {
        double target_x = 0; to_double(args[2], &target_x);
        if (!is_obj_type(args[0], OBJ_LIST) || !is_obj_type(args[1], OBJ_LIST)) {
            *out_res = val_num(0); return true;
        }
        ObjList *xs = as_list(args[0]), *ys = as_list(args[1]);
        size_t n = xs->count < ys->count ? xs->count : ys->count;
        if (n < 2) { *out_res = val_num(0); return true; }
        double sx=0, sy=0, sxx=0, sxy=0;
        for (size_t i = 0; i < n; i++) {
            double x=0, y=0; to_double(xs->items[i], &x); to_double(ys->items[i], &y);
            sx += x; sy += y; sxx += x*x; sxy += x*y;
        }
        double denom = (double)n * sxx - sx * sx;
        if (fabs(denom) < 1e-12) { *out_res = val_num(sy / (double)n); return true; }
        double m = ((double)n * sxy - sx * sy) / denom;
        double b = (sy - m * sx) / (double)n;
        *out_res = val_num(m * target_x + b);
        return true;
    }

    *handled = false;
    return true;
}

/* ---------- Extended Stdlib Commands ---------- */

bool say_stdlib_cmd(SayVM *vm, ObjString *name_obj, Value *args, int argc, SourceSpan span) {
    const char *name = name_obj->chars;

    if (strcmp(name, "save") == 0 && argc == 2) {
        StrBuf content, path; val_str(args[0], &content); val_str(args[1], &path);
        bool ok = say_sandbox_can_write(vm, span, "save", path.data ? path.data : "") &&
                  write_text_file(path.data ? path.data : "", content.data ? content.data : "", content.len, false);
        sb_free(&content); sb_free(&path);
        return ok;
    }
    if (strcmp(name, "append") == 0 && argc == 2) {
        StrBuf content, path; val_str(args[0], &content); val_str(args[1], &path);
        bool ok = say_sandbox_can_write(vm, span, "append", path.data ? path.data : "") &&
                  write_text_file(path.data ? path.data : "", content.data ? content.data : "", content.len, true);
        sb_free(&content); sb_free(&path);
        return ok;
    }
    if (strcmp(name, "delete file") == 0 && argc == 1) {
        StrBuf path; val_str(args[0], &path);
        if (!say_sandbox_can_write(vm, span, "delete file", path.data ? path.data : "")) {
            sb_free(&path); return false;
        }
        remove(path.data ? path.data : "");
        sb_free(&path);
        return true;
    }
    if (strcmp(name, "make folder") == 0 && argc == 1) {
        StrBuf path; val_str(args[0], &path);
        if (!say_sandbox_can_write(vm, span, "make folder", path.data ? path.data : "")) {
            sb_free(&path); return false;
        }
        say_mkdir(path.data ? path.data : "");
        sb_free(&path);
        return true;
    }
    if (strcmp(name, "log") == 0 && argc >= 1) {
        StrBuf s; val_str(args[0], &s);
        if (vm->out) fprintf(vm->out, "[LOG] %s\n", s.data ? s.data : "");
        sb_free(&s);
        return true;
    }
    if (strcmp(name, "db insert") == 0 && argc == 2) {
        StrBuf path, line; val_str(args[1], &path); sb_init(&line);
        if (!say_sandbox_can_write(vm, span, "db insert", path.data ? path.data : "")) {
            sb_free(&path); sb_free(&line); return false;
        }
        json_encode(args[0], &line, 0);
        sb_append_c(&line, '\n');
        write_text_file(path.data ? path.data : "", line.data, line.len, true);
        sb_free(&path); sb_free(&line);
        return true;
    }
    if (strcmp(name, "db delete") == 0 && argc == 3) {
        StrBuf path, key; val_str(args[0], &path); val_str(args[1], &key);
        if (!say_sandbox_can_write(vm, span, "db delete", path.data ? path.data : "")) {
            sb_free(&path); sb_free(&key); return false;
        }
        ObjList *all = db_load_all(vm, path.data ? path.data : "");
        say_gc_push_temp(&vm->gc, val_obj((Obj *)all));
        ObjString *ks = say_string_copy(vm, key.data ? key.data : "", key.len);
        StrBuf out; sb_init(&out);
        for (size_t i = 0; i < all->count; i++) {
            bool drop = false;
            if (is_obj_type(all->items[i], OBJ_MAP)) {
                Value fv;
                if (say_map_get(as_map(all->items[i]), ks, &fv) && say_val_equal(fv, args[2])) drop = true;
            }
            if (!drop) {
                json_encode(all->items[i], &out, 0);
                sb_append_c(&out, '\n');
            }
        }
        write_text_file(path.data ? path.data : "", out.data ? out.data : "", out.len, false);
        sb_free(&out);
        say_gc_pop_temp(&vm->gc, 1);
        sb_free(&path); sb_free(&key);
        return true;
    }
    if (strcmp(name, "turtle start") == 0) {
        vm->turtle.x = 200; vm->turtle.y = 200; vm->turtle.angle = 0;
        snprintf(vm->turtle.color, sizeof(vm->turtle.color), "#2563eb");
        vm->turtle.active = true;
        vm->turtle.svg.len = 0;
        sb_append_s(&vm->turtle.svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"400\" height=\"400\" viewBox=\"0 0 400 400\"><rect width=\"400\" height=\"400\" fill=\"#fff\"/>");
        return true;
    }
    if (strcmp(name, "turtle color") == 0 && argc == 1) {
        StrBuf c; val_str(args[0], &c);
        const char *cs = c.data ? c.data : "";
        bool safe = (c.len > 0 && c.len < 40);
        for (size_t i = 0; i < c.len && safe; i++) {
            unsigned char ch = (unsigned char)cs[i];
            if (!(isalnum(ch) || ch == '#')) safe = false;
        }
        if (!safe) {
            sb_free(&c);
            say_vm_runtime_error(vm, span, "Invalid color value rejected (prevents SVG injection).",
                                 "Use a color name like 'blue' or hex code like '#2563eb'.");
            return false;
        }
        snprintf(vm->turtle.color, sizeof(vm->turtle.color), "%s", cs);
        sb_free(&c);
        return true;
    }
    if (strcmp(name, "turtle forward") == 0 && argc == 1) {
        double dist = 0; to_double(args[0], &dist);
        double rad = vm->turtle.angle * 3.14159265358979323846 / 180.0;
        double nx = vm->turtle.x + cos(rad) * dist;
        double ny = vm->turtle.y + sin(rad) * dist;
        char seg[256];
        snprintf(seg, sizeof(seg), "<line x1=\"%.1f\" y1=\"%.1f\" x2=\"%.1f\" y2=\"%.1f\" stroke=\"%s\" stroke-width=\"2\"/>",
                 vm->turtle.x, vm->turtle.y, nx, ny, vm->turtle.color);
        sb_append_s(&vm->turtle.svg, seg);
        vm->turtle.x = nx; vm->turtle.y = ny;
        return true;
    }
    if (strcmp(name, "turtle right") == 0 && argc == 1) {
        double deg = 0; to_double(args[0], &deg);
        vm->turtle.angle += deg;
        return true;
    }
    if (strcmp(name, "turtle save") == 0 && argc == 1) {
        StrBuf path; val_str(args[0], &path);
        if (!say_sandbox_can_write(vm, span, "turtle save", path.data ? path.data : "")) {
            sb_free(&path); return false;
        }
        sb_append_s(&vm->turtle.svg, "</svg>\n");
        write_text_file(path.data ? path.data : "", vm->turtle.svg.data ? vm->turtle.svg.data : "", vm->turtle.svg.len, false);
        sb_free(&path);
        return true;
    }
    if (strcmp(name, "chart bar") == 0 && argc == 3) {
        StrBuf path; val_str(args[2], &path);
        if (!say_sandbox_can_write(vm, span, "chart bar", path.data ? path.data : "")) {
            sb_free(&path); return false;
        }
        StrBuf html; sb_init(&html);
        sb_append_s(&html, "<!doctype html><html><body><svg width=\"500\" height=\"300\">");
        if (is_obj_type(args[0], OBJ_LIST)) {
            ObjList *vals = as_list(args[0]);
            double maxv = 1;
            for (size_t i = 0; i < vals->count; i++) { double d=0; to_double(vals->items[i], &d); if (d > maxv) maxv = d; }
            for (size_t i = 0; i < vals->count; i++) {
                double d=0; to_double(vals->items[i], &d);
                double h = (d / maxv) * 200.0;
                char bar[256];
                snprintf(bar, sizeof(bar), "<rect x=\"%zu\" y=\"%.1f\" width=\"40\" height=\"%.1f\" fill=\"#2563eb\"/>",
                         40 + i * 60, 240.0 - h, h);
                sb_append_s(&html, bar);
            }
        }
        sb_append_s(&html, "</svg></body></html>\n");
        write_text_file(path.data ? path.data : "", html.data, html.len, false);
        sb_free(&html); sb_free(&path);
        return true;
    }
    if (strcmp(name, "build screen") == 0 && argc == 3) {
        StrBuf title, btn, path; val_str(args[0], &title); val_str(args[1], &btn); val_str(args[2], &path);
        if (!say_sandbox_can_write(vm, span, "build screen", path.data ? path.data : "")) {
            sb_free(&title); sb_free(&btn); sb_free(&path); return false;
        }
        StrBuf html; sb_init(&html);
        sb_append_s(&html, "<!doctype html><html><body><h1>");
        escape_html_str(title.data ? title.data : "", title.len, &html);
        sb_append_s(&html, "</h1><button>");
        escape_html_str(btn.data ? btn.data : "", btn.len, &html);
        sb_append_s(&html, "</button></body></html>\n");
        write_text_file(path.data ? path.data : "", html.data, html.len, false);
        sb_free(&html); sb_free(&title); sb_free(&btn); sb_free(&path);
        return true;
    }

    char msg[160];
    snprintf(msg, sizeof(msg), "Unknown command '%s'.", name);
    say_vm_runtime_error(vm, span, msg, NULL);
    return false;
}
