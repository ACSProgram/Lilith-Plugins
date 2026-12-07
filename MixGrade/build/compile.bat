@echo off
rem MixGrade plugin DLL. Build logic lives in ..\tools\build_plugin.bat.
setlocal
pushd "%~dp0.."

set "BP_NAME=MixGrade"
set "BP_RC=plugin\mixgrade.rc"
set "BP_SOURCES=plugin\mixgrade_plugin.cpp plugin\mixgrade_core.cpp"
set "BP_LIBS=user32.lib"
set "BP_SHARED=io entry props host"

call "..\tools\build_plugin.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
