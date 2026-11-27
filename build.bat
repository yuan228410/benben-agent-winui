@echo off
setlocal
cd /d %~dp0
call "%~dp0tools\find-msys2.bat"
if errorlevel 1 goto :fail
echo [DEBUG] configuring...
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DBENBEN_STATIC=ON
if errorlevel 1 goto :fail
cmake --build build
if errorlevel 1 goto :fail
echo BUILD OK: build\benben-agent.exe
exit /b 0
:fail
echo BUILD FAILED
exit /b 1
