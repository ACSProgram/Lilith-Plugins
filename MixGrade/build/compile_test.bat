@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build" mkdir "build"

cl /nologo /utf-8 /std:c++17 /O2 /EHsc /DNDEBUG ^
  /I "plugin" ^
  /Fo:"build\\" ^
  /Fe:"build\mixgrade_selftest.exe" ^
  "test\mixgrade_selftest.cpp" ^
  "plugin\mixgrade_core.cpp" ^
  /link /INCREMENTAL:NO
if errorlevel 1 goto fail

echo.
echo built: build\mixgrade_selftest.exe
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
