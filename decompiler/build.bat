@echo off
setlocal
cd /d "%~dp0.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo [decompiler] vswhere n'a pas trouve Visual Studio. Installe "Desktop development with C++".
  exit /b 1
)
set "MSBUILD=%VSINSTALL%\MSBuild\Current\Bin\MSBuild.exe"
rem Toolset: v143 par defaut (projet, comme Module). Si absent (VS 2026 seul),
rem rejeu automatique en v145. Surcharge explicite: set DECOMPILER_TOOLSET=v145
echo [decompiler] MSBuild: %MSBUILD%
if defined DECOMPILER_TOOLSET (
  "%MSBUILD%" decompiler\Decompiler.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=%DECOMPILER_TOOLSET% /m /v:minimal
  if errorlevel 1 exit /b %errorlevel%
) else (
  "%MSBUILD%" decompiler\Decompiler.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
  if errorlevel 1 (
    echo [decompiler] Echec avec v143, nouvel essai avec v145 ^(VS 2026^)...
    "%MSBUILD%" decompiler\Decompiler.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /m /v:minimal
    if errorlevel 1 exit /b %errorlevel%
  )
)
echo [decompiler] OK: build\bin\x64\Release\decompiler.exe
endlocal
