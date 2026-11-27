@echo off
rem Locate an MSYS2 UCRT64 toolchain and prepend it to PATH.
rem Override with: set MSYS2_ROOT=C:\path\to\msys64

set "MSYS2_BIN="
if defined MSYS2_ROOT if exist "%MSYS2_ROOT%\ucrt64\bin\g++.exe" (
    set "MSYS2_BIN=%MSYS2_ROOT%\ucrt64\bin"
    goto :found
)

for %%D in (
    "D:\scoop\apps\msys2\current\ucrt64\bin"
    "%USERPROFILE%\scoop\apps\msys2\current\ucrt64\bin"
    "C:\msys64\ucrt64\bin"
    "C:\msys2\ucrt64\bin"
    "D:\msys64\ucrt64\bin"
    "%ProgramFiles%\msys64\ucrt64\bin"
    "%LOCALAPPDATA%\Programs\msys64\ucrt64\bin"
) do (
    if not defined MSYS2_BIN if exist "%%~D\g++.exe" set "MSYS2_BIN=%%~D"
)
if defined MSYS2_BIN goto :found

for /f "delims=" %%I in ('where g++.exe 2^>nul') do (
    if not defined MSYS2_BIN if exist "%%~dpIcmake.exe" set "MSYS2_BIN=%%~dpI"
)
if defined MSYS2_BIN goto :found

echo [ERROR] MSYS2 UCRT64 toolchain not found.
echo         Install MSYS2 UCRT64 or set MSYS2_ROOT to the MSYS2 root.
exit /b 1

:found
set "PATH=%MSYS2_BIN%;%PATH%"
echo [INFO] MSYS2 toolchain: %MSYS2_BIN%
exit /b 0
