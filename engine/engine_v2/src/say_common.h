#ifndef SAY_COMMON_H
#define SAY_COMMON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Source location span attached to every token, AST node, and bytecode op */
typedef struct {
    uint16_t file_id;
    uint32_t line;   /* 1-based line number */
    uint32_t col;    /* 1-based byte column */
    uint32_t len;    /* token/expression length for ^ marker */
} SourceSpan;

/* Checked heap allocation helpers (abort cleanly on OOM) */
static inline void *say_xmalloc(size_t sz) {
    void *p = malloc(sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "Say Fatal: out of memory allocating %zu bytes.\n", sz);
        exit(1);
    }
    return p;
}

static inline void *say_xcalloc(size_t count, size_t sz) {
    void *p = calloc(count ? count : 1, sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "Say Fatal: out of memory allocating %zu bytes.\n", count * sz);
        exit(1);
    }
    return p;
}

static inline void *say_xrealloc(void *ptr, size_t sz) {
    void *p = realloc(ptr, sz ? sz : 1);
    if (!p) {
        fprintf(stderr, "Say Fatal: out of memory reallocating %zu bytes.\n", sz);
        exit(1);
    }
    return p;
}

/* Dynamic bounds-checked string builder (zero strcpy/strcat/sprintf) */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

static inline void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static inline void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static inline void sb_reserve(StrBuf *sb, size_t extra) {
    /* Overflow-safe: refuse sizes that cannot be represented (prevents an endless doubling loop) */
    if (extra > (size_t)PTRDIFF_MAX - sb->len - 1) {
        fprintf(stderr, "Say Error: string too large.\n");
        abort();
    }
    size_t need = sb->len + extra + 1;
    if (need <= sb->cap) return;
    size_t new_cap = sb->cap ? sb->cap : 64;
    while (new_cap < need) {
        if (new_cap > (size_t)PTRDIFF_MAX / 2) { new_cap = need; break; }
        new_cap *= 2;
    }
    sb->data = (char *)say_xrealloc(sb->data, new_cap);
    sb->cap = new_cap;
}

static inline void sb_append_n(StrBuf *sb, const char *s, size_t n) {
    if (!s) n = 0;
    if (n > (size_t)PTRDIFF_MAX - sb->len - 1) return;
    sb_reserve(sb, n);
    if (n > 0) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static inline void sb_append_c(StrBuf *sb, char c) {
    sb_reserve(sb, 1);
    sb->data[sb->len++] = c;
    sb->data[sb->len] = '\0';
}

static inline void sb_append_s(StrBuf *sb, const char *s) {
    if (s) sb_append_n(sb, s, strlen(s));
}

#endif /* SAY_COMMON_H */
