@echo off
setlocal
rem Build EmuTest.exe into a scratch directory. Never writes into the repo
rem build\ tree (shared with the Loader/Module builds).
rem Usage: build_emu_test.bat [out-dir]
rem   default out-dir: %TEMP%\opencode\agentE\emutest
rem   VCVARS64 env var overrides the vcvars64.bat discovery.
set "ROOT=%~dp0.."
set "OUT=%~1"
if "%OUT%"=="" set "OUT=%TEMP%\opencode\agentE\emutest"
if not exist "%OUT%\obj" mkdir "%OUT%\obj" >nul 2>&1

set "VCVARS="
if defined VCVARS64 if exist "%VCVARS64%" set "VCVARS=%VCVARS64%"
set "VSINSTALL="
if not defined VCVARS (
    for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath 2^>nul`) do set "VSINSTALL=%%i"
)
if not defined VCVARS if defined VSINSTALL if exist "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS if exist "%ProgramFiles%\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%ProgramFiles%\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if not defined VCVARS (
    echo [build_emu_test] vcvars64.bat not found; set VCVARS64 to its full path 1>&2
    exit /b 2
)
call "%VCVARS%" >nul
if errorlevel 1 (
    echo [build_emu_test] failed to initialize "%VCVARS%" 1>&2
    exit /b 2
)

cl /nologo /std:c++20 /EHsc /W4 /permissive- /O2 /MT /I"%ROOT%\src" "%ROOT%\tools\emu_test.cpp" /Fe:"%OUT%\EmuTest.exe" /Fo:"%OUT%\obj\\" bcrypt.lib
if errorlevel 1 (
    echo [build_emu_test] compile failed 1>&2
    exit /b 1
)
echo [build_emu_test] built %OUT%\EmuTest.exe
endlocal & exit /b 0
