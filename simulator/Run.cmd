@echo off
setlocal
title P4JK Pro - Windows Simulator
cd /d "%~dp0"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT goto fail
call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -no_logo
if errorlevel 1 goto fail
cd /d "%~dp0"
if not exist build\build.ninja (
 cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
 if errorlevel 1 goto fail
)
if /i "%~1"=="configure" exit /b 0
cmake --build build --target P4JK-Pro-Simulator --parallel 6
if errorlevel 1 goto fail
start "" "%~dp0build\P4JK-Pro-Simulator.exe"
exit /b 0
:fail
echo Simulator build failed. Close the old simulator before rebuilding.
pause
exit /b 1
