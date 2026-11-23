@echo off
setlocal
set PATH=C:\Users\Administrator\scoop\apps\msys2\current\ucrt64\bin;%PATH%
cd /d %~dp0
ctest --test-dir build --output-on-failure
