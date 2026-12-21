/* libFuzzer and AFL/standalone-compatible fuzz harness for Say frontend (lexer + parser) */
#include "../src/say_parser.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    ErrorContext err;
    say_err_init(&err);
    err.suppress_output = true;
    uint16_t fid = say_err_add_file(&err, "<fuzz>", (const char *)data, size);
    TokenList toks;
    if (say_lex(&err, fid, (const char *)data, size, &toks)) {
        AstProgram prog;
        SayParserOptions opts = { .max_depth = 32 };
        if (say_parse(&err, &toks, &opts, &prog)) {
            say_ast_program_free(&prog);
        }
        say_tokens_free(&toks);
    }
    say_err_free(&err);
    return 0;
}

#ifndef SAY_LIBFUZZER
static uint32_t rng_state = 0x5A7C0DE1U;
static uint32_t xorshift32(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

int main(int argc, char **argv) {
    if (argc >= 2) {
        for (int i = 1; i < argc; i++) {
            FILE *f = fopen(argv[i], "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz > 0 && sz < 1024 * 1024) {
                uint8_t *buf = (uint8_t *)say_xmalloc((size_t)sz);
                size_t rd = fread(buf, 1, (size_t)sz, f);
                LLVMFuzzerTestOneInput(buf, rd);
                free(buf);
            }
            fclose(f);
        }
        return 0;
    }

    static const char *seeds[] = {
        "set back = 10\nshow \"Hi {back}\"\n",
        "keep items = [\n    { id: 1, name: \"a\\\"b\" }\n]\n",
        "define task f(a, b):\n    if a is greater than b:\n        give back a\n",
        "try:\n    set x = 1 / 0\nif it fails as reason:\n    show reason\n",
        "set x = \"\xE2\x80\xAE" "evil\"\n",
        "match day:\n    case \"Mon\": set x = 1\n    otherwise: set x = 2\n",
        "check (length of db all \"a.db\") equals 1\n",
        "((((((((((((((((((((((((((((((((((1))))))))))))))))))))))))))))))))))"
    };
    const int iterations = 2000;
    uint8_t buf[512];
    for (int it = 0; it < iterations; it++) {
        const char *seed = seeds[it % (int)(sizeof(seeds) / sizeof(seeds[0]))];
        size_t slen = strlen(seed);
        if (slen >= sizeof(buf)) slen = sizeof(buf) - 1;
        memcpy(buf, seed, slen);
        int muts = 1 + (int)(xorshift32() % 6);
        for (int m = 0; m < muts; m++) {
            size_t pos = xorshift32() % (slen ? slen : 1);
            buf[pos] = (uint8_t)(xorshift32() & 0xFF);
        }
        LLVMFuzzerTestOneInput(buf, slen);
    }
    printf("fuzz_frontend: %d/2000 lexer+parser mutated inputs completed with 0 crashes.\n", iterations);
    return 0;
}
#endif
