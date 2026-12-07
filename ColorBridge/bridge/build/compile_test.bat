@echo off
setlocal
set ROOT=%~dp0..\..
pushd "%ROOT%"
rem VS discovery and the System32 PATH fix live in the repo-level tools\vcenv.bat.
call "%~dp0..\..\..\tools\vcenv.bat"
if errorlevel 1 exit /b 1
if not exist "bridge\build\test" mkdir "bridge\build\test"
cl /nologo /utf-8 /O2 /EHsc ^
  /Fo:"bridge\build\test\hotkey_parse_test.obj" ^
  /Fe:"bridge\build\test\hotkey_parse_test.exe" ^
  "bridge\test\hotkey_parse_test.cpp"
if errorlevel 1 goto fail
if not exist "bridge\build\test\hotkey_parse_test.exe" goto fail
"bridge\build\test\hotkey_parse_test.exe"
if errorlevel 1 goto fail
popd
exit /b 0
:fail
popd
exit /b 1
