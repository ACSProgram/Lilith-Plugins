@echo off
rem Shared build driver for plugin DLLs.
rem A plugin's compile.bat sets the BP_* variables below, then calls this script.
rem
rem Required:
rem   BP_NAME      output DLL name without extension, e.g. LutGrade
rem   BP_SOURCES   source files, space separated, relative to the plugin root
rem Optional:
rem   BP_OUTDIR    output directory, default build\plugin
rem   BP_RC        resource script; omit for no version resource
rem   BP_LIBS      extra link libraries, e.g. user32.lib comdlg32.lib
rem   BP_DEFINES   extra preprocessor defines, e.g. /DBEN3_BUNDLED
rem   BP_INCLUDES  extra include directories (shared layers are always added)
rem   BP_SHARED    shared layers to compile, default "io entry props"; Ben3 keeps its own
rem                entry/io and uses "host" only

setlocal enabledelayedexpansion

if not defined BP_NAME (
    echo BUILD FAILED: BP_NAME is not set.
    exit /b 1
)
if not defined BP_SOURCES (
    echo BUILD FAILED: BP_SOURCES is not set.
    exit /b 1
)
if not defined BP_OUTDIR set "BP_OUTDIR=build\plugin"
if not defined BP_SHARED set "BP_SHARED=io entry props"

set "REPO=%~dp0.."
call "%~dp0vcenv.bat"
if errorlevel 1 exit /b 1

if not exist "%BP_OUTDIR%" mkdir "%BP_OUTDIR%"

rem Shared sources. Relative paths: the caller already pushed into the plugin root,
rem so this works even when the repo path contains spaces.
rem BP_SHARED=none means "shared SDK headers only, no shared .cpp".
set "SHARED_SRC="
if /i not "%BP_SHARED%"=="none" (
    for %%m in (%BP_SHARED%) do set "SHARED_SRC=!SHARED_SRC! ..\shared\%%m\lilith_%%m.cpp"
)

set "RES_ARG="
if defined BP_RC (
    rem rc does not search the .rc file's own directory by default; add it so
    rem "#include ""version.h""" next to the .rc resolves. Bundled Ben3 keeps its
    rem .rc under bundled\plugin but shares plugin\version.h, so add "plugin" too.
    for %%f in ("%BP_RC%") do set "RC_DIR=%%~dpf"
    rc /nologo /i "%RC_DIR%" /i "plugin" /fo "%BP_OUTDIR%\%BP_NAME%.res" "%BP_RC%"
    if errorlevel 1 goto fail
    set "RES_ARG=%BP_OUTDIR%\%BP_NAME%.res"
)

cl /nologo /utf-8 /std:c++17 /W4 /LD /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /I "%REPO%\shared\sdk" /I "%REPO%\shared\io" /I "%REPO%\shared\entry" /I "%REPO%\shared\props" /I "%REPO%\shared\host" ^
  %BP_INCLUDES% %BP_DEFINES% ^
  /Fo:"%BP_OUTDIR%\\" ^
  /Fe:"%BP_OUTDIR%\%BP_NAME%.dll" ^
  %BP_SOURCES% ^
  %SHARED_SRC% ^
  %RES_ARG% ^
  /link /INCREMENTAL:NO %BP_LIBS%
if errorlevel 1 goto fail

if not exist "%BP_OUTDIR%\%BP_NAME%.dll" (
    echo BUILD FAILED: %BP_OUTDIR%\%BP_NAME%.dll was not produced.
    exit /b 1
)

echo.
echo built: %BP_OUTDIR%\%BP_NAME%.dll
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
