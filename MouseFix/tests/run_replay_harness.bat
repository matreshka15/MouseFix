@echo off
rem ============================================================================
rem MouseFix drag-release replay harness gate.
rem
rem REQUIRES AN INTERACTIVE DESKTOP. The harness installs a real WH_MOUSE_LL
rem hook and injects real mouse input into a small window it owns, so it
rem cannot run in CI or over a headless/remote session. This is a MANUAL,
rem local release-checklist gate, not a CI step: CI only compiles the harness
rem (build_harness.bat) as a build gate.
rem
rem Usage: run_replay_harness.bat [race]
rem   (no argument)  basic replay check
rem   race           replay/click race check
rem
rem Exit code 0 means the harness printed RESULT: PASS; any other code fails.
rem ============================================================================
setlocal
call "%~dp0..\..\build_harness.bat"
if errorlevel 1 exit /b 1
cd /d "%~dp0"
"%~dp0replay_harness.exe" %*
exit /b %ERRORLEVEL%
