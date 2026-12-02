@echo off
setlocal
set "SF3_CHAR_GEOMETRY=smooth"
call "%~dp0Playtest.cmd" %*
exit /b %ERRORLEVEL%
