@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0MouseFix"
cl /nologo /W3 /DMOUSEFIX_TESTING /Fe:tests\test_smart_drag_new.exe tests\test_smart_drag.c src\core\debouncer.c src\utils\review_prompt.c src\utils\review_gate.c user32.lib
