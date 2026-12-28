@echo off
setlocal
cd /d "%~dp0" || exit /b 1
title P4JK-V2 INCREMENTAL BUILD + APP FLASH COM6
set "PYTHONUTF8=1"
set "PYTHONUNBUFFERED=1"
".sdk\tools\python_env\idf6.0_py3.12_env\Scripts\python.exe" -B -u tools\build_flash.py
set "rc=%errorlevel%"
echo.
echo Build + flash exit code: %rc%
pause
exit /b %rc%
