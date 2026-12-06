# App icon source

The app icon (`psxrecomp.ico`, `psxrecomp.png`, `psxrecomp.svg`) is built from
the official Syphon Filter 3 logo (small sizes) and the game's cover art (large sizes).

- **Logo image (16-64 px):** <https://image.api.playstation.com/vulcan/ap/rnd/202210/2723/chpsx8xwojSX0W1QcM2pJW2o.png>
  (1324x592 transparent logo PNG, the "syphon filter 3" wordmark over a blue swirl)
- **Found on:** the PlayStation Store page for the Syphon Filter 3 Classics re-release,
  <https://store.playstation.com/en-gb/concept/10005946>
- **Cover image (128 px and up):** <https://image.api.playstation.com/vulcan/ap/rnd/202210/2723/bTK3DgMPjGGBLxDOBAuiQGqI.png>
  (1024x1024 square cover from the same store page; it is served as JPEG despite the
  `.png` name). It is cropped evenly by 3% on every side so the key art fills the
  tile, not stretched, and framed in the same rounded dark tile and green rim as the
  emblem.
- **What was used:** only the chrome "3" numeral at the right of the wordmark, logo
  pixel region x 1030-1240, y 160-470. It was separated from the blue swirl by
  colour (the chrome and its dark bevel are low saturation, the swirl is blue), and
  the syringe that crosses the numeral was kept only inside the numeral's width.
- **What was added:** a dark rounded-square background, a green glow behind the
  numeral and a thin green rim, taken from the logo's green. None of that comes from
  the source image.
- **Sizes:** the `.ico` holds 16, 24, 32, 48, 64, 128 and 256 px. The 16 and 24 px
  images use a bolder version of the numeral so it stays readable at that size; 32-64
  px use the emblem; 128 and 256 px use the cover. `psxrecomp.png` (window icon and
  AppImage icon) is the 512 px cover tile, because linuxdeploy rejects larger AppImage
  icons. `psxrecomp.svg` wraps a 256 px cover tile, since the artwork is raster.

Syphon Filter and its logo and cover artwork are © Sony Interactive Entertainment LLC.
The game was developed by Eidetic (now Bend Studio). This is an unofficial,
noncommercial fan port with no affiliation with Sony or Bend Studio. The logo and
cover are used only to identify the game the port runs, and they will be removed if
the rights holder asks.

## README and launcher cover

`syphon-filter3_front.jpg` is the same 1024x1024 store cover, unedited. The README shows it as is. The launcher's
box art, `launcher_assets/img/boxart.tga` (game CMakeLists.txt `LAUNCHER_BOXART`), is that cover scaled to 512x512
and saved as an RLE TGA, nothing else changed:
`python -I -c "from PIL import Image; Image.open('assets/syphon-filter3_front.jpg').convert('RGB').resize((512, 512), Image.LANCZOS).save('launcher_assets/img/boxart.tga', rle=True)"`.

## Regenerating

`tools/icon/emblem.py COVER LOGO OUTDIR` builds the 1024 px masters from the store cover and logo above
(download them yourself; they are not committed), then `tools/icon/export.py NAVY_MASTER SMALL_MASTER COVER
assets PREVIEW.png` writes the `.ico`/`.png`/`.svg` (emblem at 16-64 px, cover at 128 px and up) and a
preview. Run emblem.py with `uv run --with pillow python -I` and export.py with
`uv run --with pillow --with imagequant python -I` (libimagequant shrinks the PNG and SVG).
