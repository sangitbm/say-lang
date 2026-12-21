#include "say_vm.h"
#include "say_error.h"
#include "say_stdlib.h"
#include "say_check.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define main_mkdir(p) _mkdir(p)
#else
#include <sys/stat.h>
#include <sys/types.h>
#define main_mkdir(p) mkdir(p, 0755)
#endif

#define SAY_VERSION "0.7.0"

static char *read_entire_file(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz < 0) { fclose(f); return NULL; }
    fseek(f, 0, SEEK_SET);
    char *buf = (char *)say_xmalloc((size_t)sz + 1);
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    if (out_len) *out_len = got;
    return buf;
}

static void print_help(void) {
    printf("Say " SAY_VERSION " - Simple, Short, Standalone Programming Language (VM engine)\n\n");
    printf("Commands:\n");
    printf("  say                    Start the interactive say> prompt\n");
    printf("  say run <file.say>     Run a Say file\n");
    printf("  say test <file.say>    Run the checks in a Say file\n");
    printf("  say step <file.say>    Step through a Say file line by line\n");
    printf("  say check <file.say>   Check types (add --strict for full checking, --json for tools)\n");
    printf("  say learn              Open 10 short interactive Say lessons\n");
    printf("  say new <app-name>     Create a new Say project folder\n");
    printf("  say --version          Show the installed Say version\n\n");
    printf("Sandbox (--safe blocks files, env and network unless granted):\n");
    printf("  --safe                 Run an untrusted script in the sandbox\n");
    printf("  --allow-read=<dir>     Allow reading files inside <dir> only\n");
    printf("  --allow-write=<dir>    Allow writing files inside <dir> only\n");
    printf("  --allow-env=<KEY>      Allow reading the environment variable KEY only\n");
    printf("  --allow-net            Allow the HTTP server to bind\n");
    printf("  --allow-read / --allow-write / --allow-env   (no value) grant everything\n");
    printf("  --step-limit <N>       Max VM instructions in --safe mode\n");
}

static int run_learn(void) {
    static const char *titles[10] = {
        "1/10: Variables & Constants (set / keep)",
        "2/10: Math & Expressions",
        "3/10: Strings & Interpolation",
        "4/10: Lists & Maps",
        "5/10: Conditionals (if / otherwise)",
        "6/10: Loops (repeat / for each)",
        "7/10: Reusable Tasks (define task)",
        "8/10: Error Handling & Checks (try / check)",
        "9/10: Zero-Trust Sandbox (--safe)",
        "10/10: Security-First Passwords & HTTP"
    };
    static const char *lessons[10] = {
        "  set score = 10\n  keep app = \"Say\"\n  show \"{app}: {score}\"\n  -> Use `set` for values that change, `keep` for constants.",
        "  set total = (120 + 30) * 2\n  show total\n  -> Supports +, -, *, /, mod, power, sqrt, round, abs.",
        "  set user = \"Aarav\"\n  show \"Hello, {user}!\"\n  -> Put any variable or expression inside {braces} in double quotes.",
        "  keep items = [\n      { id: 1, name: \"Pen\", price: 50 },\n      { id: 2, name: \"Book\", price: 200 }\n  ]\n  show items[0].name\n  -> Lists and maps can be nested and span multiple lines.",
        "  set age = 20\n  if age is at least 18:\n      show \"Allowed\"\n  otherwise:\n      show \"Blocked\"\n  -> Indent blocks with 4 spaces.",
        "  repeat 3 times:\n      show \"Hi!\"\n  for each n in [1, 2, 3]:\n      show n * 10\n  -> Clean, readable loops with `stop` and `skip`.",
        "  define task greet(name):\n      give back \"Welcome, {name}!\"\n  show greet(\"Maya\")\n  -> Tasks return values with `give back`.",
        "  try:\n      set x = 10 / 0\n  if it fails as reason:\n      show \"Caught: {reason}\"\n  check (2 + 2) equals 4\n  -> `check` lets you test your code with `say test file.say`.",
        "  say --safe run untrusted.say\n  say --safe --allow-read=./data run script.say\n  -> `--safe` blocks file, env and network access by default.",
        "  set h = hash password \"secret123\"\n  check (verify password \"secret123\" against h) equals yes\n  on get \"/health\":\n      give back \"ok\"\n  serve on port 8080\n  -> Built-in PBKDF2-HMAC-SHA256 hashing and security-hardened HTTP."
    };
    printf("Say " SAY_VERSION " Interactive Lessons (10 short steps)\n");
    printf("Press Enter for the next lesson, or type q to exit.\n");
    for (int i = 0; i < 10; i++) {
        printf("\n--- %s ---\n%s\n", titles[i], lessons[i]);
        if (i < 9) {
            printf("\n[Enter = next, q = quit] > ");
            fflush(stdout);
            char buf[32] = {0};
            if (!fgets(buf, sizeof(buf), stdin)) break;
            if (buf[0] == 'q' || buf[0] == 'Q') break;
        }
    }
    printf("\nYou finished Say Learn! Next: try `say step examples/hello.say` or `say`.\n");
    return 0;
}

static bool write_text(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    fputs(text, f);
    fclose(f);
    return true;
}

static int scaffold_project(const char *name) {
    if (!name || !name[0] || strstr(name, "..") != NULL || strlen(name) > 200) {
        fprintf(stderr, "Say Error Coach: Invalid project name (empty, too long, or contains \"..\").\n");
        return 1;
    }
    char p[512];
    char text[1024];
    main_mkdir(name);
    const char *dirs[] = { "data", "server", "screens", "tests", NULL };
    for (int i = 0; dirs[i]; i++) {
        snprintf(p, sizeof(p), "%s/%s", name, dirs[i]);
        main_mkdir(p);
    }
    snprintf(p, sizeof(p), "%s/setup.say", name);
    snprintf(text, sizeof(text), "keep app_name = \"%s\"\nkeep version = \"0.1.0\"\n", name);
    bool ok = write_text(p, text);
    snprintf(p, sizeof(p), "%s/main.say", name);
    snprintf(text, sizeof(text), "# %s - Built with Say " SAY_VERSION "\nuse \"setup.say\"\nshow \"Welcome to {app_name} v{version}!\"\n", name);
    ok = write_text(p, text) && ok;
    snprintf(p, sizeof(p), "%s/tests/app_test.say", name);
    ok = write_text(p, "check (2 + 2) equals 4\n") && ok;
    if (!ok) {
        fprintf(stderr, "Say Error Coach: Could not create project files in \"%s\".\n", name);
        return 1;
    }
    printf("Created Say project \"%s/\"\n  Next: cd %s && say run main.say\n", name, name);
    return 0;
}

/* Interactive prompt: keeps one VM alive so variables and tasks persist between inputs.
   A line ending in ':' starts a block; keep typing indented lines and finish with an empty line. */
static int run_repl(SayVM *vm) {
    printf("Say " SAY_VERSION " Interactive REPL (type \"exit\" to quit, or \"run file.say\")\n");
    StrBuf block; sb_init(&block);
    char line[4096];
    int counter = 0;
    for (;;) {
        printf(block.len ? "...  " : "say> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        const char *t = line;
        while (*t == ' ' || *t == '\t') t++;

        if (block.len == 0) {
            if (strcmp(t, "exit") == 0 || strcmp(t, "quit") == 0) break;
            if (!t[0]) continue;
            if (strncmp(t, "run ", 4) == 0) {
                char fname[1024];
                snprintf(fname, sizeof(fname), "%s", t + 4);
                size_t fl = strlen(fname);
                if (fl >= 2 && fname[0] == '"' && fname[fl - 1] == '"') {
                    memmove(fname, fname + 1, fl - 2);
                    fname[fl - 2] = '\0';
                }
                SourceSpan none = {0, 0, 0, 0};
                if (!say_sandbox_can_read(vm, none, "run", fname)) continue;
                size_t flen = 0;
                char *src = read_entire_file(fname, &flen);
                if (!src) { fprintf(stderr, "Say Error Coach: Could not open \"%s\".\n", fname); continue; }
                say_vm_run_source(vm, fname, src, flen);
                free(src);
                continue;
            }
        }

        sb_append_n(&block, line, len);
        sb_append_n(&block, "\n", 1);
        bool opens_block = len > 0 && line[len - 1] == ':';
        bool in_block = block.len > len + 1 || opens_block;
        if (in_block && len > 0) continue; /* keep reading until an empty line */

        char name[32];
        snprintf(name, sizeof(name), "<say:%d>", ++counter);
        say_vm_run_source(vm, name, block.data, block.len);
        block.len = 0;
        if (block.data) block.data[0] = '\0';
    }
    sb_free(&block);
    printf("\n");
    return 0;
}

static int run_check_cmd(int argc, char **argv, int idx) {
    SayCheckOptions opts = { .strict = false, .json_out = false, .print_diags = true };
    const char *path = NULL;
    for (int i = idx; i < argc; i++) {
        if (strcmp(argv[i], "--strict") == 0) {
            opts.strict = true;
        } else if (strcmp(argv[i], "--json") == 0) {
            opts.json_out = true;
            opts.print_diags = false;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option for check: %s\n", argv[i]);
            return 1;
        } else {
            path = argv[i];
            break;
        }
    }
    if (!path) {
        fprintf(stderr, "Usage: say check [--strict] [--json] <file.say>\n");
        return 1;
    }

    ErrorContext err;
    say_err_init(&err);
    if (opts.json_out) err.suppress_output = true;

    SayCheckResult res;
    bool ok = say_check_file(path, &err, &opts, &res);
    if (opts.json_out) {
        say_check_print_diags_json(&res, stdout);
    } else if (ok && res.error_count == 0) {
        printf("Check passed: 0 errors (%zu symbols)\n", res.sym_count);
    }

    int rc = (ok && res.error_count == 0) ? 0 : 1;
    say_check_result_free(&res);
    say_err_free(&err);
    return rc;
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
            printf("say " SAY_VERSION "-vm\n");
            return 0;
        }
        if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
            print_help();
            return 0;
        }
        if (strcmp(argv[1], "learn") == 0) return run_learn();
        if (strcmp(argv[1], "check") == 0) return run_check_cmd(argc, argv, 2);
        if (strcmp(argv[1], "new") == 0) {
            if (argc < 3) { fprintf(stderr, "Usage: say new <app-name>\n"); return 1; }
            return scaffold_project(argv[2]);
        }
    }

    ErrorContext err;
    say_err_init(&err);
    SayVM vm;
    say_vm_init(&vm, &err);

    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        const char *a = argv[i];
        if (strcmp(a, "--safe") == 0) {
            vm.safe_mode = true;
        } else if (strcmp(a, "--allow-read") == 0) {
            vm.allow_read = true;
        } else if (strncmp(a, "--allow-read=", 13) == 0) {
            say_vm_add_grant(&vm.allow_read_dirs, &vm.allow_read_count, a + 13);
        } else if (strcmp(a, "--allow-write") == 0) {
            vm.allow_write = true;
        } else if (strncmp(a, "--allow-write=", 14) == 0) {
            say_vm_add_grant(&vm.allow_write_dirs, &vm.allow_write_count, a + 14);
        } else if (strcmp(a, "--allow-env") == 0) {
            vm.allow_env = true;
        } else if (strncmp(a, "--allow-env=", 12) == 0) {
            say_vm_add_grant(&vm.allow_env_keys, &vm.allow_env_count, a + 12);
        } else if (strcmp(a, "--allow-net") == 0) {
            vm.allow_net = true;
        } else if (strcmp(a, "--step-limit") == 0 && i + 1 < argc) {
            vm.step_limit = (uint64_t)strtoull(argv[++i], NULL, 10);
        } else {
            fprintf(stderr, "Unknown option: %s (see `say --help`)\n", a);
            say_vm_free(&vm);
            say_err_free(&err);
            return 1;
        }
        i++;
    }

    int rc = 0;
    if (i >= argc) {
        rc = run_repl(&vm);
        say_vm_free(&vm);
        say_err_free(&err);
        return rc;
    }

    if ((strcmp(argv[i], "run") == 0 || strcmp(argv[i], "test") == 0 || strcmp(argv[i], "step") == 0) && i + 1 < argc) {
        if (strcmp(argv[i], "step") == 0) vm.step_mode = true;
        i++;
    }
    const char *path = argv[i];
    int script_argc = argc - (i + 1);
    char **script_argv = argv + i + 1;

    size_t len = 0;
    char *src = read_entire_file(path, &len);
    if (!src) {
        fprintf(stderr, "Say Error: Cannot open file '%s'.\n", path);
        say_vm_free(&vm);
        say_err_free(&err);
        return 1;
    }
    vm.argc = script_argc;
    vm.argv = script_argv;
    vm.step_hide_globals = vm.globals ? vm.globals->order_count : 0;

    /* Populate `args` global list for scripts that read CLI arguments */
    ObjList *args_list = say_list_new(&vm);
    say_gc_push_temp(&vm.gc, val_obj((Obj *)args_list));
    for (int a = 0; a < script_argc; a++) {
        ObjString *as = say_string_copy(&vm, script_argv[a], strlen(script_argv[a]));
        say_list_push(&vm, args_list, val_obj((Obj *)as));
    }
    ObjString *args_key = say_string_copy(&vm, "args", 4);
    say_map_set(&vm, vm.globals, args_key, val_obj((Obj *)args_list));
    say_gc_pop_temp(&vm.gc, 1);

    bool ok = say_vm_run_source(&vm, path, src, len);
    rc = (ok && vm.checks_failed == 0) ? 0 : 1;

    say_vm_free(&vm);
    say_err_free(&err);
    free(src);
    return rc;
}
