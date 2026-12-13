@echo off
setlocal
cd /d "%~dp0"
if not exist KyratShaderDumps\ (
 echo No captures found. Run Far Cry 4 and press Ctrl+F6 in gameplay.
 pause
 exit /b 1
)
KyratDisassemble.exe KyratShaderDumps
if errorlevel 1 echo Some shaders could not be disassembled; raw DXBC retained.
powershell -NoProfile -Command "Compress-Archive -Path 'KyratShaderDumps' -DestinationPath 'KyratShaderDumps.zip' -Force"
if errorlevel 1 (echo ZIP failed & pause & exit /b 1)
echo Send KyratShaderDumps.zip and ReShade.log.
pause
