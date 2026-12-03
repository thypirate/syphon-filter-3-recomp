@echo off
rem Test launcher: boots straight in (--no-launcher) with settings forced through environment variables,
rem which win over the in-game launcher's saved choices. Players run SyphonFilter3_Recompiled.exe instead
rem and pick settings in its launcher. Playtest.cmd (and the test .cmd files that call it) set these:
rem   SF3_RES        internal resolution: 720p, 1080p, 1440p, 4k (default 1080p)
rem   SF3_FULLSCREEN 1 = borderless fullscreen (--game-mode), 0 = window
rem   SF3_SMOOTH     1 = PGXP sub-pixel geometry (no wobble), perspective-correct textures,
rem                  stable texture filtering. Original models and textures. 0 = original PS1 rendering
rem   SF3_POLISH     0 = in Smooth, keep PS1 dithering and skip the polish shader (default 1: fine
rem                  dithering, light sharpening and colour on 3D only; shaders\polish.pfx)
rem   SF3_WIDESCREEN 16:9 = wider view in 3D gameplay (menus, briefings, movies stay 4:3);
rem                  unset = original 4:3. Read by the game's sf3.enhancement.widescreen package.
rem   SF3_GEOMETRY   0 = in Smooth, keep the original PS1 geometry (no sub-pixel correction): models wobble like
rem                  the original but faces never split; textures, filtering and polish stay
rem   SF3_DEPTH      on = also use the PGXP depth buffer (off by default: it draws the Costa Rica sky
rem                  inside the plane, and the PS1 draw order is what the game was built for)
rem   SF3_60FPS      1 = Smooth Motion: two in-between frames per game frame (20 -> 60 fps, experimental).
rem                  Read by the game's sf3.enhancement.smooth-motion package; 0 or unset = original 20 fps
rem   SF3_VSYNC      1 = driver vsync (default 0: the game paces itself at 60 Hz; possible tearing)
rem Optional arguments: "C:\path\to\disc.cue" "C:\path\to\SCPH1001.BIN"
setlocal
if "%SF3_RES%"=="" set "SF3_RES=1080p"
set "DISC=%USERPROFILE%\Downloads\Syphon Filter 3 (USA)\Syphon Filter 3 (USA).cue"
set "BIOS=%USERPROFILE%\Downloads\SCPH1001.BIN"
if not "%~1"=="" set "DISC=%~f1"
if not "%~2"=="" set "BIOS=%~f2"
if not exist "%DISC%" (
    echo CUE not found: "%DISC%"
    echo Pass it as the first argument, e.g. Play_1080p.cmd "C:\Games\Syphon Filter 3 (USA).cue"
    pause
    exit /b 2
)
if not exist "%BIOS%" (
    echo BIOS not found: "%BIOS%"
    echo Pass it as the second argument, e.g. Play_1080p.cmd "C:\...\disc.cue" "C:\...\SCPH1001.BIN"
    pause
    exit /b 2
)
set "PSX_INTERNAL_RESOLUTION=%SF3_RES%"
set "PSX_SUPERSAMPLE=1"
set "PSX_AA_MODE=off"
set "PSX_DYNRES=0"
set "PSX_LOW_LATENCY_INPUT=1"
set "PSX_VSYNC=0"
if "%SF3_VSYNC%"=="1" set "PSX_VSYNC=1"
set "PSX_RENDER_THREAD=0"
set "PSX_PRESENT_THREAD=0"
if "%SF3_SMOOTH%"=="1" (
    set "PSX_GEOMETRY_CORRECTION=1"
    set "PSX_PERSPECTIVE_TEXTURING=1"
    set "PSX_PGXP_DEPTH=0"
    if /i "%SF3_DEPTH%"=="on" set "PSX_PGXP_DEPTH=1"
    set "PSX_PGXP_WELD=1"
    set "PSX_TEXTURE_FILTER=2"
    set "PSX_DITHERING=1"
    set "PSX_POST_SHADER="
    if not "%SF3_POLISH%"=="0" set "PSX_DITHERING=2"
    if not "%SF3_POLISH%"=="0" set "PSX_POST_SHADER=%~dp0shaders\polish.pfx"
    if "%SF3_GEOMETRY%"=="0" set "PSX_GEOMETRY_CORRECTION=0"
    if "%SF3_GEOMETRY%"=="0" set "PSX_PGXP_WELD=0"
    if "%SF3_GEOMETRY%"=="0" if not "%SF3_POLISH%"=="0" set "PSX_POST_SHADER=%~dp0shaders\polish_all.pfx"
) else (
    set "PSX_GEOMETRY_CORRECTION=0"
    set "PSX_PERSPECTIVE_TEXTURING=0"
    set "PSX_PGXP_DEPTH=0"
    set "PSX_PGXP_WELD=0"
    set "PSX_TEXTURE_FILTER=0"
    set "PSX_DITHERING=1"
    set "PSX_POST_SHADER="
)
set "MODE="
if "%SF3_FULLSCREEN%"=="1" set "MODE=--game-mode"
pushd "%~dp0" || exit /b 3
"SyphonFilter3_Recompiled.exe" --no-launcher %MODE% --game "game.toml" --renderer opengl --bios "%BIOS%" --disc "%DISC%"
set "RESULT=%ERRORLEVEL%"
popd
exit /b %RESULT%
