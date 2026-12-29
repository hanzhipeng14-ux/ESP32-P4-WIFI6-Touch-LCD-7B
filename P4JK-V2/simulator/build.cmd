@echo off
setlocal
cd /d "%~dp0.."
set "PATH=%CD%\.sdk\tools\tools\cmake\4.0.3\bin;%CD%\.sdk\tools\tools\ninja\1.12.1;%PATH%"
for /f "usebackq tokens=*" %%V in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%V"
if not defined VSROOT goto failed
call "%VSROOT%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 || goto failed
cmake -S simulator -B output/simulator -G Ninja -DCMAKE_BUILD_TYPE=Debug || goto failed
cmake --build output/simulator -j 10 || goto failed
if "%~1"=="--verify" exit /b 0
output\simulator\P4Simulator.exe
if not errorlevel 1 exit /b 0
:failed
echo P4 Simulator failed. See the error above.
if /i not "%~1"=="--verify" pause
exit /b 1
