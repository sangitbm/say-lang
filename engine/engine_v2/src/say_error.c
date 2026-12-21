#include "say_error.h"

void say_err_init(ErrorContext *ctx) {
    memset(ctx, 0, sizeof(*ctx));
}

void say_err_free(ErrorContext *ctx) {
    for (size_t i = 0; i < ctx->file_count; i++) {
        free(ctx->files[i].name);
        free(ctx->files[i].source);
    }
    free(ctx->files);
    memset(ctx, 0, sizeof(*ctx));
}

uint16_t say_err_add_file(ErrorContext *ctx, const char *name, const char *source, size_t len) {
    if (ctx->file_count == ctx->file_cap) {
        size_t new_cap = ctx->file_cap ? ctx->file_cap * 2 : 8;
        ctx->files = (SourceFile *)say_xrealloc(ctx->files, new_cap * sizeof(SourceFile));
        ctx->file_cap = new_cap;
    }
    size_t idx = ctx->file_count++;
    size_t nlen = name ? strlen(name) : 0;
    ctx->files[idx].name = (char *)say_xmalloc(nlen + 1);
    if (nlen > 0) memcpy(ctx->files[idx].name, name, nlen);
    ctx->files[idx].name[nlen] = '\0';

    ctx->files[idx].source = (char *)say_xmalloc(len + 1);
    if (len > 0) memcpy(ctx->files[idx].source, source, len);
    ctx->files[idx].source[len] = '\0';
    ctx->files[idx].len = len;
    return (uint16_t)idx;
}

void say_err_reset(ErrorContext *ctx) {
    ctx->had_error = false;
    ctx->last_error[0] = '\0';
}

/* Show at most 80 characters around span.col, with "..." on cut ends and aligned ^ caret */
static void print_source_caret(const SourceFile *sf, SourceSpan span) {
    if (!sf || !sf->source || span.line == 0) return;
    uint32_t cur_line = 1;
    const char *p = sf->source;
    const char *end = sf->source + sf->len;
    while (p < end && cur_line < span.line) {
        if (*p == '\n') cur_line++;
        p++;
    }
    if (cur_line != span.line) return;
    const char *line_start = p;
    while (p < end && *p != '\n' && *p != '\r') p++;
    size_t line_len = (size_t)(p - line_start);

    const size_t MAX_WIN = 80;
    size_t col0 = span.col > 0 ? (size_t)(span.col - 1) : 0;
    if (col0 > line_len) col0 = line_len;

    size_t win_start = 0;
    size_t win_end = line_len;
    bool cut_left = false;
    bool cut_right = false;

    if (line_len > MAX_WIN) {
        size_t half = MAX_WIN / 2;
        if (col0 > half) {
            win_start = col0 - half;
            cut_left = true;
        }
        win_end = win_start + MAX_WIN;
        if (win_end >= line_len) {
            win_end = line_len;
            win_start = (line_len > MAX_WIN) ? (line_len - MAX_WIN) : 0;
            cut_left = (win_start > 0);
        } else {
            cut_right = true;
        }
    }

    size_t slice_len = win_end - win_start;
    fprintf(stderr, "  %4u | %s%.*s%s\n",
            span.line,
            cut_left ? "..." : "",
            (int)slice_len, line_start + win_start,
            cut_right ? "..." : "");
    fprintf(stderr, "       | %s", cut_left ? "   " : "");

    size_t caret_offset = col0 - win_start;
    for (size_t i = 0; i < caret_offset && i < slice_len; i++) {
        fputc(line_start[win_start + i] == '\t' ? '\t' : ' ', stderr);
    }
    uint32_t caret_len = span.len > 0 ? span.len : 1;
    if (caret_len > 64) caret_len = 64;
    if (caret_offset + caret_len > slice_len) {
        caret_len = (uint32_t)(slice_len > caret_offset ? (slice_len - caret_offset) : 1);
    }
    for (uint32_t i = 0; i < caret_len; i++) {
        fputc(i == 0 ? '^' : '~', stderr);
    }
    fputc('\n', stderr);
}

void say_err_report(ErrorContext *ctx, SourceSpan span, const char *msg, const char *hint) {
    /* Stop on first error unless reset (e.g. inside try) */
    if (ctx->had_error) return;
    ctx->had_error = true;
    snprintf(ctx->last_error, sizeof(ctx->last_error), "%s", msg ? msg : "Unknown error");
    if (ctx->suppress_output) return;

    const SourceFile *sf = (span.file_id < ctx->file_count) ? &ctx->files[span.file_id] : NULL;
    if (sf && sf->name && sf->name[0] && span.line > 0) {
        fprintf(stderr, "\nSay Error Coach (%s, Line %u, Col %u):\n", sf->name, span.line, span.col ? span.col : 1);
    } else if (span.line > 0) {
        fprintf(stderr, "\nSay Error Coach (Line %u, Col %u):\n", span.line, span.col ? span.col : 1);
    } else {
        fprintf(stderr, "\nSay Error Coach:\n");
    }
    print_source_caret(sf, span);
    fprintf(stderr, "  %s\n", ctx->last_error);
    if (hint && hint[0]) {
        fprintf(stderr, "  Hint: %s\n", hint);
    }
}
