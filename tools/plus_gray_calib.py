#!/usr/bin/env python3
"""Gray calibration of the E-Ink 4 Plus panel from photos of the S7 card (design/004 §6).

    plus_gray_calib.py analyze PHOTO... [--path-for-map 2] [--json out.json]
    plus_gray_calib.py synth OUT.png --path N [--seed S]     # fake photo of the card, to test the pipeline
    plus_gray_calib.py card OUT.png --path N                 # the card itself at 1 px per panel pixel

Needs numpy, Pillow and scipy. HEIC photos are converted with macOS `sips` first.

The card geometry repeats examples/panel_spike_s31/main/s7_card.h (portrait 684 x 1216 px): four black fiducial
squares, 16 patches of waveform levels 0..15 on white, and 1..3 path marks at the bottom (1 = CLEAN from white,
2 = GRAY from white, 3 = GRAY from mid gray). For each photo the script finds the fiducials, fits the homography
card -> photo, takes the median of each patch's centre in linear luminance, divides by the paper around that
patch (removes uneven light), and converts to L* with paper = 100. Per path it reports the mean and spread over
the shots, and builds the level map: input level i aims at an L* evenly spaced between black (level 0) and paper,
the nearest measured waveform level is chosen, then forced non-decreasing.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

import numpy as np
from PIL import Image
from scipy import ndimage

W, H = 684, 1216
FID, FID_INSET = 64, 32
DOT, DOT_PX, DOT_PY = 24, 104, 40
PW, PH, PX0, PY0, PDX, PDY = 124, 208, 72, 150, 139, 234
MARK_PY, MARK_CX, MARK_DX = 1092, 342, 48
PATH_NAMES = {1: "CLEAN from white", 2: "GRAY from white", 3: "GRAY from mid gray"}


def fid_rects():
    fx, fy = W - FID_INSET - FID, H - FID_INSET - FID
    return [(FID_INSET, FID_INSET), (fx, FID_INSET), (FID_INSET, fy), (fx, fy)]   # TL, TR, BL, BR


def patch_rect(level):
    r, c = divmod(level, 4)
    return PX0 + c * PDX, PY0 + r * PDY


def mark_xs(n):
    x0 = MARK_CX - (n * MARK_DX - (MARK_DX - DOT)) // 2
    return [x0 + i * MARK_DX for i in range(n)]


def card_levels(path):
    """Card as a 2-D array of waveform levels (rows = py, cols = px)."""
    a = np.full((H, W), 15, np.uint8)
    for x, y in fid_rects():
        a[y:y + FID, x:x + FID] = 0
    a[DOT_PY:DOT_PY + DOT, DOT_PX:DOT_PX + DOT] = 0
    for lv in range(16):
        x, y = patch_rect(lv)
        a[y:y + PH, x:x + PW] = lv
    for x in mark_xs(path):
        a[MARK_PY:MARK_PY + DOT, x:x + DOT] = 0
    return a


# --- colour ---------------------------------------------------------------------------------------------------
def srgb_to_linear(v):
    v = v / 255.0
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def linear_to_srgb(v):
    v = np.clip(v, 0, 1)
    return np.where(v <= 0.0031308, v * 12.92, 1.055 * v ** (1 / 2.4) - 0.055) * 255.0


def lstar(y):
    y = np.asarray(y, float)
    f = np.where(y > (6 / 29) ** 3, np.cbrt(y), y / (3 * (6 / 29) ** 2) + 4 / 29)
    return 116 * f - 16


def load_luminance(path):
    if path.lower().endswith((".heic", ".heif")):
        tmp = os.path.join(tempfile.mkdtemp(), "photo.png")
        subprocess.run(["sips", "-s", "format", "png", path, "--out", tmp], check=True, capture_output=True)
        path = tmp
    im = Image.open(path)
    try:
        from PIL import ImageOps
        im = ImageOps.exif_transpose(im)
    except Exception:
        pass
    rgb = srgb_to_linear(np.asarray(im.convert("RGB"), float))
    return rgb @ np.array([0.2126, 0.7152, 0.0722])


# --- geometry -------------------------------------------------------------------------------------------------
def homography(src, dst):
    a = []
    for (x, y), (u, v) in zip(src, dst):
        a.append([x, y, 1, 0, 0, 0, -u * x, -u * y, -u])
        a.append([0, 0, 0, x, y, 1, -v * x, -v * y, -v])
    _, _, vt = np.linalg.svd(np.array(a, float))
    h = vt[-1].reshape(3, 3)
    return h / h[2, 2]


def apply_h(h, pts):
    p = np.c_[pts, np.ones(len(pts))] @ h.T
    return p[:, :2] / p[:, 2:3]


def find_fiducials(lum):
    """Image centres of the four fiducials (TL, TR, BL, BR in card terms), assuming the photo is roughly upright."""
    scale = max(lum.shape) / 1600.0
    small = lum[::max(1, int(scale)), ::max(1, int(scale))] if scale > 1 else lum
    step = lum.shape[0] / small.shape[0]
    g = linear_to_srgb(small)
    # Otsu threshold
    hist, edges = np.histogram(g, 256, (0, 256))
    w0 = np.cumsum(hist); w1 = w0[-1] - w0
    m = np.cumsum(hist * np.arange(256)); mt = m[-1]
    with np.errstate(divide="ignore", invalid="ignore"):
        var = (mt * w0 / w0[-1] - m) ** 2 / (w0 * w1)
    thr = int(np.nanargmax(var))
    lab, n = ndimage.label(g < thr)
    cands = []
    for i, sl in enumerate(ndimage.find_objects(lab), 1):
        hgt, wid = sl[0].stop - sl[0].start, sl[1].stop - sl[1].start
        if hgt < 6 or wid < 6:
            continue
        area = int((lab[sl] == i).sum())
        fill = area / (hgt * wid)
        if 0.7 < wid / hgt < 1.43 and fill > 0.75:
            cy, cx = ndimage.center_of_mass(lab[sl] == i)
            cands.append((area, (cx + sl[1].start) * step, (cy + sl[0].start) * step))
    if len(cands) < 4:
        raise RuntimeError(f"found {len(cands)} square dark blobs, need the 4 fiducials")
    # The photo also holds other dark squares (keyboard keys, the stand). Search for four squares of similar area
    # placed like the fiducials: TL -> TR is the card's x axis; BL and BR lie along the perpendicular at the card's
    # aspect; the orientation dot sits right of TL. The best-fitting quadruple wins.
    cands.sort(reverse=True)
    cands = cands[:60]
    pts = np.array([(x, y) for _, x, y in cands])
    area = np.array([a for a, _, _ in cands], float)
    span_x, span_y = W - 2 * FID_INSET - FID, H - 2 * FID_INSET - FID   # centre to centre
    best = None
    for i in range(len(pts)):
        for j in range(len(pts)):
            if i == j or not 0.6 < area[j] / area[i] < 1.6:
                continue
            ex = pts[j] - pts[i]
            dist = np.hypot(*ex)
            if dist < 8 * np.sqrt(area[i]) * 0.5:
                continue
            ey = np.array([-ex[1], ex[0]]) * span_y / span_x   # +y of the card in the image (y down)
            if ey[1] < 0:
                continue   # photo must be roughly upright
            tol = 0.12 * dist   # perspective of a hand-held shot
            def near(p):
                dd = np.hypot(*(pts - p).T)
                k = int(dd.argmin())
                ok = dd[k] < tol and 0.6 < area[k] / area[i] < 1.6
                return (k, dd[k]) if ok else (None, None)
            kb, eb = near(pts[i] + ey)
            kr, er = near(pts[j] + ey)
            if kb is None or kr is None:
                continue
            dot_at = pts[i] + ex * (DOT_PX + DOT / 2 - FID_INSET - FID / 2) / span_x \
                + ey * (DOT_PY + DOT / 2 - FID_INSET - FID / 2) / span_y
            dd = np.hypot(*(pts - dot_at).T)
            if dd.min() > tol:
                continue
            err = eb + er + dd.min()
            if best is None or err < best[0]:
                best = (err, pts[i], pts[j], pts[kb], pts[kr])
    if best is None:
        raise RuntimeError(f"no four squares placed like the fiducials among {len(pts)} dark squares")
    return np.array(best[1:])


def sample(lum, h, rect, frac=0.5, n=16):
    x, y, w, hh = rect
    gx = x + w * (0.5 - frac / 2) + w * frac * (np.arange(n) + 0.5) / n
    gy = y + hh * (0.5 - frac / 2) + hh * frac * (np.arange(n) + 0.5) / n
    pts = np.array([(a, b) for b in gy for a in gx])
    uv = np.rint(apply_h(h, pts)).astype(int)
    uv[:, 0] = np.clip(uv[:, 0], 0, lum.shape[1] - 1)
    uv[:, 1] = np.clip(uv[:, 1], 0, lum.shape[0] - 1)
    return float(np.median(lum[uv[:, 1], uv[:, 0]]))


def paper_around(lum, h, x, y, w, hh):
    """Median paper luminance in the white gaps on the four sides of a rectangle (12 px wide strips)."""
    g = 4
    strips = [(x - g - 6, y, 6, hh), (x + w + g, y, 6, hh), (x, y - g - 6, w, 6), (x, y + hh + g, w, 6)]
    return float(np.median([sample(lum, h, s, frac=1.0, n=8) for s in strips]))


def analyze_photo(path):
    lum = load_luminance(path)
    fids = find_fiducials(lum)
    card = np.array([(x + FID / 2, y + FID / 2) for x, y in fid_rects()])
    h = homography(card, fids)
    # path marks: which candidate positions are dark relative to the paper around them
    cand = sorted(set(mark_xs(1) + mark_xs(2) + mark_xs(3)))
    paper_m = paper_around(lum, h, cand[0], MARK_PY, cand[-1] + DOT - cand[0], DOT)
    dark = {x for x in cand if sample(lum, h, (x, MARK_PY, DOT, DOT)) < 0.5 * paper_m}
    path_id = next((n for n in (1, 2, 3) if set(mark_xs(n)) == dark), None)
    rel = []
    for lv in range(16):
        x, y = patch_rect(lv)
        rel.append(sample(lum, h, (x, y, PW, PH)) / paper_around(lum, h, x, y, PW, PH))
    blacks = [sample(lum, h, (x, y, FID, FID)) / paper_around(lum, h, x, y, FID, FID) for x, y in fid_rects()]
    return {"photo": os.path.basename(path), "path": path_id, "rel": rel, "L": [float(v) for v in lstar(rel)],
            "fiducial_L": float(np.mean(lstar(blacks)))}


def build_map(L):
    """input i -> the waveform level whose measured L* is nearest to L*(0) + (L*(15) - L*(0)) * i / 15.

    Input 0 is level 0 and input 15 level 15. The waveform levels are not ordered by lightness on this panel
    (levels 2 and 3 measure lighter than 4), so the map is monotonic in measured L*, not in level number: an input
    never gets a level darker than the previous input's."""
    L = np.asarray(L, float)
    lo, hi = L[0], L[15]
    out = [0]
    for i in range(1, 15):
        want = lo + (hi - lo) * i / 15
        ok = [lv for lv in range(16) if L[lv] >= L[out[-1]]]
        out.append(min(ok, key=lambda lv: abs(L[lv] - want)))
    out.append(15)
    return out


def cmd_analyze(a):
    shots = []
    for p in a.photos:
        try:
            r = analyze_photo(p)
        except Exception as e:
            print(f"{os.path.basename(p)}: FAILED ({e})")
            continue
        shots.append(r)
        print(f"{r['photo']}: path {r['path']} ({PATH_NAMES.get(r['path'], '?')}), fiducial L* {r['fiducial_L']:.1f}")
    by = {}
    for r in shots:
        by.setdefault(r["path"], []).append(r["L"])
    summary = {}
    print("\nL* per waveform level (paper = 100), mean over shots, spread = max - min")
    print("level " + "".join(f"{lv:>6}" for lv in range(16)))
    for pid in sorted(k for k in by if k):
        arr = np.array(by[pid])
        mean, spread = arr.mean(0), arr.max(0) - arr.min(0)
        summary[pid] = {"mean": mean.round(2).tolist(), "spread": spread.round(2).tolist(), "shots": len(arr)}
        print(f"p{pid} L* " + "".join(f"{v:6.1f}" for v in mean) + f"   ({len(arr)} shots, {PATH_NAMES[pid]})")
        print(f"   ±  " + "".join(f"{v:6.1f}" for v in spread))
    if 2 in summary and 3 in summary:
        m2, m3 = np.array(summary[2]["mean"]), np.array(summary[3]["mean"])
        step = np.abs(np.diff(m2)).mean()
        diff = np.abs(m3 - m2) / step
        print(f"\nGRAY from gray vs from white: max {diff.max():.2f} level steps (mean step {step:.1f} L*), at level "
              f"{int(diff.argmax())}")
        summary["gray_from_gray_max_steps"] = round(float(diff.max()), 2)
    pid = a.path_for_map
    if pid in summary:
        mp = build_map(summary[pid]["mean"])
        print(f"\nlevel map from path {pid} ({PATH_NAMES[pid]}): {' '.join(map(str, mp))}")
        m = summary[pid]["mean"]
        print("  L* per input: " + " ".join(f"{m[lv]:.0f}" for lv in mp))
        print(f"distinct outputs (caps.levels): {len(set(mp))}")
        summary["map"] = mp
        summary["map_path"] = pid
        summary["levels"] = len(set(mp))
    if a.json:
        with open(a.json, "w") as f:
            json.dump({"shots": shots, "summary": {str(k): v for k, v in summary.items()}}, f, indent=1)


def cmd_card(a):
    lv = card_levels(a.path)
    Image.fromarray((lv * 17).astype(np.uint8)).save(a.out)


def cmd_synth(a):
    """Upright photo of the card on a dark bezel, with perspective, uneven light, blur-free noise and JPEG gamma."""
    rng = np.random.default_rng(a.seed)
    L_true = np.array([22, 25, 29, 33, 38, 43, 49, 55, 61, 67, 73, 79, 85, 90, 95, 100], float)   # made-up glass
    refl = np.where(L_true > 8, ((L_true + 16) / 116) ** 3, L_true / 903.3) * 0.75   # paper reflects 75 %
    ph, pw = 3024, 2268
    sh = ph * 0.80                      # card height in the photo; width keeps the card's aspect
    sw = sh * W / H
    x0, y0 = (pw - sw) / 2, (ph - sh) / 2
    dst = np.array([[x0, y0 + 10], [x0 + sw, y0], [x0 + 15, y0 + sh], [x0 + sw - 10, y0 + sh + 5]])
    dst += rng.normal(0, 8, dst.shape)
    hinv = homography(dst, np.array([[0, 0], [W, 0], [0, H], [W, H]], float))
    yy, xx = np.mgrid[0:ph, 0:pw]
    cc = apply_h(hinv, np.c_[xx.ravel(), yy.ravel()].astype(float))
    cx, cy = cc[:, 0].reshape(ph, pw), cc[:, 1].reshape(ph, pw)
    inside = (cx >= 0) & (cx < W) & (cy >= 0) & (cy < H)
    lv = card_levels(a.path)
    r = np.full((ph, pw), 0.03)
    r[inside] = refl[lv[cy[inside].astype(int), cx[inside].astype(int)]]
    light = 0.85 + 0.25 * (xx / pw) - 0.15 * ((yy / ph - 0.5) ** 2)
    y = np.clip(r * light + rng.normal(0, 0.004, r.shape), 0, 1)
    rgb = np.repeat(linear_to_srgb(y)[..., None], 3, axis=2).astype(np.uint8)
    Image.fromarray(rgb).save(a.out, quality=92)
    print(f"{a.out}: true L* per level " + " ".join(f"{v:.0f}" for v in L_true))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("analyze"); p.add_argument("photos", nargs="+"); p.add_argument("--path-for-map", type=int, default=2)
    p.add_argument("--json")
    p = sub.add_parser("synth"); p.add_argument("out"); p.add_argument("--path", type=int, required=True)
    p.add_argument("--seed", type=int, default=1)
    p = sub.add_parser("card"); p.add_argument("out"); p.add_argument("--path", type=int, required=True)
    a = ap.parse_args()
    {"analyze": cmd_analyze, "synth": cmd_synth, "card": cmd_card}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
