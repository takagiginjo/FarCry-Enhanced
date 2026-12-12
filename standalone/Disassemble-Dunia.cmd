@echo off
setlocal
"%~dp0DuniaDisassemble.exe" "%~dp0DuniaShaderDumps"
if errorlevel 1 echo Some shaders were not disassembled. Raw DXBC files remain available.
powershell -NoProfile -Command "Compress-Archive -Path '%~dp0DuniaShaderDumps' -DestinationPath '%~dp0DuniaShaderDumps.zip' -Force"
echo Send DuniaShaderDumps.zip and ReShade.log for analysis.
pause
