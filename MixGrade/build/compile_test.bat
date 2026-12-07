@echo off
rem MixGrade core self-test. Build logic lives in ..\tools\build_exe.bat.
setlocal
pushd "%~dp0.."

set "BE_NAME=mixgrade_selftest"
set "BE_SOURCES=test\mixgrade_selftest.cpp plugin\mixgrade_core.cpp"
set "BE_INCLUDES=/I plugin"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
