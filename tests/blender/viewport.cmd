@echo off
setlocal
cd /d "%~dp0"
set "BLENDER=%~dp0blender-3.6.23-windows-x64\blender.exe"
if not "%~1"=="" set "BLENDER=%~f1"
if not exist "%BLENDER%" exit /b 2
set "MODE="
if /i "%~2"=="timing" set "MODE=timing"
if not exist "result" mkdir "result"
echo PENDING > "result\status.txt" || exit /b 3
"%BLENDER%" --factory-startup --disable-autoexec -noaudio --window-geometry 0 0 960 720 --python-exit-code 5 --python "%~dp0blender-gl.py" -- "%~dp0result" %MODE% > "result\blender.log" 2>&1
set "RC=%ERRORLEVEL%"
type "result\blender.log"
if not "%RC%"=="0" exit /b %RC%
for /f "usebackq tokens=1,2" %%a in ("result\status.txt") do if "%%a %%b"=="PW_BLENDER OK" exit /b 0
exit /b 1
