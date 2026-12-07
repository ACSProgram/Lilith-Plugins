@echo off
rem Ben3Cutout plugin DLL (external-service variant). Build logic lives in ..\tools\build_plugin.bat.
rem Ben3 keeps its own entry/io (JSON config, configurable log path) and shares only sdk + host.
setlocal
pushd "%~dp0.."

set "BP_NAME=Ben3Cutout"
set "BP_RC=plugin\ben3_cutout.rc"
set "BP_SOURCES=plugin\ben3_cutout.cpp plugin\ben3_core.cpp"
set "BP_LIBS=winhttp.lib user32.lib"
set "BP_SHARED=host"

call "..\tools\build_plugin.bat"
if errorlevel 1 goto fail

copy /y "plugin\Ben3Cutout.json" "build\plugin\Ben3Cutout.json" >nul
echo config: build\plugin\Ben3Cutout.json

popd
exit /b 0

:fail
popd
exit /b 1
