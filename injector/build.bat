@echo off
setlocal
cd /d "%~dp0.."
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" set "VSWHERE=%ProgramFiles%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.Component.MSBuild -property installationPath`) do set "VSINSTALL=%%i"
if not defined VSINSTALL (
  echo [AurionUI] vswhere n'a pas trouve Visual Studio. Installe "Desktop development with C++".
  exit /b 1
)
set "MSBUILD=%VSINSTALL%\MSBuild\Current\Bin\MSBuild.exe"
rem Toolset: v143 par defaut (projet, comme Module). Si absent (VS 2026 seul),
rem rejeu automatique en v145. Surcharge explicite: set AURIONUI_TOOLSET=v145
echo [AurionUI] MSBuild: %MSBUILD%
if defined AURIONUI_TOOLSET (
  "%MSBUILD%" injector\AurionUI\AurionUI.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=%AURIONUI_TOOLSET% /m /v:minimal
  if errorlevel 1 exit /b %errorlevel%
) else (
  "%MSBUILD%" injector\AurionUI\AurionUI.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
  if errorlevel 1 (
    echo [AurionUI] Echec avec v143, nouvel essai avec v145 ^(VS 2026^)...
    "%MSBUILD%" injector\AurionUI\AurionUI.vcxproj /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /m /v:minimal
    if errorlevel 1 exit /b %errorlevel%
  )
)
echo [AurionUI] OK: build\bin\x64\Release\AurionUI.exe
endlocal
