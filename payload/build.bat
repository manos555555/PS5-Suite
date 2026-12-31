@echo off
REM PS5 Suite payload - build from Windows.
REM Needs WSL with the ps5-payload-dev SDK in /opt/ps5-payload-sdk

where wsl >nul 2>nul
if %ERRORLEVEL% NEQ 0 (
    echo ERROR: WSL is not installed or not in PATH
    pause
    exit /b 1
)

REM WSL starts in the Windows folder we are in, so no path has to be written here.
cd /d "%~dp0"
wsl bash ./build.sh

if %ERRORLEVEL% EQU 0 (
    echo.
    echo Build successful: ps5_suite_server.elf
    echo Send it to the console's ELF loader, port 9021.
) else (
    echo.
    echo Build FAILED. Is the SDK installed in WSL?
    echo   https://github.com/ps5-payload-dev/sdk
)

pause
