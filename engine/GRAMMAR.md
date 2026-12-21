# Say 0.6.0 Official Grammar & Language Rules

This document is the single authoritative syntax reference for **Say 0.6.0** (native C99 engine).

## 1. Comments & Indentation
- Single-line comments start with `#`.
- Code blocks (`if`, `otherwise`, `match`, `case`, `repeat`, `while`, `for each`, `define task`, `try`, `if it fails`, `define blueprint`, `on get`, `on post`) end with `:` and indent their body with **4 spaces**.

## 2. Variables & Constants
- Mutable variable: `set name = value` (also accepts `set name to value`)
- Constant (read-only): `keep name = value` (also accepts `keep name to value`)
- Compound updates: `set x += 1`, `set x -= 1`, `set x *= 2`, `set x /= 2`
- Map field update: `set user.name = "Aarav"`

## 3. Data Types & Literals
- **Numbers:** `42`, `-3.14`
- **Booleans:** `yes`, `no`
- **Null:** `nothing`
- **Strings:**
  - Double-quoted `"Hello {name}"` supports `{expr}` interpolation and `\"` escaping (regex escapes like `\d+` are preserved).
  - Single-quoted `'raw text'` is literal with no interpolation.
- **Lists:** `[1, 2, 3]` — supports nesting and multi-line declarations.
- **Maps:** `{ id: 1, name: "Pen" }` — supports nesting, string or identifier keys, and multi-line declarations.
- **Indexing & Slicing:** `items[0]`, `items[-1]`, `items[0..2]`, `user["name"]`, `user.name`

## 4. Operators
- **Arithmetic:** `+`, `-`, `*`, `/`, `whole divide`, `mod`, `power`
- **Bitwise:** `&` (`bit and`), `|` (`bit or`), `^` (`bit xor`), `~` (`bit not`), `<<` (`shift left`), `>>` (`shift right`)
- **Comparison:** `equals`, `is not`, `is greater than`, `is less than`, `is at least`, `is at most`, `is same as`, `is not same as`, `is nothing`, `is empty`
- **Logical:** `and`, `or`, `not`
- **Membership & Pattern:** `in`, `not in`, `matches` (regex), `secure equals` (constant-time)
- **Ternary:** `<expr> if <cond> otherwise <expr>`

## 5. Control Flow & Tasks
- `if <cond>:` / `otherwise if <cond>:` / `otherwise:`
- `match <expr>:` / `case <val>:` / `otherwise:`
- `repeat <N> times:`
- `while <cond>:`
- `for each <var> in <list>:`
- Loop controls: `stop` (break), `skip` (continue), `do nothing` / `pass`
- Tasks: `define task name(a, b = 10):` ... `give back <expr>`
- Blueprints: `define blueprint Name(field1, field2):` (inherit with `define blueprint Child(a, b) from Parent:`) ... `new Name(...)`, fields via `my.field`
- Error handling: `try:` ... `if it fails as reason:` (or `if it fails:`)
- Built-in tests: `check <expr> equals <expected>` (or `check <cond>`)
- Imports: `use "file.say"`

## 6. Security-First Primitives
- **Zero-trust sandbox:** `say --safe run app.say` blocks file, env, shell, and network access by default.
- **Scoped capabilities:** `--allow-read=<dir>`, `--allow-write=<dir>`, `--allow-env=<KEY>`, `--allow-net` (symlink-safe via canonical path resolution).
- **Cryptography:** `secure token <len>`, `hash password <pw>` (PBKDF2-HMAC-SHA256, 100k iterations, OS CSPRNG salt), `verify password <pw> against <hash>`, `secure equals`.
- **Built-in HTTP Server:** `on get "<path>":`, `on post "<path>":` (binds `request_method`, `request_path`, `request_body`), `serve on port <N>` (binds `127.0.0.1`, 16 KB request cap, 5s timeout, automatic security headers).

## 7. CLI Commands
- `say` — Interactive REPL (variables persist; a line ending in `:` starts a block, finish it with an empty line)
- `say run <file.say>` — Run a script
- `say test <file.say>` — Run `check` assertions
- `say step <file.say>` — Step through a script line by line with live variables
- `say learn` — Open 10 short interactive Say lessons
- `say new <app-name>` — Scaffold a new Say project
- `say --version` — Print engine version
- Sandbox: `say --safe [--allow-read=<dir>] [--allow-write=<dir>] [--allow-env=<KEY>] [--allow-net] run <file.say>` (a bare `--allow-read`, `--allow-write` or `--allow-env` grants everything of that kind)
