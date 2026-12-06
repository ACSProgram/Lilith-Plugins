@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build\plugin" mkdir "build\plugin"

rc /nologo /fo "build\plugin\ben3_cutout.res" "plugin\ben3_cutout.rc"
if errorlevel 1 goto fail

cl /nologo /utf-8 /std:c++17 /LD /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /I "sdk" ^
  /Fo:"build\plugin\\" ^
  /Fe:"build\plugin\Ben3Cutout.dll" ^
  "plugin\ben3_cutout.cpp" ^
  "plugin\ben3_core.cpp" ^
  "build\plugin\ben3_cutout.res" ^
  /link /INCREMENTAL:NO winhttp.lib user32.lib
if errorlevel 1 goto fail

if not exist "build\plugin\Ben3Cutout.dll" goto fail

copy /y "plugin\Ben3Cutout.json" "build\plugin\Ben3Cutout.json" >nul

echo.
echo built: build\plugin\Ben3Cutout.dll
echo config: build\plugin\Ben3Cutout.json
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
