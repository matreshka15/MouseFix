@echo off
call "%~dp0build_release.bat" ARM64
exit /b %errorlevel%
