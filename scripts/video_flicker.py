"""Flicker analysis of a gameplay screen recording (needs numpy + opencv-python-headless, e.g. build-win-tools/venv).

Usage (from the repo root):
  python scripts/video_flicker.py "gameplay-recording/montana bunker.mp4" [--out analysis/recordings/NAME]

Smooth Motion presents 60 frames a second in a fixed cadence: one game frame, then two in-betweens (alpha 1/3, 2/3).
A 30 fps recording samples every other present, so it still sees the three kinds in turn, one each per three
recorded frames. Anything one kind draws differently (brighter, darker, missing, moved) then repeats every third
recorded frame: a period-3 component. This script measures it per region over sliding windows (the recorder is not
locked to the game, so the phase drifts slowly), and also finds one-frame flashes (a frame unlike both neighbours
while they agree).

Output in --out: report.json (global brightness trace with its period-3 amplitude per second, the strongest
period-3 regions and the flash frames), p3_map.jpg (period-3 strength over a frame from the strongest second),
sheet.jpg (one frame every 2 s), flash_NNNN.jpg (prev / frame / next of the worst flash frames).
"""

import argparse
import json
from pathlib import Path

import cv2
import numpy as np

W, H = 320, 176          # analysis resolution
WIN = 30                 # frames per period-3 window (1 s at 30 fps)
GRID = 16                # region cells for the report (W/GRID x H/GRID)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("video", type=Path)
    ap.add_argument("--out", type=Path)
    ap.add_argument("--flashes", type=int, default=8)
    a = ap.parse_args()
    out = (a.out or Path("analysis/recordings") / a.video.stem.replace(" ", "_")).resolve()
    out.mkdir(parents=True, exist_ok=True)
    cap = cv2.VideoCapture(str(a.video))
    fps = cap.get(cv2.CAP_PROP_FPS) or 30.0
    small, full_keep, sheet = [], {}, []
    i = 0
    while True:
        ok, fr = cap.read()
        if not ok:
            break
        g = cv2.cvtColor(cv2.resize(fr, (W, H), interpolation=cv2.INTER_AREA), cv2.COLOR_BGR2GRAY)
        small.append(g.astype(np.float32))
        if i % int(2 * fps) == 0:
            sheet.append(cv2.resize(fr, (480, int(480 * fr.shape[0] / fr.shape[1]))))
        i += 1
    n = len(small)
    if n < WIN + 2:
        raise SystemExit(f"only {n} frames")
    F = np.stack(small)                                    # n x H x W
    lum = F.mean(axis=(1, 2))
    w3 = np.exp(-2j * np.pi * np.arange(WIN) / 3.0)
    # Period-3 amplitude per window and pixel: |sum f_i e^(-2 pi i k/3)| * 2 / WIN, i.e. the peak-to-mean swing.
    p3 = np.zeros((H, W), np.float32)
    per_sec, starts = [], range(0, n - WIN + 1, WIN // 2)
    best = (0.0, 0)
    for s in starts:
        blk = F[s:s + WIN]
        amp = np.abs(np.tensordot(w3, blk, axes=(0, 0))) * 2.0 / WIN
        p3 += amp.astype(np.float32)
        g_amp = float(np.abs(np.dot(w3, lum[s:s + WIN])) * 2.0 / WIN)
        per_sec.append({"t": round(s / fps, 1), "global_p3": round(g_amp, 2), "region_p3_max": round(float(amp.max()), 1)})
        if amp.max() > best[0]:
            best = (float(amp.max()), s)
    p3 /= len(starts)
    # Regions
    cells = []
    for y in range(0, H, GRID):
        for x in range(0, W, GRID):
            cells.append((float(p3[y:y + GRID, x:x + GRID].mean()), x, y))
    cells.sort(reverse=True)
    # One-frame flashes (difference to both neighbours while they agree), on the analysis resolution.
    flashes = []
    for k in range(1, n - 1):
        p, c, nx = F[k - 1], F[k], F[k + 1]
        m = (np.abs(c - p) > 40) & (np.abs(c - nx) > 40) & (np.abs(p - nx) <= 15)
        cnt = int(m.sum())
        if cnt:
            ys, xs = np.nonzero(m)
            flashes.append({"frame": k, "t": round(k / fps, 2), "px": cnt,
                            "bbox": [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())],
                            "darker": round(float((c[m] < p[m]).mean()), 2)})
    flashes.sort(key=lambda r: -r["px"])
    # Images: p3 map over the frame at the strongest window, sheet, flash triptychs.
    cap = cv2.VideoCapture(str(a.video))
    want = {best[1] + WIN // 2} | {r["frame"] + d for r in flashes[: a.flashes] for d in (-1, 0, 1)}
    k = 0
    while want:
        ok, fr = cap.read()
        if not ok:
            break
        if k in want:
            full_keep[k] = cv2.resize(fr, (960, int(960 * fr.shape[0] / fr.shape[1])))
            want.discard(k)
        k += 1
    base = full_keep.get(best[1] + WIN // 2)
    if base is not None:
        heat = cv2.resize(np.clip(p3 * 255.0 / max(1.0, float(np.percentile(p3, 99.5))), 0, 255).astype(np.uint8),
                          (base.shape[1], base.shape[0]))
        cv2.imwrite(str(out / "p3_map.jpg"), cv2.addWeighted(base, 0.55, cv2.applyColorMap(heat, cv2.COLORMAP_JET), 0.45, 0))
    if sheet:
        rows = [np.hstack(sheet[r:r + 4] + [np.zeros_like(sheet[0])] * (4 - len(sheet[r:r + 4])))
                for r in range(0, len(sheet), 4)]
        cv2.imwrite(str(out / "sheet.jpg"), np.vstack(rows))
    for old in out.glob("flash_*.jpg"):
        old.unlink()
    for r in flashes[: a.flashes]:
        trip = [full_keep.get(r["frame"] + d) for d in (-1, 0, 1)]
        if all(t is not None for t in trip):
            cv2.imwrite(str(out / f"flash_{r['frame']:04d}.jpg"), np.hstack(trip))
    sx, sy = 2560 / W, 1392 / H
    report = {
        "video": str(a.video), "frames": n, "fps": fps,
        "global_p3_mean": round(float(np.mean([s["global_p3"] for s in per_sec])), 2),
        "strongest_window_t": round(best[1] / fps, 1),
        "per_window": per_sec,
        "top_regions": [{"p3": round(v, 2), "x": x, "y": y, "x_rec": int(x * sx), "y_rec": int(y * sy)}
                        for v, x, y in cells[:8]],
        "flashes": len(flashes), "worst_flashes": flashes[:12],
    }
    (out / "report.json").write_text(json.dumps(report, indent=1))
    print(json.dumps({k: report[k] for k in ("frames", "global_p3_mean", "strongest_window_t", "flashes")}))
    print("top regions (p3 amplitude, analysis x,y):", [(r["p3"], r["x"], r["y"]) for r in report["top_regions"][:6]])
    print("worst flashes:", [(r["t"], r["px"], r["darker"]) for r in flashes[:6]])
    print("output in", out)


if __name__ == "__main__":
    main()
