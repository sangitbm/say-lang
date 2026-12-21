#include "../src/say_lexer.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_contextual_identifiers(void) {
    const char *code =
        "set back = 1\n"
        "set to = 2\n"
        "set in = 3\n"
        "set as = 4\n"
        "set save = 5\n"
        "set on = 6\n"
        "set get = 7\n"
        "set post = 8\n"
        "set port = 9\n"
        "set max = 10\n"
        "set has = 11\n"
        "set new = 12\n";
    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "ctx.say", code, strlen(code));
    TokenList toks;
    bool ok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(ok);
    CHECK(!err.had_error);
    size_t ident_count = 0;
    for (size_t i = 0; i + 1 < toks.count; i++) {
        if (toks.items[i].kind == TOK_KW_SET) {
            CHECK(toks.items[i + 1].kind == TOK_IDENT);
            ident_count++;
        }
    }
    CHECK(ident_count == 12);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_contextual_identifiers\n");
}

static void test_indent_dedent_and_multiline(void) {
    const char *code =
        "keep items = [\n"
        "    { id: 1, name: \"Linen\" },\n"
        "    { id: 2, name: \"Denim\" }\n"
        "]\n"
        "define task f(x):\n"
        "    if x equals 1:\n"
        "        give back yes\n"
        "show \"done\"\n";
    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "ml.say", code, strlen(code));
    TokenList toks;
    bool ok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(ok);
    int indents = 0, dedents = 0;
    for (size_t i = 0; i < toks.count; i++) {
        if (toks.items[i].kind == TOK_INDENT) indents++;
        if (toks.items[i].kind == TOK_DEDENT) dedents++;
    }
    CHECK(indents == 2 && dedents == 2);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_indent_dedent_and_multiline\n");
}

static void test_interpolation_and_escapes(void) {
    const char *code = "show \"Hi {user}, link: <a href=\\\"/api\\\">ok</a>\"\n";
    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "interp.say", code, strlen(code));
    TokenList toks;
    bool ok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(ok);
    bool saw_start = false, saw_end = false, saw_unescaped_quote = false;
    for (size_t i = 0; i < toks.count; i++) {
        if (toks.items[i].kind == TOK_INTERP_START) saw_start = true;
        if (toks.items[i].kind == TOK_INTERP_END) saw_end = true;
        if (toks.items[i].kind == TOK_STR_PART && toks.items[i].text &&
            strstr(toks.items[i].text, "href=\"/api\"") != NULL) {
            saw_unescaped_quote = true;
        }
    }
    CHECK(saw_start && saw_end && saw_unescaped_quote);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_interpolation_and_escapes\n");
}

static void test_trojan_source_rejected(void) {
    const char *code = "set x = 1\nset y = \"\xE2\x80\xAE" "admin\"\n";
    ErrorContext err;
    say_err_init(&err);
    err.suppress_output = true;
    uint16_t fid = say_err_add_file(&err, "trojan.say", code, strlen(code));
    TokenList toks;
    bool ok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(!ok);
    CHECK(err.had_error);
    CHECK(strstr(err.last_error, "U+202E") != NULL);
    say_err_free(&err);
    printf("PASS test_trojan_source_rejected\n");
}

static void test_long_line_error_window(void) {
    size_t len = 200000;
    char *big = (char *)say_xmalloc(len + 16);
    memset(big, 'a', len);
    big[100000] = '@';
    big[len] = '\n';
    big[len + 1] = '\0';

    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "long.say", big, len + 1);
    TokenList toks;
    fprintf(stderr, "--- Checking 200k-char line windowing ---");
    bool ok = say_lex(&err, fid, big, len + 1, &toks);
    CHECK(!ok);
    CHECK(err.had_error);
    say_err_free(&err);
    free(big);
    printf("PASS test_long_line_error_window\n");
}

static void test_lex_file(const char *path) {
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)say_xmalloc((size_t)sz + 1);
    size_t rd = fread(buf, 1, (size_t)sz, f);
    buf[rd] = '\0';
    fclose(f);

    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, path, buf, rd);
    TokenList toks;
    bool ok = say_lex(&err, fid, buf, rd, &toks);
    CHECK(ok && !err.had_error);
    printf("PASS lex %-34s (%zu tokens)\n", path, toks.count);
    say_tokens_free(&toks);
    say_err_free(&err);
    free(buf);
}

int main(int argc, char **argv) {
    test_contextual_identifiers();
    test_indent_dedent_and_multiline();
    test_interpolation_and_escapes();
    test_trojan_source_rejected();
    test_long_line_error_window();
    for (int i = 1; i < argc; i++) {
        test_lex_file(argv[i]);
    }
    printf("All Step 1 lexer tests passed!\n");
    return 0;
}
