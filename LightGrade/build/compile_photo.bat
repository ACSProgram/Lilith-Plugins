@echo off
rem LightGrade photo harness (runs the core on a bitmap outside CSP).
setlocal
pushd "%~dp0.."

set "BE_NAME=grade_photo"
set "BE_SOURCES=test\grade_photo.cpp plugin\grade_core.cpp"
set "BE_INCLUDES=/I plugin"

call "..\tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
