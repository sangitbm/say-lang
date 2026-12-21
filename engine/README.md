# Say 0.6.0

**Simple, short, and security-first by default.**

Say is a standalone, zero-dependency programming language written in C99 for Windows, macOS, and Linux.

## Quick Start

### Build from Source
- **Linux / macOS:** `make` (or `gcc -O2 -std=c99 -Wall -o say src/say.c -lm`)
- **Windows (MinGW GCC):** run `build.bat` (compiles with `-lm -lws2_32`)

### Run & Learn
```bash
say learn                              # 10 interactive built-in lessons
say run examples/hello.say             # Run a Say program
say step examples/hello.say            # Step through line by line
say test examples/security_tests.say   # Run built-in security checks
say --safe --allow-net run examples/server_demo.say
```

## Highlights in 0.6.0
- **Zero-Trust `--safe` Sandbox:** Symlink-safe `--allow-read`, `--allow-write`, `--allow-env`, and `--allow-net` capability flags.
- **Built-In Cryptography:** Salted PBKDF2-HMAC-SHA256 (`hash password` / `verify password`), OS-CSPRNG `secure token`, and constant-time `secure equals`.
- **Security-First HTTP Server:** `on get`, `on post`, and `serve on port` bound to `127.0.0.1` with automatic `X-Content-Type-Options`, `X-Frame-Options`, `Content-Security-Policy`, and `Referrer-Policy` headers.
- **Mark-and-Sweep GC:** Heap-allocated lists and maps with automatic cycle-safe collection and zero leaks under ASan/LSan.
- **Error Coach & Stepper:** Stop-on-first-error reporting with `file:line`, source line preview, variable typo hints (`Did you mean ...?`), and `say step`.

## Documentation & Grammar
- See `GRAMMAR.md` for the official Say 0.6.0 syntax rules.
- Automated security & fuzz testing: `python3 fuzz/fuzz_say.py`.

## Current Scope & Limits
Say 0.6.0 is a single-threaded C99 interpreter with an embedded local store and loopback HTTP server. Native HTTPS/TLS, outbound HTTP requests, a package manager, and a bytecode/AST compiler rewrite are planned for future releases.
