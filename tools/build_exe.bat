@echo off
rem Shared build driver for console executables (self-tests and the photo harness).
rem
rem Required:
rem   BE_NAME      output exe name without extension, e.g. lut_selftest
rem   BE_SOURCES   source files, space separated, relative to the plugin root
rem Optional:
rem   BE_OUTDIR    output directory, default build
rem   BE_LIBS      extra link libraries
rem   BE_DEFINES   extra preprocessor defines
rem   BE_INCLUDES  extra include directories

setlocal enabledelayedexpansion

if not defined BE_NAME (
    echo BUILD FAILED: BE_NAME is not set.
    exit /b 1
)
if not defined BE_SOURCES (
    echo BUILD FAILED: BE_SOURCES is not set.
    exit /b 1
)
if not defined BE_OUTDIR set "BE_OUTDIR=build"

call "%~dp0vcenv.bat"
if errorlevel 1 exit /b 1

if not exist "%BE_OUTDIR%" mkdir "%BE_OUTDIR%"

rem Test harnesses use fopen for bmp/pgm scratch files; suppress the CRT "unsafe" warning.
rem Plugin builds do NOT define this macro, so plugin code has to stay clean on its own.
cl /nologo /utf-8 /std:c++17 /W4 /D_CRT_SECURE_NO_WARNINGS /O2 /EHsc /DNDEBUG %BE_INCLUDES% %BE_DEFINES% ^
  /Fo:"%BE_OUTDIR%\\" ^
  /Fe:"%BE_OUTDIR%\%BE_NAME%.exe" ^
  %BE_SOURCES% ^
  /link /INCREMENTAL:NO %BE_LIBS%
if errorlevel 1 goto fail

if not exist "%BE_OUTDIR%\%BE_NAME%.exe" (
    echo BUILD FAILED: %BE_OUTDIR%\%BE_NAME%.exe was not produced.
    exit /b 1
)

echo.
echo built: %BE_OUTDIR%\%BE_NAME%.exe
exit /b 0

:fail
echo BUILD FAILED
exit /b 1
