@echo off
rem Ben3Cutout self-test. Needs the BEN3 service on 127.0.0.1:18766 to actually run.
setlocal
pushd "%~dp0.."

set "BE_NAME=ben3_selftest"
set "BE_SOURCES=test\ben3_selftest.cpp plugin\ben3_core.cpp"
set "BE_LIBS=winhttp.lib user32.lib"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
