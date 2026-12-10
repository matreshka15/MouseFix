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
cl /nologo /W4 /WX /DUNICODE /D_UNICODE /DMOUSEFIX_TESTING /Fe:tests\test_smart_drag_new.exe tests\test_smart_drag.c src\core\debouncer.c src\core\input_target.c src\ui\tray_icon.c src\ui\shell_worker.c src\utils\review_prompt.c src\utils\review_gate.c src\core\time_manager.c src\core\mouse_hook.c src\ui\context_menu.c src\utils\localization.c src\utils\settings_store.c user32.lib advapi32.lib shell32.lib comctl32.lib
