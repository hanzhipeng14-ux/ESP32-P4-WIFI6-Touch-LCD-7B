@echo off
setlocal
cd /d "%~dp0" || exit /b 1
title P4JK-V2  ESP-IDF 6.0.3  INCREMENTAL BUILD ONLY
set "PYTHONUTF8=1"
set "PYTHONUNBUFFERED=1"
python -B -u tools\build_v2.py "%~1"
set "rc=%errorlevel%"
echo.
echo Build process exit code: %rc%
pause
exit /b %rc%
