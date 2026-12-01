@echo off
setlocal
set "SF3_FULLSCREEN=0"
set "SF3_SMOOTH=0"
set "SF3_DEPTH="
set "SF3_GEOMETRY="
set "SF3_WIDESCREEN="

echo Syphon Filter 3 playtest
choice /c 12Q /n /m "[1] 1080p  [2] 1440p  [Q] Quit: "
set "PICK=%ERRORLEVEL%"
if "%PICK%"=="1" set "SF3_RES=1080p"
if "%PICK%"=="2" set "SF3_RES=1440p"
if "%PICK%"=="3" exit /b 0
if not "%PICK%"=="1" if not "%PICK%"=="2" exit /b 2

choice /c 1234Q /n /m "[1] Classic  [2] Smooth  [3] Smooth, original geometry (faces never split)  [4] Smooth + depth buffer (experimental: sky/face/floor glitches)  [Q] Quit: "
set "PICK=%ERRORLEVEL%"
if "%PICK%"=="2" set "SF3_SMOOTH=1"
if "%PICK%"=="3" (
    set "SF3_SMOOTH=1"
    set "SF3_GEOMETRY=0"
)
if "%PICK%"=="4" (
    set "SF3_SMOOTH=1"
    set "SF3_DEPTH=on"
)
if "%PICK%"=="5" exit /b 0
if not "%PICK%"=="1" if not "%PICK%"=="2" if not "%PICK%"=="3" if not "%PICK%"=="4" exit /b 2

choice /c 12Q /n /m "[1] 4:3  [2] 16:9  [Q] Quit: "
set "PICK=%ERRORLEVEL%"
set "SF3_WIDESCREEN="
if "%PICK%"=="2" set "SF3_WIDESCREEN=16:9"
if "%PICK%"=="3" exit /b 0
if not "%PICK%"=="1" if not "%PICK%"=="2" exit /b 2

echo Launching %SF3_RES% in windowed mode.
call "%~dp0launch.cmd" %*
exit /b %ERRORLEVEL%
