@echo off
rem LightGrade core self-test. Build logic lives in ..\tools\build_exe.bat.
setlocal
pushd "%~dp0.."

set "BE_NAME=grade_selftest"
set "BE_SOURCES=test\grade_selftest.cpp plugin\grade_core.cpp"
set "BE_INCLUDES=/I plugin"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
