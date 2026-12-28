@echo off
cd /d "%~dp0"
python -B operations.py
if errorlevel 1 pause
