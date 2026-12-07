@echo off
rem LutGrade core self-test. Build logic lives in ..\tools\build_exe.bat.
setlocal
pushd "%~dp0.."

set "BE_NAME=lut_selftest"
set "BE_OUTDIR=build\test"
set "BE_SOURCES=test\lut_selftest.cpp plugin\lut_cube.cpp"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
