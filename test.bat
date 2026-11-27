@echo off
setlocal
cd /d %~dp0
call "%~dp0tools\find-msys2.bat"
if errorlevel 1 exit /b 1
ctest --test-dir build --output-on-failure
