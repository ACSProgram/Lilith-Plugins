@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

rem Some shells lack System32 in PATH; vcvars then cannot detect the Windows SDK.
set "PATH=%SystemRoot%\System32;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build" mkdir "build"

cl /nologo /utf-8 /std:c++17 /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /Fo:"build\\" ^
  /Fe:"build\ben3_selftest.exe" ^
  "test\ben3_selftest.cpp" ^
  "plugin\ben3_core.cpp" ^
  /link winhttp.lib user32.lib
if errorlevel 1 goto fail

echo.
echo built: build\ben3_selftest.exe
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
