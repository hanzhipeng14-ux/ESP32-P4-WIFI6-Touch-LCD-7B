@echo off
setlocal
title P4JK Pro - Update
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Update-Pro.ps1" -BuildOnly
if errorlevel 1 (
  pause
  exit /b 1
)
exit /b 0
