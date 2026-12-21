@echo off
set VM_SRCS=engine_v2\src\say_error.c engine_v2\src\say_lexer.c engine_v2\src\say_ast.c engine_v2\src\say_parser.c engine_v2\src\say_types.c engine_v2\src\say_check.c engine_v2\src\say_value.c engine_v2\src\say_chunk.c engine_v2\src\say_compiler.c engine_v2\src\say_vm.c engine_v2\src\say_stdlib.c engine_v2\src\say_http.c engine_v2\src\main.c
gcc -O2 -std=c99 -Wall -Wextra -Werror -o say.exe %VM_SRCS% -lm -lws2_32 -lbcrypt
if %ERRORLEVEL% EQU 0 (
    echo Built say.exe ^(VM engine^) successfully! Run: say.exe run examples\hello.say
) else (
    echo Please install MinGW/GCC ^(e.g. winget install BrechtSanders.WinLibs.POSIX.UCRT^) and retry.
)
set LSP_SRCS=engine_v2\src\say_error.c engine_v2\src\say_lexer.c engine_v2\src\say_ast.c engine_v2\src\say_parser.c engine_v2\src\say_types.c engine_v2\src\say_check.c engine_v2\lsp\say_lsp.c engine_v2\lsp\lsp_main.c
gcc -O2 -std=c99 -Wall -Wextra -Werror -o say-lsp.exe %LSP_SRCS%
if %ERRORLEVEL% EQU 0 (
    echo Built say-lsp.exe ^(language server^) successfully!
)
