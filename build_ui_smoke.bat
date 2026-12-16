@echo off
rem Headless window-level smoke build for the 1.0.15 About/Stats windows
rem (Task 4, design spec D8). Mirrors build_test.bat's toolchain discovery,
rem compiles the real window modules into tests\ui_smoke.exe, runs it and
rem propagates its exit code. Not wired into run_tests.ps1 on purpose.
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
cl /nologo /W4 /WX /DUNICODE /D_UNICODE /DMOUSEFIX_TESTING /Fe:tests\ui_smoke.exe tests\ui_smoke.c src\ui\about_window.c src\ui\stats_window.c src\ui\ui_theme.c src\utils\localization.c src\ui\ui_format.c user32.lib gdi32.lib dwmapi.lib shell32.lib advapi32.lib comctl32.lib
if errorlevel 1 exit /b 1
tests\ui_smoke.exe
exit /b %errorlevel%
