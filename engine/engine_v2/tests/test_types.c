#include "../src/say_types.h"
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

static bool roundtrip(SayArena *a, const char *in, const char *expected) {
    ErrorContext err; say_err_init(&err);
    err.suppress_output = true;
    SayType *t = NULL;
    bool ok = say_type_parse_str(a, in, strlen(in), (SourceSpan){0, 1, 1, 1}, &err, &t);
    say_err_free(&err);
    if (!ok || !t) return false;
    StrBuf sb; sb_init(&sb);
    say_type_format(t, &sb);
    bool eq = (strcmp(sb.data ? sb.data : "", expected) == 0);
    if (!eq) {
        fprintf(stderr, "roundtrip mismatch for '%s': got '%s', exp '%s'\n",
                in, sb.data ? sb.data : "", expected);
    }
    sb_free(&sb);
    return eq;
}

static void test_type_parsing_and_formatting(void) {
    SayArena a; say_arena_init(&a, 4096);
    CHECK(roundtrip(&a, "number", "number"));
    CHECK(roundtrip(&a, "text", "text"));
    CHECK(roundtrip(&a, "bool", "bool"));
    CHECK(roundtrip(&a, "nothing", "nothing"));
    CHECK(roundtrip(&a, "any", "any"));
    CHECK(roundtrip(&a, "list of number", "list of number"));
    CHECK(roundtrip(&a, "map of text to number", "map of text to number"));
    CHECK(roundtrip(&a, "maybe Person", "maybe Person"));
    CHECK(roundtrip(&a, "number or error", "number or error"));
    CHECK(roundtrip(&a, "list of maybe T", "list of maybe T"));
    CHECK(roundtrip(&a, "map of K to list of V", "map of K to list of V"));
    CHECK(roundtrip(&a, "maybe text or error", "maybe text or error"));

    /* Single uppercase letter => TY_PARAM; multi-char => TY_INSTANCE */
    ErrorContext err; say_err_init(&err);
    err.suppress_output = true;
    SayType *tp = NULL, *inst = NULL;
    CHECK(say_type_parse_str(&a, "T", 1, (SourceSpan){0, 1, 1, 1}, &err, &tp));
    CHECK(tp && tp->kind == TY_PARAM);
    CHECK(say_type_parse_str(&a, "Person", 6, (SourceSpan){0, 1, 1, 1}, &err, &inst));
    CHECK(inst && inst->kind == TY_INSTANCE);
    CHECK(say_type_is_generic_param_name("K", 1));
    CHECK(!say_type_is_generic_param_name("Key", 3));
    CHECK(!say_type_is_generic_param_name("t", 1));

    /* Compatibility rules */
    SayType *num = say_type_prim(&a, TY_NUMBER);
    SayType *txt = say_type_prim(&a, TY_TEXT);
    SayType *mnum = say_type_maybe(&a, num);
    SayType *noth = say_type_prim(&a, TY_NOTHING);
    CHECK(say_type_compatible(mnum, num, true));
    CHECK(say_type_compatible(mnum, noth, true));
    CHECK(!say_type_compatible(num, mnum, true));   /* strict rejects maybe T -> T */
    CHECK(say_type_compatible(num, mnum, false));   /* non-strict permissive */
    CHECK(!say_type_compatible(num, txt, true));

    /* Depth limit rejection */
    StrBuf deep; sb_init(&deep);
    for (int i = 0; i < 40; i++) sb_append_s(&deep, "maybe ");
    sb_append_s(&deep, "number");
    SayType *dt = NULL;
    say_err_reset(&err);
    CHECK(!say_type_parse_str(&a, deep.data, deep.len, (SourceSpan){0, 1, 1, 1}, &err, &dt));
    sb_free(&deep);

    /* Reject malformed `or` without `error` */
    say_err_reset(&err);
    CHECK(!say_type_parse_str(&a, "number or text", 14, (SourceSpan){0, 1, 1, 1}, &err, &dt));

    say_err_free(&err);
    say_arena_free(&a);
}

static bool parse_src(const char *src, bool suppress_err, AstProgram *out) {
    ErrorContext err; say_err_init(&err);
    err.suppress_output = suppress_err;
    uint16_t fid = say_err_add_file(&err, "<test>", src, strlen(src));
    TokenList tl;
    bool ok = say_lex(&err, fid, src, strlen(src), &tl);
    if (ok) {
        ok = say_parse(&err, &tl, NULL, out);
        say_tokens_free(&tl);
    }
    say_err_free(&err);
    return ok;
}

static void test_annotated_set_keep_and_task(void) {
    AstProgram prog;
    const char *good =
        "set m: map of text to number = {}\n"
        "keep user: maybe Person = nothing\n"
        "set plain to 42\n"
        "define task first_item(items: list of T) -> maybe T:\n"
        "    if length of items equals 0:\n"
        "        give back nothing\n"
        "    give back items[0]\n"
        "define task load(path: text) -> text or error:\n"
        "    give back \"ok\"\n";
    CHECK(parse_src(good, false, &prog));
    if (prog.count >= 5) {
        CHECK(prog.stmts[0]->kind == STMT_SET);
        CHECK(prog.stmts[0]->as.set.type_ann != NULL);
        CHECK(strcmp(prog.stmts[0]->as.set.type_ann, "map of text to number") == 0);
        CHECK(prog.stmts[1]->kind == STMT_KEEP);
        CHECK(prog.stmts[1]->as.keep.type_ann != NULL);
        CHECK(strcmp(prog.stmts[1]->as.keep.type_ann, "maybe Person") == 0);
        CHECK(prog.stmts[2]->kind == STMT_SET);
        CHECK(prog.stmts[2]->as.set.type_ann == NULL);
        CHECK(prog.stmts[3]->kind == STMT_TASK_DEF);
        CHECK(strcmp(prog.stmts[3]->as.task_def.params[0].type_ann, "list of T") == 0);
        CHECK(strcmp(prog.stmts[3]->as.task_def.ret_type, "maybe T") == 0);
        CHECK(prog.stmts[4]->kind == STMT_TASK_DEF);
        CHECK(strcmp(prog.stmts[4]->as.task_def.ret_type, "text or error") == 0);
    }
    say_ast_program_free(&prog);

    /* Rule 1: `set m: map of text to number to {}` MUST be rejected (must use `=`) */
    AstProgram bad_prog;
    const char *bad = "set m: map of text to number to {}\n";
    CHECK(!parse_src(bad, true, &bad_prog));
    say_ast_program_free(&bad_prog);

    AstProgram bad_keep;
    const char *badk = "keep x: number to 5\n";
    CHECK(!parse_src(badk, true, &bad_keep));
    say_ast_program_free(&bad_keep);
}

int main(void) {
    test_type_parsing_and_formatting();
    test_annotated_set_keep_and_task();
    if (g_failed > 0) {
        fprintf(stderr, "test_types: %d failed, %d passed\n", g_failed, g_passed);
        return 1;
    }
    printf("test_types: ALL %d CHECKS PASSED\n", g_passed);
    return 0;
}
