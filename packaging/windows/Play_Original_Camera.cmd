@echo off
setlocal
set "SF3_CAMERA_COLLISION=0"
call "%~dp0Playtest.cmd" %*
exit /b %ERRORLEVEL%
