#include "../src/say_check.h"
#include "../src/say_lexer.h"
#include "../src/say_parser.h"
#include <stdio.h>
#include <stdlib.h>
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

static bool run_check_src(const char *src, bool strict, SayCheckResult *out) {
    memset(out, 0, sizeof(*out));
    ErrorContext err;
    say_err_init(&err);
    err.suppress_output = true;
    uint16_t fid = say_err_add_file(&err, "<test>", src, strlen(src));

    TokenList toks;
    bool lex_ok = say_lex(&err, fid, src, strlen(src), &toks);
    if (!lex_ok) {
        fprintf(stderr, "  lex error: %s\n", err.last_error);
        say_tokens_free(&toks);
        say_err_free(&err);
        return false;
    }

    AstProgram prog;
    bool parse_ok = say_parse(&err, &toks, NULL, &prog);
    if (!parse_ok) {
        fprintf(stderr, "  parse error: %s\n", err.last_error);
        say_ast_program_free(&prog);
        say_tokens_free(&toks);
        say_err_free(&err);
        return false;
    }

    SayCheckOptions opts = { .strict = strict, .json_out = false, .print_diags = false };
    bool ok = say_check_program(&prog, "<test>", &err, &opts, out);

    say_ast_program_free(&prog);
    say_tokens_free(&toks);
    say_err_free(&err);
    return ok;
}

static bool has_diag_containing(const SayCheckResult *res, const char *needle) {
    for (size_t i = 0; i < res->diag_count; i++) {
        if (res->diags[i].message && strstr(res->diags[i].message, needle)) {
            return true;
        }
        if (res->diags[i].hint && strstr(res->diags[i].hint, needle)) {
            return true;
        }
    }
    return false;
}

static const SaySymbol *find_sym(const SayCheckResult *res, const char *name) {
    size_t n = strlen(name);
    for (size_t i = 0; i < res->sym_count; i++) {
        if (res->symbols[i].name_len == n &&
            memcmp(res->symbols[i].name, name, n) == 0) {
            return &res->symbols[i];
        }
    }
    return NULL;
}

static void test_non_strict_annotations_only(void) {
    /* Unannotated dynamic code passes in non-strict mode */
    SayCheckResult r;
    const char *dyn =
        "set x = 42\n"
        "set x = \"now text\"\n"
        "show x\n";
    bool ok = run_check_src(dyn, false, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);

    /* Definite annotation mismatch fails in non-strict mode */
    const char *bad =
        "set count: number = \"oops\"\n";
    ok = run_check_src(bad, false, &r);
    CHECK(!ok);
    CHECK(r.error_count >= 1);
    say_check_result_free(&r);

    /* Matching annotation passes */
    const char *good =
        "set count: number = 10\n"
        "keep label: text = \"hello\"\n"
        "set m: map of text to number = {\"a\": 1}\n";
    ok = run_check_src(good, false, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);
}

static void test_strict_inference_and_mismatches(void) {
    SayCheckResult r;
    const char *bad_assign =
        "set count = 42\n"
        "set count = \"nope\"\n";
    bool ok = run_check_src(bad_assign, true, &r);
    CHECK(!ok);
    CHECK(r.error_count >= 1);
    say_check_result_free(&r);

    const char *good_infer =
        "define task double(n):\n"
        "    give back n * 2\n"
        "set x = double(5)\n"
        "set nums = [1, 2, 3]\n"
        "set scores = {\"alice\": 10}\n";
    ok = run_check_src(good_infer, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    const SaySymbol *sx = find_sym(&r, "x");
    CHECK(sx != NULL);
    CHECK(sx && sx->type && sx->type->kind == TY_NUMBER);
    say_check_result_free(&r);
}

static void test_generics_and_blueprint_collision(void) {
    SayCheckResult r;
    const char *gen_ok =
        "define task first_item(items: list of T) -> maybe T:\n"
        "    if length(items) is greater than 0:\n"
        "        give back items[0]\n"
        "    give back nothing\n"
        "set a = first_item([1, 2, 3])\n"
        "set b = first_item([\"x\", \"y\"])\n";
    bool ok = run_check_src(gen_ok, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    const SaySymbol *sa = find_sym(&r, "a");
    CHECK(sa && sa->type && sa->type->kind == TY_MAYBE &&
          sa->type->as.maybe.inner && sa->type->as.maybe.inner->kind == TY_NUMBER);
    const SaySymbol *sb = find_sym(&r, "b");
    CHECK(sb && sb->type && sb->type->kind == TY_MAYBE &&
          sb->type->as.maybe.inner && sb->type->as.maybe.inner->kind == TY_TEXT);
    say_check_result_free(&r);

    /* Single uppercase letter blueprint name collides with generic type param */
    const char *collision =
        "define blueprint T(x):\n"
        "    define task get():\n"
        "        give back x\n"
        "define task wrap(items: list of T) -> list of T:\n"
        "    give back items\n";
    ok = run_check_src(collision, false, &r);
    CHECK(!ok);
    CHECK(r.error_count >= 1);
    CHECK(has_diag_containing(&r, "blueprint") || has_diag_containing(&r, "type parameter"));
    say_check_result_free(&r);
}

static void test_maybe_narrowing(void) {
    SayCheckResult r;
    /* Safe narrowing with `is not nothing` */
    const char *narrow_ok =
        "define task greet(name: maybe text) -> text:\n"
        "    if name is not nothing:\n"
        "        give back name + \"!\"\n"
        "    give back \"hi\"\n";
    bool ok = run_check_src(narrow_ok, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);

    /* Safe narrowing with early return `if name is nothing: give back ...` */
    const char *early_ok =
        "define task greet2(name: maybe text) -> text:\n"
        "    if name is nothing:\n"
        "        give back \"hi\"\n"
        "    give back name + \"!\"\n";
    ok = run_check_src(early_ok, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);

    /* Unchecked maybe arithmetic/concat rejected in --strict */
    const char *unchecked =
        "define task bad_add(n: maybe number) -> number:\n"
        "    give back n + 1\n";
    ok = run_check_src(unchecked, true, &r);
    CHECK(!ok);
    CHECK(r.error_count >= 1);
    say_check_result_free(&r);
}

static void test_or_error_handling(void) {
    SayCheckResult r;
    /* Unhandled `or error` rejected in --strict */
    const char *unhandled =
        "define task risky(x: number) -> number or error:\n"
        "    if x equals 0:\n"
        "        fail \"zero\"\n"
        "    give back 10 / x\n"
        "define task caller() -> number:\n"
        "    set v = risky(2)\n"
        "    give back v\n";
    bool ok = run_check_src(unhandled, true, &r);
    CHECK(!ok);
    CHECK(r.error_count >= 1);
    CHECK(has_diag_containing(&r, "fail") || has_diag_containing(&r, "error"));
    say_check_result_free(&r);

    /* Propagated via `-> ... or error` accepted */
    const char *propagated =
        "define task risky(x: number) -> number or error:\n"
        "    if x equals 0:\n"
        "        fail \"zero\"\n"
        "    give back 10 / x\n"
        "define task caller() -> number or error:\n"
        "    set v = risky(2)\n"
        "    give back v\n";
    ok = run_check_src(propagated, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);

    /* Handled with `try: ... if it fails as reason:` accepted */
    const char *handled =
        "define task risky(x: number) -> number or error:\n"
        "    if x equals 0:\n"
        "        fail \"zero\"\n"
        "    give back 10 / x\n"
        "define task caller() -> number:\n"
        "    set v = 0\n"
        "    try:\n"
        "        set v = risky(2)\n"
        "    if it fails as reason:\n"
        "        set v = -1\n"
        "    give back v\n";
    ok = run_check_src(handled, true, &r);
    CHECK(ok);
    CHECK(r.error_count == 0);
    say_check_result_free(&r);
}

static void test_symbol_index_and_json(void) {
    SayCheckResult r;
    const char *src =
        "define task add(a: number, b: number) -> number:\n"
        "    give back a + b\n"
        "set total = add(1, 2)\n";
    bool ok = run_check_src(src, true, &r);
    CHECK(ok);
    CHECK(r.sym_count >= 2);
    CHECK(r.ref_count >= 1);
    CHECK(find_sym(&r, "add") != NULL);
    CHECK(find_sym(&r, "total") != NULL);

    /* Ensure JSON output doesn't crash and emits valid array delimiters */
    FILE *tmp = tmpfile();
    CHECK(tmp != NULL);
    if (tmp) {
        say_check_print_diags_json(&r, tmp);
        long sz = ftell(tmp);
        CHECK(sz >= 2);
        fclose(tmp);
    }
    say_check_result_free(&r);
}

int main(void) {
    test_non_strict_annotations_only();
    test_strict_inference_and_mismatches();
    test_generics_and_blueprint_collision();
    test_maybe_narrowing();
    test_or_error_handling();
    test_symbol_index_and_json();
    printf("test_check: %d/%d passed\n", g_passed, g_passed + g_failed);
    return g_failed == 0 ? 0 : 1;
}
