@echo off
setlocal
cd /d "%~dp0" || exit /b 1
title P4JK-V2  ESP-IDF 6.0.3  FULL REBUILD ONLY
set "PYTHONUTF8=1"
set "PYTHONUNBUFFERED=1"
python -B -u tools\build_v2.py --full "%~1"
set "rc=%errorlevel%"
echo.
echo Full build exit code: %rc%
pause
exit /b %rc%
