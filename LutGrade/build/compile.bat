@echo off
rem LutGrade plugin DLL. Build logic lives in ..\tools\build_plugin.bat.
setlocal
pushd "%~dp0.."

set "BP_NAME=LutGrade"
set "BP_RC=plugin\lut.rc"
set "BP_SOURCES=plugin\lutgrade_plugin.cpp plugin\lut_cube.cpp"
set "BP_LIBS=user32.lib comdlg32.lib"
set "BP_SHARED=io entry props host"

call "..\tools\build_plugin.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
