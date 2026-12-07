@echo off
rem LightGrade plugin DLL. Build logic lives in ..\tools\build_plugin.bat.
setlocal
pushd "%~dp0.."

set "BP_NAME=LightGrade"
set "BP_RC=plugin\grade.rc"
set "BP_SOURCES=plugin\lightgrade_plugin.cpp plugin\grade_core.cpp"
set "BP_LIBS=user32.lib"
set "BP_SHARED=io entry props host"

call "..\tools\build_plugin.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
