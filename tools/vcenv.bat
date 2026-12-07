@echo off
rem Initialize the x64 MSVC environment. Called by build_plugin.bat and the compile_test.bat scripts.
rem Returns 1 with an actionable message instead of a bare "BUILD FAILED".
rem Usage: call "%~dp0vcenv.bat"   (after setlocal)

rem Some shells lack System32 in PATH. vcvars then silently fails to detect the Windows SDK,
rem which shows up as missing crtdbg.h / winapifamily.h / kernel32.lib / rc.exe.
set "PATH=%SystemRoot%\System32;%SystemRoot%;%PATH%"

set "VCVARS="

rem 1) Prefer vswhere: newest VS install that has the C++ toolset.
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%i\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%i\VC\Auxiliary\Build\vcvars64.bat"
    )
)

rem 2) Fall back to VSINSTALLDIR.
if not defined VCVARS if defined VSINSTALLDIR (
    if exist "%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%VSINSTALLDIR%\VC\Auxiliary\Build\vcvars64.bat"
)

rem 3) Fall back to the fixed path this repo has always used.
if not defined VCVARS if exist "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" (
    set "VCVARS=C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
)

if not defined VCVARS (
    echo BUILD FAILED: vcvars64.bat not found.
    echo   Install Visual Studio with the "Desktop development with C++" workload,
    echo   or set VSINSTALLDIR to the VS installation root.
    exit /b 1
)

call "%VCVARS%" >nul
if errorlevel 1 (
    echo BUILD FAILED: vcvars64.bat failed: %VCVARS%
    exit /b 1
)
exit /b 0
