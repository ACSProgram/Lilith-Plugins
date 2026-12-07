@echo off
setlocal
set ROOT=%~dp0..\..
pushd "%ROOT%"
rem Some shells lack System32 in PATH; vcvars then cannot detect the Windows SDK.
set "PATH=%SystemRoot%\System32;%PATH%"
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
if not exist "bridge\build" mkdir "bridge\build"
cl /nologo /utf-8 /LD /O2 /EHsc /DNDEBUG /Fo:bridge\build\csp_main_color_bridge.obj bridge\src\csp_main_color_bridge.cpp /Fe:bridge\build\csp_main_color_bridge.dll
set RC=%errorlevel%
popd
exit /b %RC%
