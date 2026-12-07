@echo off
rem shared/host self-test. Build logic lives in ..\..\..\tools\build_exe.bat.
setlocal
pushd "%~dp0..\..\.."

set "BE_NAME=host_selftest"
set "BE_OUTDIR=shared\tests\build"
set "BE_SOURCES=shared\tests\host_selftest.cpp shared\host\lilith_host.cpp shared\io\lilith_io.cpp"
set "BE_INCLUDES=/I shared\sdk /I shared\host /I shared\props /I shared\entry /I shared\io"
set "BE_DEFINES=/D_WINDOWS /DUNICODE /D_UNICODE"

call "tools\build_exe.bat"
set "RC=%errorlevel%"
popd
exit /b %RC%
