@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

rem Some shells lack System32 in PATH; vcvars then cannot detect the Windows SDK.
set "PATH=%SystemRoot%\System32;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build\bundled" mkdir "build\bundled"
if not exist "dist" mkdir "dist"

rc /nologo /fo "build\bundled\ben3_cutout.res" "bundled\plugin\ben3_cutout.rc"
if errorlevel 1 goto fail

cl /nologo /utf-8 /std:c++17 /LD /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /I "sdk" ^
  /I "bundled\plugin" ^
  /Fo:"build\bundled\\" ^
  /Fe:"build\bundled\Ben3CutoutBundled.dll" ^
  "bundled\plugin\ben3_cutout.cpp" ^
  "bundled\plugin\ben3_core.cpp" ^
  "bundled\plugin\server_process.cpp" ^
  "build\bundled\ben3_cutout.res" ^
  /link /INCREMENTAL:NO winhttp.lib user32.lib ws2_32.lib
if errorlevel 1 goto fail

if not exist "build\bundled\Ben3CutoutBundled.dll" goto fail
copy /y "build\bundled\Ben3CutoutBundled.dll" "dist\Ben3CutoutBundled.dll" >nul
if errorlevel 1 goto fail

echo.
echo built: dist\Ben3CutoutBundled.dll
echo package: dist\Ben3CutoutBundled.dll + dist\OnnxRuntimeEngine + dist\model
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
