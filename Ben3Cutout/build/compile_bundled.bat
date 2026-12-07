@echo off
rem Ben3Cutout bundled DLL: one DLL that spawns the bundled ONNX engine process.
setlocal
pushd "%~dp0.."

set "BP_NAME=Ben3CutoutBundled"
set "BP_OUTDIR=build\bundled"
set "BP_RC=bundled\plugin\ben3_cutout.rc"
set "BP_SOURCES=plugin\ben3_cutout.cpp plugin\ben3_core.cpp bundled\plugin\server_process.cpp"
set "BP_DEFINES=/DBEN3_BUNDLED"
set "BP_INCLUDES=/I bundled\plugin /I plugin"
set "BP_LIBS=winhttp.lib user32.lib ws2_32.lib"
set "BP_SHARED=host"

call "..\tools\build_plugin.bat"
if errorlevel 1 goto fail

if not exist "dist" mkdir "dist"
copy /y "build\bundled\Ben3CutoutBundled.dll" "dist\Ben3CutoutBundled.dll" >nul
if errorlevel 1 goto fail

echo package: dist\Ben3CutoutBundled.dll + dist\OnnxRuntimeEngine + dist\model
popd
exit /b 0

:fail
popd
exit /b 1
