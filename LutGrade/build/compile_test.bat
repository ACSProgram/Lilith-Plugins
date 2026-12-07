@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

rem Some shells lack System32 in PATH; vcvars then cannot detect the Windows SDK.
set "PATH=%SystemRoot%\System32;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build\test" mkdir "build\test"

cl /nologo /utf-8 /std:c++17 /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /Fo:"build\test\\" ^
  /Fe:"build\test\lut_selftest.exe" ^
  "test\lut_selftest.cpp" ^
  "plugin\lut_cube.cpp"
if errorlevel 1 goto fail

if not exist "build\test\lut_selftest.exe" goto fail

echo.
echo built: build\test\lut_selftest.exe
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
