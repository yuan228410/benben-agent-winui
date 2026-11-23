@echo off
setlocal
set PATH=C:\Users\Administrator\scoop\apps\msys2\current\ucrt64\bin;%PATH%
cd /d %~dp0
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
