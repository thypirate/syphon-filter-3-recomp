@echo off
rem Build SyphonFilter3 Recompiled on this PC from your own disc (Windows x64).
rem   Build_From_Disc.cmd "C:\path\to\Syphon Filter 3 (USA).cue" ["C:\path\to\SCPH1001.BIN"]
rem Double-click works too: it asks for the CUE. With a BIOS path it also compiles the SCPH-1001 backend.
rem Runs psxrecomp_cli.py generate (checks the disc, recompiles the game into generated\) and rebuild
rem (downloads the portable cmake-clang toolchain once, builds build-release\SyphonFilter3_Recompiled.exe).
rem Nothing is uploaded anywhere; the disc and BIOS stay where they are.
setlocal EnableExtensions
cd /d "%~dp0"

set "DISC=%~f1"
set "BIOS="
if not "%~2"=="" set "BIOS=%~f2"
if not "%DISC%"=="" goto have_disc
set /p "DISC=Drag your Syphon Filter 3 (USA) .cue file here and press Enter: "
if not defined DISC goto no_disc
set "DISC=%DISC:"=%"
:have_disc
if not exist "%DISC%" goto no_disc
if not "%BIOS%"=="" if not exist "%BIOS%" goto no_bios

set "PY="
py -3 -c "import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)" >nul 2>nul
if not errorlevel 1 set "PY=py -3"
if not "%PY%"=="" goto have_py
python -c "import sys; sys.exit(0 if sys.version_info >= (3, 11) else 1)" >nul 2>nul
if not errorlevel 1 set "PY=python"
if "%PY%"=="" goto no_py
:have_py

for /f "usebackq delims=" %%v in ("VERSION") do set "VERSION=%%v"
echo == SyphonFilter3 Recompiled %VERSION%: build from "%DISC%"

if "%BIOS%"=="" %PY% psxrecomp\psxrecomp_cli.py generate --config game.toml --project-root "%CD%" --disc "%DISC%"
if not "%BIOS%"=="" %PY% psxrecomp\psxrecomp_cli.py generate --config game.toml --project-root "%CD%" --disc "%DISC%" --bios "%BIOS%"
if errorlevel 1 goto failed

rem Same flavor as the Windows packages: PGXP hooks built in (Smooth modes), ENHANCED execution, SDL3.
%PY% psxrecomp\psxrecomp_cli.py rebuild --config game.toml --project-root "%CD%" --build-dir build-release --exe-basename SyphonFilter3_Recompiled --no-pgo --cmake-extra=-DSF3_PGXP=ON --cmake-extra=-DPSX_EXECUTION_PROFILE=ENHANCED --cmake-extra=-DPSX_SDL_BACKEND=SDL3 --cmake-extra=-DPSX_PGXP_VARIANT=OFF --cmake-extra=-DPSX_GPU_DISPLAY_HISTORY=ON --cmake-extra=-DBUILD_TESTING=OFF --cmake-extra=-DPSX_GAME_VERSION=%VERSION%
if errorlevel 1 goto failed
if not exist "build-release\SyphonFilter3_Recompiled.exe" goto failed

rem The notes, as in the prebuilt Windows package. Players start SyphonFilter3_Recompiled.exe (its launcher).
if exist "packaging\windows\HOW_TO_RUN.txt" copy /y "packaging\windows\HOW_TO_RUN.txt" "build-release\" >nul
if exist "shaders\" xcopy /y /i /q "shaders" "build-release\shaders" >nul
if not exist "shaders\" if exist "packaging\windows\shaders\" xcopy /y /i /q "packaging\windows\shaders" "build-release\shaders" >nul

echo.
echo Done. The game is in "%CD%\build-release". See HOW_TO_RUN.txt there.
echo Start it with SyphonFilter3_Recompiled.exe in that folder (it opens now).
explorer /select,"%CD%\build-release\SyphonFilter3_Recompiled.exe"
pause
exit /b 0

:no_disc
echo Disc not found: "%DISC%"
goto usage
:no_bios
echo BIOS not found: "%BIOS%"
goto usage
:usage
echo Usage: Build_From_Disc.cmd "C:\path\to\Syphon Filter 3 (USA).cue" ["C:\path\to\SCPH1001.BIN"]
pause
exit /b 2
:no_py
echo Python 3.11 or newer is required: https://www.python.org/downloads/windows/
echo Tick "Add python.exe to PATH" in the installer, then run this again.
pause
exit /b 2
:failed
echo.
echo The build failed. The messages above say which step stopped.
pause
exit /b 1
