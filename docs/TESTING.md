# Test runs

An environment variable overrides a launcher option for one run. The saved settings do not change. In Git Bash, from
the project folder:

```bash
SF3_60FPS=0 build-win-pgxp/SyphonFilter3_Recompiled.exe
```

| Variable | Values | What it overrides |
|---|---|---|
| `SF3_60FPS` | `1`, `0` | Smooth 60 fps |
| `SF3_SMOOTH_FADES` | `1`, `0` | Full-screen fades at 60 fps |
| `SF3_WIDESCREEN` | `16:9`, `21:9`, `4:3`, `fit` | Aspect ratio |
| `SF3_SIDE_FILL` | `black`, `mirror`, `stretch`, `repeat` | Side bars of 4:3 pictures |
| `SF3_MOVIE_FIT` | `full`, `original` | Movie size |
| `SF3_CAMERA_COLLISION` | `0` | Camera wall collision: off |
| `SF3_STEADY_CAMERA` | `1`, `0` | Steady camera |
| `SF3_RIGHT_STICK_CAMERA` | `1`, `0` | Right stick orbits the camera |
| `SF3_NEAR_CLIP` | `0` | Near-wall drawing: off |
| `SF3_FULL_MODELS` | `1`, `0` | Distant characters with their full model |
| `SF3_CHAR_GEOMETRY` | `corrected`, `original` | How characters are drawn |
| `SF3_CHAR_PGXP` | `1` | The same as `SF3_CHAR_GEOMETRY=corrected` |
| `SF3_CHAR_DEPTH` | `1`, `0` | Character depth test |
| `PSX_PGXP_WELD` | `1`, `0` | Weld seams between character parts |
| `PSX_PGXP_CULLING` | `1`, `0` | Precise culling |
