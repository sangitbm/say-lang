#include "say_lsp.h"
#include "../src/say_check.h"
#include "../src/say_lexer.h"
#include "../src/say_parser.h"
#include "../src/say_types.h"
#include "../src/say_error.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* ---------- UTF-8 byte column <-> LSP UTF-16 code unit conversion ---------- */

static uint32_t utf8_next_cp(const char *s, size_t len, size_t *idx) {
    if (*idx >= len) return 0;
    uint8_t b0 = (uint8_t)s[*idx];
    if (b0 < 0x80) {
        (*idx)++;
        return b0;
    }
    if ((b0 & 0xE0) == 0xC0 && *idx + 1 < len) {
        uint8_t b1 = (uint8_t)s[*idx + 1];
        if ((b1 & 0xC0) == 0x80) {
            *idx += 2;
            return ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
        }
    } else if ((b0 & 0xF0) == 0xE0 && *idx + 2 < len) {
        uint8_t b1 = (uint8_t)s[*idx + 1];
        uint8_t b2 = (uint8_t)s[*idx + 2];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
            *idx += 3;
            return ((uint32_t)(b0 & 0x0F) << 12) |
                   ((uint32_t)(b1 & 0x3F) << 6) |
                   (uint32_t)(b2 & 0x3F);
        }
    } else if ((b0 & 0xF8) == 0xF0 && *idx + 3 < len) {
        uint8_t b1 = (uint8_t)s[*idx + 1];
        uint8_t b2 = (uint8_t)s[*idx + 2];
        uint8_t b3 = (uint8_t)s[*idx + 3];
        if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
            *idx += 4;
            return ((uint32_t)(b0 & 0x07) << 18) |
                   ((uint32_t)(b1 & 0x3F) << 12) |
                   ((uint32_t)(b2 & 0x3F) << 6) |
                   (uint32_t)(b3 & 0x3F);
        }
    }
    /* Invalid sequence: advance one byte, treat as replacement char (1 UTF-16 unit). */
    (*idx)++;
    return 0xFFFDu;
}

size_t say_lsp_byte_col_to_utf16(const char *line, size_t line_len, size_t byte_col_1based) {
    if (!line || byte_col_1based <= 1) return 0;
    size_t target = byte_col_1based - 1;
    if (target > line_len) target = line_len;
    size_t i = 0;
    size_t u16 = 0;
    while (i < target) {
        uint32_t cp = utf8_next_cp(line, target, &i);
        u16 += (cp >= 0x10000u) ? 2u : 1u;
    }
    return u16;
}

size_t say_lsp_utf16_to_byte_col(const char *line, size_t line_len, size_t utf16_col_0based) {
    if (!line || utf16_col_0based == 0) return 1;
    size_t i = 0;
    size_t u16 = 0;
    while (i < line_len && u16 < utf16_col_0based) {
        size_t before = i;
        uint32_t cp = utf8_next_cp(line, line_len, &i);
        size_t units = (cp >= 0x10000u) ? 2u : 1u;
        if (u16 + units > utf16_col_0based) {
            return before + 1;
        }
        u16 += units;
    }
    return i + 1;
}

/* Locate 1-based line number inside UTF-8 text. Returns pointer + length (no newline). */
static const char *get_line_slice(const char *src, size_t len, uint32_t line_1based, size_t *out_len) {
    if (!src || line_1based == 0) {
        *out_len = 0;
        return "";
    }
    uint32_t cur = 1;
    size_t start = 0;
    while (cur < line_1based && start < len) {
        if (src[start] == '\n') cur++;
        start++;
    }
    if (cur < line_1based) {
        *out_len = 0;
        return "";
    }
    size_t end = start;
    while (end < len && src[end] != '\n' && src[end] != '\r') end++;
    *out_len = end - start;
    return src + start;
}

/* ---------- Strict Content-Length header parser ---------- */

bool say_lsp_parse_content_length(const char *val, size_t *out_len) {
    if (!val || !out_len) return false;
    while (*val == ' ' || *val == '\t') val++;
    if (*val == '\0') return false;
    size_t n = 0;
    size_t digits = 0;
    while (*val >= '0' && *val <= '9') {
        size_t d = (size_t)(*val - '0');
        if (n > (SAY_LSP_MAX_MSG_BYTES - d) / 10u) return false;
        n = n * 10u + d;
        digits++;
        val++;
    }
    while (*val == ' ' || *val == '\t') val++;
    if (digits == 0 || *val != '\0') return false;
    if (n == 0 || n > SAY_LSP_MAX_MSG_BYTES) return false;
    *out_len = n;
    return true;
}

/* ---------- Minimal safe JSON DOM ---------- */

typedef enum {
    J_NULL = 0,
    J_BOOL,
    J_NUM,
    J_STR,
    J_ARR,
    J_OBJ
} JsonKind;

typedef struct JsonVal JsonVal;
typedef struct JsonPair JsonPair;

struct JsonPair {
    char    *key;
    JsonVal *val;
};

struct JsonVal {
    JsonKind kind;
    union {
        bool   b;
        double num;
        struct { char *s; size_t len; } str;
        struct { JsonVal **items; size_t count; } arr;
        struct { JsonPair *pairs; size_t count; } obj;
    } as;
};

static void json_free(JsonVal *v) {
    if (!v) return;
    if (v->kind == J_STR) free(v->as.str.s);
    else if (v->kind == J_ARR) {
        for (size_t i = 0; i < v->as.arr.count; i++) json_free(v->as.arr.items[i]);
        free(v->as.arr.items);
    } else if (v->kind == J_OBJ) {
        for (size_t i = 0; i < v->as.obj.count; i++) {
            free(v->as.obj.pairs[i].key);
            json_free(v->as.obj.pairs[i].val);
        }
        free(v->as.obj.pairs);
    }
    free(v);
}

typedef struct {
    const char *p;
    const char *end;
    int         depth;
} JParser;

static void jp_ws(JParser *jp) {
    while (jp->p < jp->end && (*jp->p == ' ' || *jp->p == '\t' || *jp->p == '\r' || *jp->p == '\n'))
        jp->p++;
}

static bool jp_hex4(JParser *jp, uint32_t *out) {
    if (jp->end - jp->p < 4) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        char c = jp->p[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (uint32_t)(10 + c - 'a');
        else if (c >= 'A' && c <= 'F') v |= (uint32_t)(10 + c - 'A');
        else return false;
    }
    jp->p += 4;
    *out = v;
    return true;
}

static void sb_append_utf8(StrBuf *sb, uint32_t cp) {
    char buf[4];
    if (cp < 0x80u) {
        buf[0] = (char)cp;
        sb_append_n(sb, buf, 1);
    } else if (cp < 0x800u) {
        buf[0] = (char)(0xC0u | (cp >> 6));
        buf[1] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_n(sb, buf, 2);
    } else if (cp < 0x10000u) {
        buf[0] = (char)(0xE0u | (cp >> 12));
        buf[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[2] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_n(sb, buf, 3);
    } else if (cp <= 0x10FFFFu) {
        buf[0] = (char)(0xF0u | (cp >> 18));
        buf[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        buf[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        buf[3] = (char)(0x80u | (cp & 0x3Fu));
        sb_append_n(sb, buf, 4);
    }
}

static char *jp_parse_raw_str(JParser *jp, size_t *out_len) {
    jp_ws(jp);
    if (jp->p >= jp->end || *jp->p != '"') return NULL;
    jp->p++;
    StrBuf sb;
    sb_init(&sb);
    while (jp->p < jp->end) {
        char c = *jp->p++;
        if (c == '"') {
            if (!sb.data) sb_append_n(&sb, "", 0);
            if (out_len) *out_len = sb.len;
            return sb.data;
        }
        if (c == '\\') {
            if (jp->p >= jp->end) { sb_free(&sb); return NULL; }
            char e = *jp->p++;
            switch (e) {
                case '"':  sb_append_c(&sb, '"'); break;
                case '\\': sb_append_c(&sb, '\\'); break;
                case '/':  sb_append_c(&sb, '/'); break;
                case 'b':  sb_append_c(&sb, '\b'); break;
                case 'f':  sb_append_c(&sb, '\f'); break;
                case 'n':  sb_append_c(&sb, '\n'); break;
                case 'r':  sb_append_c(&sb, '\r'); break;
                case 't':  sb_append_c(&sb, '\t'); break;
                case 'u': {
                    uint32_t hi = 0;
                    if (!jp_hex4(jp, &hi)) { sb_free(&sb); return NULL; }
                    if (hi >= 0xD800u && hi <= 0xDBFFu &&
                        jp->end - jp->p >= 6 && jp->p[0] == '\\' && jp->p[1] == 'u') {
                        jp->p += 2;
                        uint32_t lo = 0;
                        if (!jp_hex4(jp, &lo) || lo < 0xDC00u || lo > 0xDFFFu) {
                            sb_free(&sb);
                            return NULL;
                        }
                        uint32_t cp = 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
                        sb_append_utf8(&sb, cp);
                    } else {
                        sb_append_utf8(&sb, hi);
                    }
                    break;
                }
                default:
                    sb_free(&sb);
                    return NULL;
            }
        } else {
            sb_append_c(&sb, c);
        }
    }
    sb_free(&sb);
    return NULL;
}

static JsonVal *jp_parse_val(JParser *jp) {
    jp_ws(jp);
    if (jp->p >= jp->end || jp->depth > SAY_LSP_MAX_JSON_DEPTH) return NULL;
    char c = *jp->p;
    if (c == '"') {
        size_t sl = 0;
        char *s = jp_parse_raw_str(jp, &sl);
        if (!s) return NULL;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_STR;
        v->as.str.s = s;
        v->as.str.len = sl;
        return v;
    }
    if (c == '{') {
        jp->p++;
        jp->depth++;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_OBJ;
        v->as.obj.pairs = NULL;
        v->as.obj.count = 0;
        size_t cap = 0;
        jp_ws(jp);
        if (jp->p < jp->end && *jp->p == '}') { jp->p++; jp->depth--; return v; }
        for (;;) {
            char *k = jp_parse_raw_str(jp, NULL);
            if (!k) { json_free(v); jp->depth--; return NULL; }
            jp_ws(jp);
            if (jp->p >= jp->end || *jp->p != ':') { free(k); json_free(v); jp->depth--; return NULL; }
            jp->p++;
            JsonVal *item = jp_parse_val(jp);
            if (!item) { free(k); json_free(v); jp->depth--; return NULL; }
            if (v->as.obj.count == cap) {
                cap = cap ? cap * 2 : 8;
                v->as.obj.pairs = (JsonPair *)say_xrealloc(v->as.obj.pairs, cap * sizeof(JsonPair));
            }
            v->as.obj.pairs[v->as.obj.count].key = k;
            v->as.obj.pairs[v->as.obj.count].val = item;
            v->as.obj.count++;
            jp_ws(jp);
            if (jp->p < jp->end && *jp->p == ',') { jp->p++; continue; }
            if (jp->p < jp->end && *jp->p == '}') { jp->p++; break; }
            json_free(v); jp->depth--; return NULL;
        }
        jp->depth--;
        return v;
    }
    if (c == '[') {
        jp->p++;
        jp->depth++;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_ARR;
        v->as.arr.items = NULL;
        v->as.arr.count = 0;
        size_t cap = 0;
        jp_ws(jp);
        if (jp->p < jp->end && *jp->p == ']') { jp->p++; jp->depth--; return v; }
        for (;;) {
            JsonVal *item = jp_parse_val(jp);
            if (!item) { json_free(v); jp->depth--; return NULL; }
            if (v->as.arr.count == cap) {
                cap = cap ? cap * 2 : 8;
                v->as.arr.items = (JsonVal **)say_xrealloc(v->as.arr.items, cap * sizeof(JsonVal *));
            }
            v->as.arr.items[v->as.arr.count++] = item;
            jp_ws(jp);
            if (jp->p < jp->end && *jp->p == ',') { jp->p++; continue; }
            if (jp->p < jp->end && *jp->p == ']') { jp->p++; break; }
            json_free(v); jp->depth--; return NULL;
        }
        jp->depth--;
        return v;
    }
    if (jp->end - jp->p >= 4 && memcmp(jp->p, "true", 4) == 0) {
        jp->p += 4;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_BOOL; v->as.b = true; return v;
    }
    if (jp->end - jp->p >= 5 && memcmp(jp->p, "false", 5) == 0) {
        jp->p += 5;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_BOOL; v->as.b = false; return v;
    }
    if (jp->end - jp->p >= 4 && memcmp(jp->p, "null", 4) == 0) {
        jp->p += 4;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_NULL; return v;
    }
    if (c == '-' || (c >= '0' && c <= '9')) {
        char buf[64];
        size_t n = 0;
        while (jp->p < jp->end && n < sizeof(buf) - 1) {
            char ch = *jp->p;
            if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E') {
                buf[n++] = ch;
                jp->p++;
            } else {
                break;
            }
        }
        buf[n] = '\0';
        char *ep = NULL;
        double d = strtod(buf, &ep);
        if (ep == buf || *ep != '\0') return NULL;
        JsonVal *v = (JsonVal *)say_xmalloc(sizeof(JsonVal));
        v->kind = J_NUM; v->as.num = d; return v;
    }
    return NULL;
}

static const JsonVal *j_get(const JsonVal *obj, const char *key) {
    if (!obj || obj->kind != J_OBJ) return NULL;
    for (size_t i = 0; i < obj->as.obj.count; i++) {
        if (strcmp(obj->as.obj.pairs[i].key, key) == 0)
            return obj->as.obj.pairs[i].val;
    }
    return NULL;
}

static const char *j_str(const JsonVal *obj, const char *key) {
    const JsonVal *v = j_get(obj, key);
    return (v && v->kind == J_STR) ? v->as.str.s : NULL;
}

static bool j_int(const JsonVal *obj, const char *key, int64_t *out) {
    const JsonVal *v = j_get(obj, key);
    if (!v || v->kind != J_NUM) return false;
    *out = (int64_t)v->as.num;
    return true;
}

/* ---------- Safe JSON writer ---------- */

static void jw_str(StrBuf *sb, const char *s, size_t len) {
    sb_append_c(sb, '"');
    if (s) {
        for (size_t i = 0; i < len; i++) {
            unsigned char c = (unsigned char)s[i];
            if (c == '"') sb_append_n(sb, "\\\"", 2);
            else if (c == '\\') sb_append_n(sb, "\\\\", 2);
            else if (c == '\n') sb_append_n(sb, "\\n", 2);
            else if (c == '\r') sb_append_n(sb, "\\r", 2);
            else if (c == '\t') sb_append_n(sb, "\\t", 2);
            else if (c < 0x20u) {
                char u[8];
                int n = snprintf(u, sizeof(u), "\\u%04x", (unsigned)c);
                if (n > 0) sb_append_n(sb, u, (size_t)n);
            } else {
                sb_append_c(sb, (char)c);
            }
        }
    }
    sb_append_c(sb, '"');
}

static void jw_cstr(StrBuf *sb, const char *s) {
    jw_str(sb, s ? s : "", s ? strlen(s) : 0);
}

static void jw_id(StrBuf *sb, const JsonVal *id) {
    if (!id || id->kind == J_NULL) {
        sb_append_n(sb, "null", 4);
    } else if (id->kind == J_STR) {
        jw_str(sb, id->as.str.s, id->as.str.len);
    } else if (id->kind == J_NUM) {
        char buf[64];
        int n = snprintf(buf, sizeof(buf), "%.0f", id->as.num);
        if (n > 0) sb_append_n(sb, buf, (size_t)n);
    } else {
        sb_append_n(sb, "null", 4);
    }
}

static void jw_fmt(StrBuf *sb, const char *num_fmt, uint64_t val) {
    char buf[64];
    int n = snprintf(buf, sizeof(buf), num_fmt, (unsigned long long)val);
    if (n > 0) sb_append_n(sb, buf, (size_t)n);
}

static void lsp_send(FILE *out, const char *json_body, size_t body_len) {
    char hdr[64];
    int hn = snprintf(hdr, sizeof(hdr), "Content-Length: %zu\r\n\r\n", body_len);
    if (hn > 0) fwrite(hdr, 1, (size_t)hn, out);
    if (body_len > 0) fwrite(json_body, 1, body_len, out);
    fflush(out);
}

static void lsp_send_result(FILE *out, const JsonVal *id, const char *result_json) {
    StrBuf sb; sb_init(&sb);
    sb_append_n(&sb, "{\"jsonrpc\":\"2.0\",\"id\":", 22);
    jw_id(&sb, id);
    sb_append_n(&sb, ",\"result\":", 10);
    sb_append_n(&sb, result_json, strlen(result_json));
    sb_append_c(&sb, '}');
    lsp_send(out, sb.data, sb.len);
    sb_free(&sb);
}

static void lsp_send_error(FILE *out, const JsonVal *id, int code, const char *msg) {
    StrBuf sb; sb_init(&sb);
    sb_append_n(&sb, "{\"jsonrpc\":\"2.0\",\"id\":", 22);
    jw_id(&sb, id);
    sb_append_n(&sb, ",\"error\":{\"code\":", 17);
    char cbuf[32];
    int cn = snprintf(cbuf, sizeof(cbuf), "%d", code);
    if (cn > 0) sb_append_n(&sb, cbuf, (size_t)cn);
    sb_append_n(&sb, ",\"message\":", 11);
    jw_cstr(&sb, msg);
    sb_append_n(&sb, "}}", 2);
    lsp_send(out, sb.data, sb.len);
    sb_free(&sb);
}

/* ---------- Open document store ---------- */

typedef struct {
    char          *uri;
    char          *text;
    size_t         len;
    bool           has_check;
    SayCheckResult check;
    /* Syntax error fallback diagnostic if lex/parse failed */
    bool           has_syntax_err;
    uint32_t       syn_line;
    uint32_t       syn_col;
    uint32_t       syn_len;
    char           syn_msg[512];
} LspDoc;

typedef struct {
    LspDoc *docs;
    size_t  count;
    size_t  cap;
    bool    shutdown_called;
} LspServer;

static void doc_clear_analysis(LspDoc *d) {
    if (d->has_check) {
        say_check_result_free(&d->check);
        d->has_check = false;
    }
    d->has_syntax_err = false;
    d->syn_msg[0] = '\0';
}

static void doc_free(LspDoc *d) {
    doc_clear_analysis(d);
    free(d->uri);
    free(d->text);
    d->uri = NULL;
    d->text = NULL;
    d->len = 0;
}

static void server_free(LspServer *srv) {
    for (size_t i = 0; i < srv->count; i++) doc_free(&srv->docs[i]);
    free(srv->docs);
    srv->docs = NULL;
    srv->count = 0;
    srv->cap = 0;
}

static LspDoc *server_find_doc(LspServer *srv, const char *uri) {
    if (!uri) return NULL;
    for (size_t i = 0; i < srv->count; i++) {
        if (strcmp(srv->docs[i].uri, uri) == 0) return &srv->docs[i];
    }
    return NULL;
}

static LspDoc *server_upsert_doc(LspServer *srv, const char *uri, const char *text, size_t len) {
    LspDoc *d = server_find_doc(srv, uri);
    if (!d) {
        if (srv->count == srv->cap) {
            size_t nc = srv->cap ? srv->cap * 2 : 8;
            srv->docs = (LspDoc *)say_xrealloc(srv->docs, nc * sizeof(LspDoc));
            srv->cap = nc;
        }
        d = &srv->docs[srv->count++];
        memset(d, 0, sizeof(*d));
        size_t ulen = strlen(uri);
        d->uri = (char *)say_xmalloc(ulen + 1);
        memcpy(d->uri, uri, ulen + 1);
    } else {
        doc_clear_analysis(d);
        free(d->text);
    }
    d->text = (char *)say_xmalloc(len + 1);
    if (len > 0) memcpy(d->text, text, len);
    d->text[len] = '\0';
    d->len = len;
    return d;
}

static void server_remove_doc(LspServer *srv, const char *uri) {
    for (size_t i = 0; i < srv->count; i++) {
        if (strcmp(srv->docs[i].uri, uri) == 0) {
            doc_free(&srv->docs[i]);
            srv->docs[i] = srv->docs[srv->count - 1];
            srv->count--;
            return;
        }
    }
}

static void append_lsp_range(StrBuf *sb, const LspDoc *d, SourceSpan sp) {
    uint32_t line0 = sp.line > 0 ? sp.line - 1 : 0;
    size_t line_len = 0;
    const char *line_ptr = get_line_slice(d->text, d->len, sp.line, &line_len);
    size_t start_u16 = say_lsp_byte_col_to_utf16(line_ptr, line_len, sp.col);
    size_t span_bytes = sp.len > 0 ? (size_t)sp.len : 1u;
    size_t end_byte_col = (size_t)sp.col + span_bytes;
    size_t end_u16 = say_lsp_byte_col_to_utf16(line_ptr, line_len, end_byte_col);
    if (end_u16 < start_u16) end_u16 = start_u16;

    sb_append_n(sb, "{\"start\":{\"line\":", 17);
    jw_fmt(sb, "%llu", line0);
    sb_append_n(sb, ",\"character\":", 13);
    jw_fmt(sb, "%llu", (uint64_t)start_u16);
    sb_append_n(sb, "},\"end\":{\"line\":", 16);
    jw_fmt(sb, "%llu", line0);
    sb_append_n(sb, ",\"character\":", 13);
    jw_fmt(sb, "%llu", (uint64_t)end_u16);
    sb_append_n(sb, "}}", 2);
}

static void doc_analyze_and_publish(LspDoc *d, FILE *out) {
    doc_clear_analysis(d);

    ErrorContext err;
    say_err_init(&err);
    err.suppress_output = true;
    uint16_t fid = say_err_add_file(&err, d->uri, d->text, d->len);

    TokenList toks;
    memset(&toks, 0, sizeof(toks));
    bool ok = say_lex(&err, fid, d->text, d->len, &toks);
    if (!ok) {
        d->has_syntax_err = true;
        d->syn_line = 1;
        d->syn_col = 1;
        d->syn_len = 1;
        snprintf(d->syn_msg, sizeof(d->syn_msg), "%s",
                 err.last_error[0] ? err.last_error : "Syntax error");
        say_tokens_free(&toks);
        say_err_free(&err);
    } else {
        AstProgram prog;
        memset(&prog, 0, sizeof(prog));
        ok = say_parse(&err, &toks, NULL, &prog);
        if (!ok) {
            d->has_syntax_err = true;
            d->syn_line = 1;
            d->syn_col = 1;
            d->syn_len = 1;
            snprintf(d->syn_msg, sizeof(d->syn_msg), "%s",
                     err.last_error[0] ? err.last_error : "Parse error");
        } else {
            SayCheckOptions opts = { .strict = false, .json_out = false, .print_diags = false };
            say_check_program(&prog, d->uri, &err, &opts, &d->check);
            d->has_check = true;
        }
        say_ast_program_free(&prog);
        say_tokens_free(&toks);
        say_err_free(&err);
    }

    StrBuf sb; sb_init(&sb);
    sb_append_n(&sb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":", 76);
    jw_cstr(&sb, d->uri);
    sb_append_n(&sb, ",\"diagnostics\":[", 16);

    if (d->has_syntax_err) {
        SourceSpan sp = { 0, d->syn_line, d->syn_col, d->syn_len };
        sb_append_n(&sb, "{\"range\":", 9);
        append_lsp_range(&sb, d, sp);
        sb_append_n(&sb, ",\"severity\":1,\"source\":\"say\",\"message\":", 39);
        jw_cstr(&sb, d->syn_msg);
        sb_append_c(&sb, '}');
    } else if (d->has_check) {
        size_t emitted = 0;
        for (size_t i = 0; i < d->check.diag_count; i++) {
            const SayDiag *dg = &d->check.diags[i];
            if (dg->file_name && strcmp(dg->file_name, d->uri) != 0) continue;
            if (emitted++ > 0) sb_append_c(&sb, ',');
            sb_append_n(&sb, "{\"range\":", 9);
            append_lsp_range(&sb, d, dg->span);
            sb_append_n(&sb, dg->is_error ? ",\"severity\":1" : ",\"severity\":2", 13);
            sb_append_n(&sb, ",\"source\":\"say\",\"message\":", 26);
            jw_cstr(&sb, dg->message ? dg->message : "");
            sb_append_c(&sb, '}');
        }
    }
    sb_append_n(&sb, "]}}", 3);
    lsp_send(out, sb.data, sb.len);
    sb_free(&sb);
}

/* ---------- Symbol lookup by LSP UTF-16 position ---------- */

static bool span_contains(SourceSpan sp, uint32_t line1, size_t col1) {
    if (sp.line != line1) return false;
    size_t len = sp.len > 0 ? (size_t)sp.len : 1u;
    return col1 >= (size_t)sp.col && col1 <= (size_t)sp.col + len;
}

static int find_sym_at_pos(const LspDoc *d, uint32_t line1, size_t utf16_col0, const char *uri_match) {
    if (!d || !d->has_check) return -1;
    size_t line_len = 0;
    const char *line_ptr = get_line_slice(d->text, d->len, line1, &line_len);
    size_t byte_col1 = say_lsp_utf16_to_byte_col(line_ptr, line_len, utf16_col0);

    for (size_t i = 0; i < d->check.ref_count; i++) {
        const SayRef *rf = &d->check.refs[i];
        if (rf->sym_idx >= d->check.sym_count) continue;
        if (span_contains(rf->span, line1, byte_col1)) {
            return (int)rf->sym_idx;
        }
    }
    for (size_t i = 0; i < d->check.sym_count; i++) {
        const SaySymbol *sm = &d->check.symbols[i];
        if (uri_match && sm->file_name && strcmp(sm->file_name, uri_match) != 0) continue;
        if (span_contains(sm->decl_span, line1, byte_col1)) {
            return (int)i;
        }
    }
    return -1;
}

static const char *sym_kind_label(SaySymKind k) {
    switch (k) {
        case SYM_VAR:       return "var";
        case SYM_CONST:     return "keep";
        case SYM_TASK:      return "task";
        case SYM_BLUEPRINT: return "blueprint";
        case SYM_PARAM:     return "param";
        case SYM_FIELD:     return "field";
        case SYM_METHOD:    return "method";
    }
    return "symbol";
}

static int sym_kind_lsp(SaySymKind k) {
    switch (k) {
        case SYM_TASK:      return 12; /* Function */
        case SYM_METHOD:    return 6;  /* Method */
        case SYM_BLUEPRINT: return 5;  /* Class */
        case SYM_FIELD:     return 8;  /* Field */
        case SYM_CONST:     return 14; /* Constant */
        case SYM_VAR:
        case SYM_PARAM:     return 13; /* Variable */
    }
    return 13;
}

static bool extract_td_pos(const JsonVal *params, const char **out_uri,
                           uint32_t *out_line1, size_t *out_u16_col0) {
    const JsonVal *td = j_get(params, "textDocument");
    const JsonVal *pos = j_get(params, "position");
    const char *uri = j_str(td, "uri");
    int64_t l0 = 0, c0 = 0;
    if (!uri || !j_int(pos, "line", &l0) || !j_int(pos, "character", &c0)) return false;
    if (l0 < 0 || c0 < 0) return false;
    *out_uri = uri;
    *out_line1 = (uint32_t)(l0 + 1);
    *out_u16_col0 = (size_t)c0;
    return true;
}

/* ---------- Request handlers ---------- */

static void handle_hover(LspServer *srv, const JsonVal *id, const JsonVal *params, FILE *out) {
    const char *uri = NULL;
    uint32_t line1 = 0;
    size_t u16_col0 = 0;
    if (!extract_td_pos(params, &uri, &line1, &u16_col0)) {
        lsp_send_result(out, id, "null");
        return;
    }
    LspDoc *d = server_find_doc(srv, uri);
    int idx = find_sym_at_pos(d, line1, u16_col0, uri);
    if (idx < 0) {
        lsp_send_result(out, id, "null");
        return;
    }
    const SaySymbol *sm = &d->check.symbols[idx];
    StrBuf sig; sb_init(&sig);
    sb_append_n(&sig, "```say\n", 7);
    const char *kl = sym_kind_label(sm->kind);
    sb_append_n(&sig, kl, strlen(kl));
    sb_append_c(&sig, ' ');
    sb_append_n(&sig, sm->name, sm->name_len);
    if (sm->type) {
        sb_append_n(&sig, ": ", 2);
        say_type_format(sm->type, &sig);
    }
    if (sm->can_fail) {
        sb_append_n(&sig, " (can fail)", 11);
    }
    sb_append_n(&sig, "\n```", 4);

    StrBuf res; sb_init(&res);
    sb_append_n(&res, "{\"contents\":{\"kind\":\"markdown\",\"value\":", 39);
    jw_str(&res, sig.data, sig.len);
    sb_append_n(&res, "}}", 2);
    lsp_send_result(out, id, res.data);
    sb_free(&res);
    sb_free(&sig);
}

static void handle_definition(LspServer *srv, const JsonVal *id, const JsonVal *params, FILE *out) {
    const char *uri = NULL;
    uint32_t line1 = 0;
    size_t u16_col0 = 0;
    if (!extract_td_pos(params, &uri, &line1, &u16_col0)) {
        lsp_send_result(out, id, "null");
        return;
    }
    LspDoc *d = server_find_doc(srv, uri);
    int idx = find_sym_at_pos(d, line1, u16_col0, uri);
    if (idx < 0) {
        lsp_send_result(out, id, "null");
        return;
    }
    const SaySymbol *sm = &d->check.symbols[idx];
    const char *target_uri = sm->file_name ? sm->file_name : d->uri;
    StrBuf res; sb_init(&res);
    sb_append_n(&res, "{\"uri\":", 7);
    jw_cstr(&res, target_uri);
    sb_append_n(&res, ",\"range\":", 9);
    append_lsp_range(&res, d, sm->decl_span);
    sb_append_c(&res, '}');
    lsp_send_result(out, id, res.data);
    sb_free(&res);
}

static void handle_completion(LspServer *srv, const JsonVal *id, const JsonVal *params, FILE *out) {
    const JsonVal *td = j_get(params, "textDocument");
    const char *uri = j_str(td, "uri");
    LspDoc *d = server_find_doc(srv, uri);

    StrBuf res; sb_init(&res);
    sb_append_c(&res, '[');
    size_t n = 0;

    static const char *kw[] = {
        "set", "keep", "show", "if", "otherwise", "repeat", "while", "for each",
        "define task", "define blueprint", "give back", "try", "if it fails as",
        "fail", "check", "equals", "is not", "is nothing", "is not nothing",
        "yes", "no", "nothing", "maybe", "list of", "map of", "use"
    };
    for (size_t i = 0; i < sizeof(kw) / sizeof(kw[0]); i++) {
        if (n++ > 0) sb_append_c(&res, ',');
        sb_append_n(&res, "{\"label\":", 9);
        jw_cstr(&res, kw[i]);
        sb_append_n(&res, ",\"kind\":14}", 11);
    }

    if (d && d->has_check) {
        for (size_t i = 0; i < d->check.sym_count; i++) {
            const SaySymbol *sm = &d->check.symbols[i];
            if (!sm->name || sm->name_len == 0) continue;
            if (n++ > 0) sb_append_c(&res, ',');
            sb_append_n(&res, "{\"label\":", 9);
            jw_str(&res, sm->name, sm->name_len);
            sb_append_n(&res, ",\"kind\":", 8);
            jw_fmt(&res, "%llu", (uint64_t)(sm->kind == SYM_TASK ? 3 :
                                            sm->kind == SYM_BLUEPRINT ? 7 : 6));
            if (sm->type) {
                StrBuf tb; sb_init(&tb);
                say_type_format(sm->type, &tb);
                sb_append_n(&res, ",\"detail\":", 10);
                jw_str(&res, tb.data, tb.len);
                sb_free(&tb);
            }
            sb_append_c(&res, '}');
        }
    }
    sb_append_c(&res, ']');
    lsp_send_result(out, id, res.data);
    sb_free(&res);
}

static void handle_rename(LspServer *srv, const JsonVal *id, const JsonVal *params, FILE *out) {
    const char *uri = NULL;
    uint32_t line1 = 0;
    size_t u16_col0 = 0;
    const char *new_name = j_str(params, "newName");
    if (!new_name || new_name[0] == '\0' || !extract_td_pos(params, &uri, &line1, &u16_col0)) {
        lsp_send_result(out, id, "null");
        return;
    }
    LspDoc *d = server_find_doc(srv, uri);
    int idx = find_sym_at_pos(d, line1, u16_col0, uri);
    if (idx < 0) {
        lsp_send_result(out, id, "null");
        return;
    }
    const SaySymbol *sm = &d->check.symbols[idx];
    StrBuf res; sb_init(&res);
    sb_append_n(&res, "{\"changes\":{", 12);
    jw_cstr(&res, d->uri);
    sb_append_n(&res, ":[", 2);

    size_t edits = 0;
    if (!sm->file_name || strcmp(sm->file_name, d->uri) == 0) {
        edits++;
        sb_append_n(&res, "{\"range\":", 9);
        append_lsp_range(&res, d, sm->decl_span);
        sb_append_n(&res, ",\"newText\":", 11);
        jw_cstr(&res, new_name);
        sb_append_c(&res, '}');
    }
    for (size_t i = 0; i < d->check.ref_count; i++) {
        if ((int)d->check.refs[i].sym_idx != idx) continue;
        if (edits++ > 0) sb_append_c(&res, ',');
        sb_append_n(&res, "{\"range\":", 9);
        append_lsp_range(&res, d, d->check.refs[i].span);
        sb_append_n(&res, ",\"newText\":", 11);
        jw_cstr(&res, new_name);
        sb_append_c(&res, '}');
    }
    sb_append_n(&res, "]}}", 3);
    lsp_send_result(out, id, res.data);
    sb_free(&res);
}

static void handle_doc_symbols(LspServer *srv, const JsonVal *id, const JsonVal *params, FILE *out) {
    const JsonVal *td = j_get(params, "textDocument");
    const char *uri = j_str(td, "uri");
    LspDoc *d = server_find_doc(srv, uri);
    if (!d || !d->has_check) {
        lsp_send_result(out, id, "[]");
        return;
    }
    StrBuf res; sb_init(&res);
    sb_append_c(&res, '[');
    size_t emitted = 0;
    for (size_t i = 0; i < d->check.sym_count; i++) {
        const SaySymbol *sm = &d->check.symbols[i];
        if (!sm->name || sm->name_len == 0) continue;
        if (sm->kind == SYM_PARAM) continue;
        if (sm->file_name && strcmp(sm->file_name, d->uri) != 0) continue;
        if (emitted++ > 0) sb_append_c(&res, ',');
        sb_append_n(&res, "{\"name\":", 8);
        jw_str(&res, sm->name, sm->name_len);
        sb_append_n(&res, ",\"kind\":", 8);
        jw_fmt(&res, "%llu", (uint64_t)sym_kind_lsp(sm->kind));
        sb_append_n(&res, ",\"range\":", 9);
        append_lsp_range(&res, d, sm->decl_span);
        sb_append_n(&res, ",\"selectionRange\":", 18);
        append_lsp_range(&res, d, sm->decl_span);
        sb_append_c(&res, '}');
    }
    sb_append_c(&res, ']');
    lsp_send_result(out, id, res.data);
    sb_free(&res);
}

/* ---------- Frame reader with strict header validation & 8 MB cap ---------- */

static int read_header_line(FILE *in, char *buf, size_t cap) {
    size_t n = 0;
    for (;;) {
        int ch = fgetc(in);
        if (ch == EOF) return n == 0 ? -1 : -2;
        if (ch == '\n') {
            if (n > 0 && buf[n - 1] == '\r') n--;
            buf[n] = '\0';
            return (int)n;
        }
        if (n + 1 >= cap) return -3; /* header line too long */
        buf[n++] = (char)ch;
    }
}

static bool ascii_ieq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

/* Returns: 1=ok, 0=EOF, -1=malformed/oversized header (caller sends error or exits) */
static int read_lsp_frame(FILE *in, char **out_body, size_t *out_len) {
    char line[SAY_LSP_MAX_HEADER_LINE];
    bool have_cl = false;
    size_t cl = 0;
    bool bad_header = false;

    for (;;) {
        int rc = read_header_line(in, line, sizeof(line));
        if (rc == -1) return 0; /* clean EOF between messages */
        if (rc < 0) return -1;  /* truncated or oversized header line */
        if (rc == 0) break;     /* blank line ends headers */
        if (ascii_ieq_n(line, "Content-Length:", 15)) {
            size_t parsed = 0;
            if (have_cl || !say_lsp_parse_content_length(line + 15, &parsed)) {
                bad_header = true;
            } else {
                cl = parsed;
                have_cl = true;
            }
        }
    }

    if (bad_header || !have_cl) return -1;

    char *buf = (char *)say_xmalloc(cl + 1);
    size_t got = fread(buf, 1, cl, in);
    if (got != cl) {
        free(buf);
        return -1;
    }
    buf[cl] = '\0';
    *out_body = buf;
    *out_len = cl;
    return 1;
}

/* ---------- Main LSP loop ---------- */

int say_lsp_run(FILE *in, FILE *out) {
    LspServer srv;
    memset(&srv, 0, sizeof(srv));
    int exit_code = 1;

    for (;;) {
        char *body = NULL;
        size_t len = 0;
        int fr = read_lsp_frame(in, &body, &len);
        if (fr == 0) {
            exit_code = srv.shutdown_called ? 0 : 1;
            break;
        }
        if (fr < 0) {
            lsp_send_error(out, NULL, -32700, "Invalid or oversized Content-Length header");
            /* Stream framing is lost on malformed Content-Length; exit cleanly. */
            exit_code = 1;
            break;
        }

        JParser jp = { body, body + len, 0 };
        JsonVal *msg = jp_parse_val(&jp);
        free(body);
        if (!msg || msg->kind != J_OBJ) {
            json_free(msg);
            lsp_send_error(out, NULL, -32700, "Parse error");
            continue;
        }

        const JsonVal *id = j_get(msg, "id");
        const char *method = j_str(msg, "method");
        const JsonVal *params = j_get(msg, "params");

        if (!method) {
            if (id) lsp_send_error(out, id, -32600, "Missing method");
            json_free(msg);
            continue;
        }

        if (strcmp(method, "initialize") == 0) {
            const char *caps =
                "{\"capabilities\":{"
                "\"textDocumentSync\":1,"
                "\"hoverProvider\":true,"
                "\"definitionProvider\":true,"
                "\"completionProvider\":{\"triggerCharacters\":[\".\",\":\"]},"
                "\"renameProvider\":true,"
                "\"documentSymbolProvider\":true"
                "},\"serverInfo\":{\"name\":\"say-lsp\",\"version\":\"0.7.0\"}}";
            lsp_send_result(out, id, caps);
        } else if (strcmp(method, "initialized") == 0) {
            /* notification, no reply */
        } else if (strcmp(method, "shutdown") == 0) {
            srv.shutdown_called = true;
            lsp_send_result(out, id, "null");
        } else if (strcmp(method, "exit") == 0) {
            exit_code = srv.shutdown_called ? 0 : 1;
            json_free(msg);
            break;
        } else if (strcmp(method, "textDocument/didOpen") == 0) {
            const JsonVal *td = j_get(params, "textDocument");
            const char *uri = j_str(td, "uri");
            const JsonVal *txt = j_get(td, "text");
            if (uri && txt && txt->kind == J_STR) {
                LspDoc *d = server_upsert_doc(&srv, uri, txt->as.str.s, txt->as.str.len);
                doc_analyze_and_publish(d, out);
            }
        } else if (strcmp(method, "textDocument/didChange") == 0) {
            const JsonVal *td = j_get(params, "textDocument");
            const char *uri = j_str(td, "uri");
            const JsonVal *changes = j_get(params, "contentChanges");
            if (uri && changes && changes->kind == J_ARR && changes->as.arr.count > 0) {
                const JsonVal *last = changes->as.arr.items[changes->as.arr.count - 1];
                const JsonVal *txt = j_get(last, "text");
                if (txt && txt->kind == J_STR) {
                    LspDoc *d = server_upsert_doc(&srv, uri, txt->as.str.s, txt->as.str.len);
                    doc_analyze_and_publish(d, out);
                }
            }
        } else if (strcmp(method, "textDocument/didClose") == 0) {
            const JsonVal *td = j_get(params, "textDocument");
            const char *uri = j_str(td, "uri");
            if (uri) server_remove_doc(&srv, uri);
        } else if (strcmp(method, "textDocument/hover") == 0) {
            handle_hover(&srv, id, params, out);
        } else if (strcmp(method, "textDocument/definition") == 0) {
            handle_definition(&srv, id, params, out);
        } else if (strcmp(method, "textDocument/completion") == 0) {
            handle_completion(&srv, id, params, out);
        } else if (strcmp(method, "textDocument/rename") == 0) {
            handle_rename(&srv, id, params, out);
        } else if (strcmp(method, "textDocument/documentSymbol") == 0) {
            handle_doc_symbols(&srv, id, params, out);
        } else if (id) {
            lsp_send_error(out, id, -32601, "Method not found");
        }

        json_free(msg);
    }

    server_free(&srv);
    return exit_code;
}
