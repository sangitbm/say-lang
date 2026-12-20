@echo off
gcc -O2 -std=c99 -Wall -o say.exe src/say.c -lm -lws2_32
if %ERRORLEVEL% EQU 0 (
    echo Built say.exe successfully! Run: say.exe run examples\hello.say
) else (
    echo Please install MinGW/GCC (e.g. winget install BrechtSanders.WinLibs.POSIX.UCRT) and retry.
)
