@echo off
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
cd /d "%~dp0MouseFix"
msbuild MouseFix.sln /m /p:Configuration=Release /p:Platform=ARM64 /v:minimal
