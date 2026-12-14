@echo off
rem Builds xs.exe with Microsoft's compiler: Visual Studio, or just its
rem Build Tools, with the "Desktop development with C++" part. Nothing else
rem is needed. With gcc (MinGW) use make instead.
rem
rem   build            xs.exe, optimised
rem   build debug      with checks and symbols
rem   build clean      remove what it made
setlocal enabledelayedexpansion
cd /d "%~dp0"
if /i "%1"=="clean" (
    if exist build\msvc rmdir /s /q build\msvc
    if exist build\msvc-debug rmdir /s /q build\msvc-debug
    if exist xs.exe del xs.exe
    exit /b 0
)

where cl >nul 2>nul
if errorlevel 1 (
    set "VSW=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
    if not exist "!VSW!" goto :none
    set "VSDIR="
    for /f "usebackq delims=" %%i in (`"!VSW!" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSDIR=%%i"
    if not defined VSDIR goto :none
    set "PATH=!PATH!;%ProgramFiles(x86)%\Microsoft Visual Studio\Installer"
    call "!VSDIR!\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
)

set /p VER=<VERSION
set "OUT=build\msvc"
set "OPT=/O2 /GS- /DNDEBUG /MT"
set "LNK="
if /i "%1"=="debug" ( set "OUT=build\msvc-debug" & set "OPT=/Od /Zi /fsanitize=address /MT" & set "LNK=/DEBUG /PDB:build\msvc-debug\xs-link.pdb" )
set "FEAT="
for %%f in (VM JIT PLUGINS SANDBOX TRACER LSP DAP EFFECTS TRANSPILER FMT PKG PROFILER COVERAGE DOC) do set "FEAT=!FEAT! /DXSC_ENABLE_%%f=1"
if not defined JOBS set "JOBS=%NUMBER_OF_PROCESSORS%"

if not exist %OUT% mkdir %OUT%
> %OUT%\flags.rsp echo /nologo /c /std:c17 /experimental:c11atomics /utf-8 /W0 /we4013 /we4047 /we4024 %OPT% /MP%JOBS% /FIxs_msvc.h /Isrc\msvc /Isrc /Isrc\tls\bearssl /D_CRT_SECURE_NO_WARNINGS /D_CRT_NONSTDC_NO_WARNINGS /D_WINSOCK_DEPRECATED_NO_WARNINGS /DXS_VERSION=\"%VER%\" %FEAT%

rem one run of the compiler per folder, each with its own objects: names repeat
> %OUT%\objs.rsp echo.
for /f "delims=" %%d in ('dir /b /s /ad src') do call :folder "%%d" || exit /b 1
call :folder "%CD%\src" || exit /b 1

link /nologo /OUT:xs.exe /STACK:268435456 %LNK% @%OUT%\objs.rsp ws2_32.lib psapi.lib gdi32.lib user32.lib advapi32.lib shell32.lib || exit /b 1
echo built xs.exe %VER%
exit /b 0

:folder
set "D=%~1"
set "REL=!D:%CD%\=!"
set "LIST="
for %%f in ("%~1\*.c") do (
    set "SKIP="
    for %%s in (wasm_main.c wasm_stubs.c gfx_cocoa.c gfx_x11.c) do if /i "%%~nxf"=="%%s" set "SKIP=1"
    if not defined SKIP set "LIST=!LIST! !REL!\%%~nxf"
)
if not defined LIST exit /b 0
if not exist "%OUT%\!REL!" mkdir "%OUT%\!REL!"
cl @%OUT%\flags.rsp /Fo"%OUT%\!REL!\\" /Fd"%OUT%\xs.pdb" !LIST! > "%OUT%\log.txt" 2>&1
if errorlevel 1 ( findstr /c:"error" "%OUT%\log.txt" & exit /b 1 )
for %%f in (!LIST!) do >> %OUT%\objs.rsp echo "%OUT%\!REL!\%%~nf.obj"
exit /b 0

:none
echo No C compiler found. Install "Build Tools for Visual Studio" with the
echo "Desktop development with C++" part, or use make with MinGW's gcc.
exit /b 1
