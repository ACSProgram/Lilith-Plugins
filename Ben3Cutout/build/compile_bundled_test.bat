@echo off
rem Ben3Cutout bundled self-test: starts dist\OnnxRuntimeEngine and loads dist\model.
rem Build dist\ first with compile_bundled.bat.
setlocal
pushd "%~dp0.."

set "BE_NAME=bundled_selftest"
set "BE_SOURCES=test\bundled_selftest.cpp plugin\ben3_core.cpp bundled\plugin\server_process.cpp"
set "BE_INCLUDES=/I bundled\plugin /I plugin"
set "BE_LIBS=winhttp.lib user32.lib ws2_32.lib"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
