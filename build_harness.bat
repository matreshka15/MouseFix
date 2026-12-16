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
cd /d "%~dp0MouseFix\tests"
cl /nologo /W4 /WX /MT /O2 /I "..\src\core" replay_harness.c "..\src\core\debouncer.c" "..\src\core\time_manager.c" "..\src\core\input_target.c" user32.lib advapi32.lib /Fe:replay_harness.exe
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /MT /O2 elevated_target.c user32.lib shell32.lib /Fe:elevated_target.exe
if errorlevel 1 exit /b 1
cl /nologo /W4 /WX /MT /O2 /I "..\src\core" elevated_harness.c "..\src\core\debouncer.c" "..\src\core\time_manager.c" "..\src\core\input_target.c" user32.lib advapi32.lib /Fe:elevated_harness.exe
