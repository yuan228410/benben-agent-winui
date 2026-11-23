@echo off
setlocal
set PATH=C:\Users\Administrator\scoop\apps\msys2\current\ucrt64\bin;%PATH%
cd /d %~dp0
if /I "%~1"=="--upx" set BENBEN_UPX=1
echo [RELEASE] configuring...
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DBENBEN_STATIC=ON
if errorlevel 1 goto :fail
cmake --build build-release
if errorlevel 1 goto :fail
if not defined BENBEN_UPX goto :done
where upx >nul 2>nul
if errorlevel 1 goto :done
upx -t build-release\benben-agent.exe >nul 2>nul
if not errorlevel 1 goto :done
echo [RELEASE] packing with UPX...
upx --best --lzma build-release\benben-agent.exe
if errorlevel 1 goto :fail
:done
echo BUILD OK: build-release\benben-agent.exe
exit /b 0
:fail
echo BUILD FAILED
exit /b 1
