@echo off
setlocal
rem Smooth Motion test: Playtest.cmd with two in-between frames per game frame (20 -> 60 fps).
set "SF3_60FPS=1"
choice /c 12Q /n /m "Smooth Motion test. [1] VSync off  [2] VSync on  [Q] Quit: "
set "PICK=%ERRORLEVEL%"
set "SF3_VSYNC=0"
if "%PICK%"=="2" set "SF3_VSYNC=1"
if "%PICK%"=="3" exit /b 0
if not "%PICK%"=="1" if not "%PICK%"=="2" exit /b 2
call "%~dp0Playtest.cmd" %*
exit /b %ERRORLEVEL%
