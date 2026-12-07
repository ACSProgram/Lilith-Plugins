@echo off
setlocal
set ROOT=%~dp0..
pushd "%ROOT%"

rem Some shells lack System32 in PATH; vcvars then cannot detect the Windows SDK.
set "PATH=%SystemRoot%\System32;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 goto fail

if not exist "build\plugin" mkdir "build\plugin"

rc /nologo /fo "build\plugin\mixgrade.res" "plugin\mixgrade.rc"
if errorlevel 1 goto fail

cl /nologo /utf-8 /std:c++17 /LD /O2 /EHsc /DNDEBUG /D_WINDOWS /DUNICODE /D_UNICODE ^
  /I "sdk" ^
  /Fo:"build\plugin\\" ^
  /Fe:"build\plugin\MixGrade.dll" ^
  "plugin\mixgrade_plugin.cpp" ^
  "plugin\mixgrade_core.cpp" ^
  "build\plugin\mixgrade.res" ^
  /link /INCREMENTAL:NO user32.lib
if errorlevel 1 goto fail

if not exist "build\plugin\MixGrade.dll" goto fail

echo.
echo built: build\plugin\MixGrade.dll
popd
exit /b 0

:fail
echo BUILD FAILED
popd
exit /b 1
