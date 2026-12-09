@echo off
setlocal
call "%~dp0..\..\build_test.bat" || exit /b 1
"%~dp0test_smart_drag_new.exe" > "%~dp0test_output.txt" 2>&1
set "RC=%ERRORLEVEL%"
type "%~dp0test_output.txt"
findstr /C:"FAIL:" "%~dp0test_output.txt" >nul && set "RC=1"
findstr /C:"failed)" "%~dp0test_output.txt" >nul && set "RC=1"
exit /b %RC%
