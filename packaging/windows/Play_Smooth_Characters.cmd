@echo off
setlocal
set "SF3_CHAR_GEOMETRY=anchor"
call "%~dp0Playtest.cmd" %*
exit /b %ERRORLEVEL%
