# Say v0.1.0 — Complete Bundle

Everything for the **Say (`.say`)** programming language in one folder.

## What's Inside

- `web/say-playground.html` — Double-click to open the interactive browser playground & JS transpiler.
- `web/say-docs.html` — Double-click to open the official Python-style Say documentation.
- `web/say-task-app.html` — Double-click to open the live Say Tasks demo web app.
- `engine/src/say.c` — Zero-dependency standalone native C99 engine.
- `engine/say` — Pre-compiled Linux native binary (`./engine/say run examples/hello.say`).
- `engine/build.bat` — Windows script to compile `say.exe`.
- `engine/installer.iss` — Inno Setup script to build the GUI wizard `SaySetup-0.1.0.exe`.
- `.github/workflows/release.yml` — Auto-builds Windows, macOS, and Linux binaries on GitHub.
- `cli/` — Node.js CLI runner (`node cli/bin/say.js run examples/math_tools.say`).
- `examples/` — Sample `.say` programs.
- `SAY_RULES.md` — Compact cheat sheet to help AI assistants write valid `.say` code.
