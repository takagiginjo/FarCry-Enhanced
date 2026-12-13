@echo off
setlocal
cd /d "%~dp0"
if not exist DisruptShaderDumps\ (
 echo No captures found. Run Watch Dogs and press Ctrl+F6 in gameplay.
 pause
 exit /b 1
)
DisruptDisassemble.exe DisruptShaderDumps
if errorlevel 1 echo Some shaders could not be disassembled; raw DXBC retained.
powershell -NoProfile -Command "Compress-Archive -Path 'DisruptShaderDumps' -DestinationPath 'DisruptShaderDumps.zip' -Force"
if errorlevel 1 (echo ZIP failed & pause & exit /b 1)
echo Send DisruptShaderDumps.zip and ReShade.log.
pause
