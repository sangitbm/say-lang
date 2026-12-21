#include "../lsp/say_lsp.h"
#include <stdio.h>
#include <string.h>

static int g_passed = 0;
static int g_failed = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failed++; \
    } else { \
        g_passed++; \
    } \
} while (0)

static void test_utf16_roundtrip(void) {
    /* ASCII */
    const char *ascii = "set x = 42";
    size_t al = strlen(ascii);
    CHECK(say_lsp_byte_col_to_utf16(ascii, al, 1) == 0);
    CHECK(say_lsp_byte_col_to_utf16(ascii, al, 5) == 4);
    CHECK(say_lsp_utf16_to_byte_col(ascii, al, 0) == 1);
    CHECK(say_lsp_utf16_to_byte_col(ascii, al, 4) == 5);

    /* Nepali "नमस्ते" = न(3)+म(3)+स(3)+्(3)+त(3)+े(3) = 18 UTF-8 bytes, 6 UTF-16 code units */
    const char *nep = "set s = \"\xE0\xA4\xA8\xE0\xA4\xAE\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xA4\xE0\xA5\x87\" ok";
    size_t nl = strlen(nep);
    /* Byte col of opening quote is 10 (9 bytes before it: `set s = "`).
     * Closing quote is at byte offset 9 + 1 + 18 = 28 -> 1-based byte col 29.
     * In UTF-16: 9 + 1 + 6 = 16 -> 0-based UTF-16 offset 16. */
    size_t quote_close_byte1 = 29;
    size_t u16 = say_lsp_byte_col_to_utf16(nep, nl, quote_close_byte1);
    CHECK(u16 == 16);
    CHECK(say_lsp_utf16_to_byte_col(nep, nl, u16) == quote_close_byte1);

    /* Every valid char boundary roundtrips cleanly */
    size_t ok_byte1 = 31; /* 'o' in "ok" */
    size_t ok_u16 = say_lsp_byte_col_to_utf16(nep, nl, ok_byte1);
    CHECK(ok_u16 == 18);
    CHECK(say_lsp_utf16_to_byte_col(nep, nl, ok_u16) == ok_byte1);

    /* 4-byte UTF-8 emoji U+1F600 😀 = 4 bytes, 2 UTF-16 surrogate units */
    const char *emo = "\xF0\x9F\x98\x80" "x";
    size_t el = strlen(emo);
    CHECK(say_lsp_byte_col_to_utf16(emo, el, 1) == 0);
    CHECK(say_lsp_byte_col_to_utf16(emo, el, 5) == 2);
    CHECK(say_lsp_utf16_to_byte_col(emo, el, 2) == 5);
}

static void test_content_length_validation(void) {
    size_t n = 0;
    CHECK(say_lsp_parse_content_length("42", &n) && n == 42);
    CHECK(say_lsp_parse_content_length("  128  ", &n) && n == 128);
    CHECK(say_lsp_parse_content_length("8388608", &n) && n == SAY_LSP_MAX_MSG_BYTES);

    CHECK(!say_lsp_parse_content_length("0", &n));
    CHECK(!say_lsp_parse_content_length("-5", &n));
    CHECK(!say_lsp_parse_content_length("abc", &n));
    CHECK(!say_lsp_parse_content_length("12abc", &n));
    CHECK(!say_lsp_parse_content_length("", &n));
    CHECK(!say_lsp_parse_content_length("8388609", &n));
    CHECK(!say_lsp_parse_content_length("999999999999999999999", &n));
}

int main(void) {
    test_utf16_roundtrip();
    test_content_length_validation();
    printf("test_lsp_utf16: %d/%d passed\n", g_passed, g_passed + g_failed);
    return g_failed == 0 ? 0 : 1;
}
