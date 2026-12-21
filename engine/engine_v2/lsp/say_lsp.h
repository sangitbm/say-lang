#ifndef SAY_LSP_H
#define SAY_LSP_H

#include "../src/say_common.h"
#include <stdio.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define SAY_LSP_MAX_MSG_BYTES (8u * 1024u * 1024u) /* 8 MB hard cap */
#define SAY_LSP_MAX_HEADER_LINE 1024
#define SAY_LSP_MAX_JSON_DEPTH 64

/* Convert a 1-based UTF-8 byte column within `line[0..line_len)` to a 0-based
 * LSP UTF-16 code-unit offset. Clamps safely at `line_len`. */
size_t say_lsp_byte_col_to_utf16(const char *line, size_t line_len, size_t byte_col_1based);

/* Convert a 0-based LSP UTF-16 code-unit offset within `line[0..line_len)` to a
 * 1-based UTF-8 byte column. Clamps safely at end of line. */
size_t say_lsp_utf16_to_byte_col(const char *line, size_t line_len, size_t utf16_col_0based);

/* Parse a single Content-Length header value (strict: digits only, >0, <= cap).
 * Returns false on malformed or out-of-range values. */
bool say_lsp_parse_content_length(const char *val, size_t *out_len);

/* Run the LSP JSON-RPC 2.0 loop reading from `in` and writing to `out`.
 * Returns process exit code (0 after clean shutdown+exit, 1 otherwise). */
int say_lsp_run(FILE *in, FILE *out);

#endif /* SAY_LSP_H */
