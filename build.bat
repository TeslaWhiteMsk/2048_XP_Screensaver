@echo off
setlocal
if not exist build mkdir build

echo [1/3] resources
windres --codepage 65001 src\app.rc -O coff -o build\app.res
if errorlevel 1 goto fail

echo [2/3] 2048.scr
gcc -O2 -std=c11 -municode -mwindows -march=i686 -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -Wall -Wextra -static -static-libgcc src\main.c src\game.c src\ai.c src\render.c build\app.res -o 2048.scr -lgdi32 -luser32 -lwinmm -lmsimg32 -Wl,--major-os-version,5 -Wl,--minor-os-version,1 -Wl,--major-subsystem-version,5 -Wl,--minor-subsystem-version,1 -s
if errorlevel 1 goto fail

echo [3/3] headless
gcc -O2 -std=c11 -D_WIN32_WINNT=0x0501 -DWINVER=0x0501 -Wall -Wextra tests\headless.c src\game.c src\ai.c -o build\headless.exe
if errorlevel 1 goto fail

echo OK
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
