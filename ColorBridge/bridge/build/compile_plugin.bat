@echo off
setlocal
set ROOT=%~dp0..\..
pushd "%ROOT%"
rem VS discovery and the System32 PATH fix live in the repo-level tools\vcenv.bat.
call "%~dp0..\..\..\tools\vcenv.bat"
if errorlevel 1 exit /b 1
if not exist "bridge\build\plugin" mkdir "bridge\build\plugin"
rc /nologo /i "bridge\plugin" /fo "bridge\build\plugin\csp_color_plugin.res" "bridge\plugin\csp_color_plugin.rc"
if errorlevel 1 goto fail
cl /nologo /utf-8 /LD /O2 /EHsc /DNDEBUG ^
  /Fo:"bridge\build\plugin\csp_color_plugin.obj" ^
  /Fe:"bridge\build\plugin\CSPColorBridge.dll" ^
  "bridge\plugin\csp_color_plugin.cpp" ^
  "bridge\build\plugin\csp_color_plugin.res" ^
  /link /INCREMENTAL:NO
if errorlevel 1 goto fail
if not exist "bridge\build\plugin\CSPColorBridge.dll" goto fail
echo.
echo built: bridge\build\plugin\CSPColorBridge.dll
popd
exit /b 0
:fail
popd
exit /b 1
