# Say for Visual Studio Code

Syntax highlighting, type diagnostics, hover types, go-to-definition, completion, document symbols, and rename for `.say` files powered by `say-lsp`.

## Prerequisites
- **Node.js 18+** (with `npm`)
- Built **`say-lsp`** binary (from `engine/` run `make lsp` on Linux/macOS or `build.bat` on Windows)

## Build & Install

```bash
cd editors/vscode
npm ci
npx @vscode/vsce package
```

Install the generated `.vsix` file in VS Code:
- **CLI:** `code --install-extension say-lang-0.7.0.vsix`
- **UI:** Extensions panel → `...` menu → **Install from VSIX...** → select `say-lang-0.7.0.vsix`

## Configuration
If `say-lsp` is not on your `PATH`, open VS Code **Settings** and set **`say.lsp.path`** to the full path of `say-lsp` (or `say-lsp.exe` on Windows). If the binary cannot be found, the extension displays an error notification with a direct **Open Settings** button.
