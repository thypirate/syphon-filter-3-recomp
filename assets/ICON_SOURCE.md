# App icon source

The app icon (`psxrecomp.ico`, `psxrecomp.png`, `psxrecomp.svg`) is built from the official Syphon Filter 3 logo
only. No cover art is used in it.

- **Logo image:** <https://image.api.playstation.com/vulcan/ap/rnd/202210/2723/chpsx8xwojSX0W1QcM2pJW2o.png>
  (1324x592 transparent logo PNG, the "syphon filter 3" wordmark over a blue swirl)
- **Found on:** the PlayStation Store page for the Syphon Filter 3 Classics re-release,
  <https://store.playstation.com/en-gb/concept/10005946>
- **What was used:** only the chrome "3" numeral at the right of the wordmark, logo
  pixel region x 1030-1240, y 160-470. It was separated from the blue swirl by
  colour (the chrome and its dark bevel are low saturation, the swirl is blue), and
  the syringe that crosses the numeral was kept only inside the numeral's width.
- **What was added:** a dark rounded-square background, a green glow behind the
  numeral and a thin green rim, taken from the logo's green. None of that comes from
  the source image.
- **Sizes:** the `.ico` holds 16, 24, 32, 48, 64, 128 and 256 px. The 16 and 24 px
  images use a bolder version of the numeral so it stays readable at that size; 32 px
  and up use the emblem. `psxrecomp.png` (window icon and AppImage icon) is the 512 px
  emblem, because linuxdeploy rejects larger AppImage icons. `psxrecomp.svg` wraps a
  256 px emblem, since the artwork is raster.

Syphon Filter and its logo and cover artwork are © Sony Interactive Entertainment LLC.
The game was developed by Eidetic (now Bend Studio). This is an unofficial,
noncommercial fan port with no affiliation with Sony or Bend Studio. The logo and
cover are used only to identify the game the port runs, and they will be removed if
the rights holder asks.

## README cover

`syphon-filter3_front.jpg` is the square cover from the same store page
(<https://image.api.playstation.com/vulcan/ap/rnd/202210/2723/bTK3DgMPjGGBLxDOBAuiQGqI.png>, served as JPEG despite
the `.png` name), scaled from 1024x1024 to 512x512, the width the README shows it at. Nothing else is changed. It is
used only in the README.

## Launcher cover

The launcher comes with no box art: the game's `CMakeLists.txt` passes no `LAUNCHER_BOXART`, so the launcher draws
its own placeholder. A player can show their own cover by putting a PNG, JPG or TGA image in
`build-release/artwork/SCUS-94640/` next to the exe; a file with `front` in its name is shown first.

## Regenerating

`tools/icon/emblem.py LOGO OUTDIR` builds the 1024 px masters (`emblem_navy.png`, `emblem_small.png`) from the logo
above (download it yourself; it is not committed), then `tools/icon/export.py NAVY_MASTER SMALL_MASTER assets
PREVIEW.png` writes the `.ico`/`.png`/`.svg` and a preview. Run emblem.py with `uv run --with pillow python -I` and
export.py with `uv run --with pillow --with imagequant python -I` (libimagequant shrinks the PNG and SVG).
