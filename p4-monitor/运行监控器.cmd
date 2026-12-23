@echo off
setlocal
cd /d "%~dp0"
python -c "import serial" >nul 2>nul
if errorlevel 1 (
    echo 正在安装串口依赖 pyserial...
    python -m pip install -r requirements.txt
    if errorlevel 1 (
        echo 安装失败。请检查 Python 和网络后重试。
        pause
        exit /b 1
    )
)
python p4_monitor.py
if errorlevel 1 pause
