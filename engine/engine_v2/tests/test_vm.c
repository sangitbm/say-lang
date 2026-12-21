#include "../src/say_vm.h"
#include "../src/say_chunk.h"
#include "../src/say_compiler.h"
#include "../src/say_lexer.h"
#include "../src/say_parser.h"

/* Always executes even with -DNDEBUG */
static int g_failures = 0;
static int g_passed = 0;
#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        g_failures++; \
    } else { \
        g_passed++; \
    } \
} while (0)

static char *read_file_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)say_xmalloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static bool run_snippet(const char *src, SayVM *vm, ErrorContext *err, char *out_buf, size_t out_sz) {
    FILE *tmp = tmpfile();
    if (!tmp) return false;
    vm->out = tmp;
    bool ok = say_vm_run_source(vm, "<test>", src, strlen(src));
    fflush(tmp);
    fseek(tmp, 0, SEEK_SET);
    size_t n = fread(out_buf, 1, out_sz - 1, tmp);
    out_buf[n] = '\0';
    fclose(tmp);
    (void)err;
    return ok;
}

static void test_arithmetic_and_logic(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "show 2 + 3 * 4\n"
        "show 10 whole divide 3\n"
        "show 10 mod 3\n"
        "show 2 power 10\n"
        "show 5 & 3\n"
        "show 5 | 2\n"
        "show 5 ^ 3\n"
        "show yes and no\n"
        "show yes or no\n"
        "show not no\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strcmp(out, "14\n3\n1\n1024\n1\n7\n6\nno\nyes\nyes\n") == 0);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_strings_and_interpolation(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "set name = \"Say\"\n"
        "set price = 1500\n"
        "show \"{name} costs Rs. {price}!\"\n"
        "show upper \"hello\"\n"
        "show join (split \"a,b,c\" by \",\") with \"-\"\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strcmp(out, "Say costs Rs. 1500!\nHELLO\na-b-c\n") == 0);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_lists_maps_and_slicing(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "set nums = [3, 1, 2, 1]\n"
        "add 4 to nums\n"
        "show sort unique nums\n"
        "show nums[1..3]\n"
        "show sum of nums\n"
        "set person = {\"name\": \"Ram\", \"age\": 22}\n"
        "show person[\"name\"]\n"
        "show person.age\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strcmp(out, "[1, 2, 3, 4]\n[1, 2]\n11\nRam\n22\n") == 0);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_tasks_defaults_and_recursion(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "define task greet(who, punct = \"!\"):\n"
        "    give back \"Hi {who}{punct}\"\n"
        "show greet(\"Sita\")\n"
        "show greet(\"Hari\", \"?\")\n"
        "define task fib(n):\n"
        "    if n is at most 1:\n"
        "        give back n\n"
        "    give back fib(n - 1) + fib(n - 2)\n"
        "show fib(10)\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strcmp(out, "Hi Sita!\nHi Hari?\n55\n") == 0);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_keep_and_try_always(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "keep PI = 3.14\n"
        "try:\n"
        "    set PI = 9\n"
        "if it fails as reason:\n"
        "    show \"caught: {reason}\"\n"
        "always:\n"
        "    show \"done\"\n"
        "show PI\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strstr(out, "caught: Cannot change constant 'PI'") != NULL);
    CHECK(strstr(out, "done\n3.14\n") != NULL);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_blueprints_and_inheritance(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[4096];
    const char *src =
        "define blueprint Animal(name):\n"
        "    define task speak():\n"
        "        give back \"{my.name} makes a sound\"\n"
        "define blueprint Dog(name) from Animal:\n"
        "    define task bark():\n"
        "        give back \"{my.name} barks\"\n"
        "set d = new Dog(\"Kalu\")\n"
        "show d.speak()\n"
        "show d.bark()\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strcmp(out, "Kalu makes a sound\nKalu barks\n") == 0);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_safe_step_limit(void) {
    ErrorContext err; say_err_init(&err);
    err.suppress_output = true;
    SayVM vm; say_vm_init(&vm, &err);
    vm.safe_mode = true;
    vm.step_limit = 500;
    char out[1024];
    const char *src =
        "set i = 0\n"
        "while yes:\n"
        "    set i += 1\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(!ok);
    CHECK(strstr(err.last_error, "Step limit exceeded") != NULL);
    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_deep_iterative_gc(void) {
    /* 10,000-deep nested ObjList: would overflow C stack if GC mark were recursive */
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);

    ObjList *cur = say_list_new(&vm);
    say_gc_push_temp(&vm.gc, val_obj((Obj *)cur));
    for (int i = 0; i < 10000; i++) {
        ObjList *next = say_list_new(&vm);
        say_list_push(&vm, cur, val_obj((Obj *)next));
        cur = next;
    }
    say_gc_collect(&vm);
    CHECK(vm.gc.collections > 0);
    say_gc_pop_temp(&vm.gc, 1);
    say_gc_collect(&vm);

    say_vm_free(&vm);
    say_err_free(&err);
}

static void test_example_file(const char *path) {
    size_t len = 0;
    char *src = read_file_all(path, &len);
    CHECK(src != NULL);
    if (!src) return;

    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    FILE *tmp = tmpfile();
    vm.out = tmp;
    bool ok = say_vm_run_source(&vm, path, src, len);
    if (!ok) {
        fprintf(stderr, "Example failed: %s\n", path);
    }
    CHECK(ok);
    CHECK(vm.checks_failed == 0);
    if (tmp) fclose(tmp);
    say_vm_free(&vm);
    say_err_free(&err);
    free(src);
}

static bool dir_has_hello(const char *dir) {
    char path[512];
    int n = snprintf(path, sizeof(path), "%s/hello.say", dir);
    if (n <= 0 || (size_t)n >= sizeof(path)) return false;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static const char *resolve_examples_dir(int argc, char **argv, char *buf, size_t sz) {
    if (argc >= 2 && argv[1] && argv[1][0] != '\0') return argv[1];
    if (dir_has_hello("../examples")) return "../examples";
    if (dir_has_hello("examples")) return "examples";
    if (dir_has_hello("engine/examples")) return "engine/examples";
    /* Try relative to __FILE__ (engine_v2/tests/test_vm.c -> ../../examples) */
    const char *this_file = __FILE__;
    const char *slash = strrchr(this_file, '/');
    const char *bslash = strrchr(this_file, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) {
        size_t dlen = (size_t)(slash - this_file);
        if (dlen + 24 < sz) {
            memcpy(buf, this_file, dlen);
            snprintf(buf + dlen, sz - dlen, "/../../examples");
            if (dir_has_hello(buf)) return buf;
        }
    }
    return "../examples";
}

static void test_example_in_dir(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    test_example_file(path);
}

static void test_check_source_text_and_summary(void) {
    ErrorContext err; say_err_init(&err);
    SayVM vm; say_vm_init(&vm, &err);
    char out[1024];
    const char *src =
        "check (2 + 3) equals 5\n"
        "check (1 + 1) equals 2\n";
    bool ok = run_snippet(src, &vm, &err, out, sizeof(out));
    CHECK(ok);
    CHECK(strstr(out, "PASS  (2 + 3) equals 5\n") != NULL);
    CHECK(strstr(out, "PASS  (1 + 1) equals 2\n") != NULL);
    CHECK(strstr(out, "\nChecks: 2/2 passed\n") != NULL);
    say_vm_free(&vm);
    say_err_free(&err);
}

int main(int argc, char **argv) {
    test_arithmetic_and_logic();
    test_strings_and_interpolation();
    test_lists_maps_and_slicing();
    test_tasks_defaults_and_recursion();
    test_keep_and_try_always();
    test_blueprints_and_inheritance();
    test_safe_step_limit();
    test_deep_iterative_gc();
    test_check_source_text_and_summary();

    char ex_buf[512];
    const char *ex_dir = resolve_examples_dir(argc, argv, ex_buf, sizeof(ex_buf));
    test_example_in_dir(ex_dir, "hello.say");
    test_example_in_dir(ex_dir, "v02_demo.say");
    test_example_in_dir(ex_dir, "v03_demo.say");
    test_example_in_dir(ex_dir, "operators_demo.say");

    if (g_failures > 0) {
        fprintf(stderr, "test_vm: %d failed, %d passed\n", g_failures, g_passed);
        return 1;
    }
    printf("test_vm: ALL %d CHECKS PASSED\n", g_passed);
    return 0;
}
