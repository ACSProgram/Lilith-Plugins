@echo off
setlocal
set ROOT=%~dp0..\..
pushd "%ROOT%"
rem VS discovery and the System32 PATH fix live in the repo-level tools\vcenv.bat.
call "%~dp0..\..\..\tools\vcenv.bat"
if errorlevel 1 exit /b 1
if not exist "bridge\build" mkdir "bridge\build"
cl /nologo /utf-8 /LD /O2 /EHsc /DNDEBUG /Fo:bridge\build\csp_main_color_bridge.obj bridge\src\csp_main_color_bridge.cpp /Fe:bridge\build\csp_main_color_bridge.dll
set RC=%errorlevel%
popd
exit /b %RC%
