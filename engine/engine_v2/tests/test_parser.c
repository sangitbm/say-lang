#include "../src/say_parser.h"

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_contextual_names_parse(void) {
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
        "set new = 12\n"
        "show back + to + port\n";
    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "ctx.say", code, strlen(code));
    TokenList toks;
    bool lok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(lok);
    AstProgram prog;
    bool pok = say_parse(&err, &toks, NULL, &prog);
    CHECK(pok);
    CHECK(prog.count == 13);
    say_ast_program_free(&prog);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_contextual_names_parse\n");
}

static void test_depth_limit_rejected(void) {
    char code[256];
    size_t pos = 0;
    for (int i = 0; i < 80; i++) code[pos++] = '(';
    code[pos++] = '1';
    for (int i = 0; i < 80; i++) code[pos++] = ')';
    code[pos++] = '\n';
    code[pos] = '\0';

    ErrorContext err;
    say_err_init(&err);
    err.suppress_output = true;
    uint16_t fid = say_err_add_file(&err, "deep.say", code, pos);
    TokenList toks;
    bool lok = say_lex(&err, fid, code, pos, &toks);
    CHECK(lok);
    AstProgram prog;
    bool pok = say_parse(&err, &toks, NULL, &prog);
    CHECK(!pok);
    CHECK(err.had_error);
    CHECK(strstr(err.last_error, "depth") != NULL);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_depth_limit_rejected\n");
}

static void test_ast_printer(void) {
    const char *code = "set x = 1 + 2 * 3\nshow \"val={x}\"\n";
    ErrorContext err;
    say_err_init(&err);
    uint16_t fid = say_err_add_file(&err, "print.say", code, strlen(code));
    TokenList toks;
    bool lok = say_lex(&err, fid, code, strlen(code), &toks);
    CHECK(lok);
    AstProgram prog;
    bool pok = say_parse(&err, &toks, NULL, &prog);
    CHECK(pok);
    CHECK(prog.count == 2);
    Expr *rhs = prog.stmts[0]->as.set.value;
    CHECK(rhs->kind == EXPR_BINARY && strcmp(rhs->as.binary.op, "+") == 0);
    CHECK(rhs->as.binary.right->kind == EXPR_BINARY && strcmp(rhs->as.binary.right->as.binary.op, "*") == 0);
    say_ast_print(&prog, stdout);
    say_ast_program_free(&prog);
    say_tokens_free(&toks);
    say_err_free(&err);
    printf("PASS test_ast_printer\n");
}

static void test_parse_file(const char *path) {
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
    bool lok = say_lex(&err, fid, buf, rd, &toks);
    CHECK(lok);
    AstProgram prog;
    bool pok = say_parse(&err, &toks, NULL, &prog);
    CHECK(pok);
    printf("PASS parse %-34s (%zu stmts, %zu arena bytes)\n",
           path, prog.count, prog.arena.total_bytes);
    say_ast_program_free(&prog);
    say_tokens_free(&toks);
    say_err_free(&err);
    free(buf);
}

int main(int argc, char **argv) {
    test_contextual_names_parse();
    test_depth_limit_rejected();
    test_ast_printer();
    for (int i = 1; i < argc; i++) {
        test_parse_file(argv[i]);
    }
    printf("All Step 2 parser tests passed!\n");
    return 0;
}
