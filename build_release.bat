@echo off
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
)
if not defined VSPATH (
    echo Visual Studio 2022 with the C++ tools was not found.
    exit /b 1
)

call "%VSPATH%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "%~dp0MouseFix"

set "PLATFORMS=%~1"
if "%PLATFORMS%"=="" set "PLATFORMS=x64 ARM64"

for %%P in (%PLATFORMS%) do (
    echo === %%P ===
    rem HostX86's arm64 CL cannot start on this host and msbuild fails with
    rem TRK0002. Pin the HostX64 toolset for both platforms: it fixes this
    rem machine, and the windows-2022 CI runner accepts the same switch.
    msbuild MouseFix.sln /m /p:Configuration=Release /p:Platform=%%P /p:PreferredToolArchitecture=x64 /v:minimal
    if errorlevel 1 exit /b 1
)

rem Propagate the loop status so callers can gate on this script.
exit /b %errorlevel%
