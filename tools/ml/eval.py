#!/usr/bin/env python3
"""Accuracy check of the AI-depth candidates against ARCore's confident raw depth (Phase A, step 5).

A scan dataset (pulled from the phone's dataset folder) holds per fused frame <n>.jpg (1080 x 1920
colour), <n>.pcl (the fused ARCore points in that frame's colour-camera coordinates, x right, y down,
z forward, 4th value = confidence weight), <n>.tms (timestamp sharpness cx cy fx fy) and <n>.mat.

  python tools/ml/eval.py prep  --dataset DIR --work DIR --size 518x294 [--prompt 160x90] [--frames 12]
  (run tools/ml/bench's aibench on the phone for every <work>/<frame>_img_<HxW>.f32, write <frame>_<tag>.out.f32)
  python tools/ml/eval.py score --dataset DIR --work DIR --size 518x294 --tag <tag> --kind disparity|depth|metric_prompt

Points with weight >= 128/255 are ARCore raw pixels at confidence >= 128 (hole-filled and wall points have
weight 0.5). For every frame they are split at random into two halves: the scale/shift fit (and
Prompt Depth Anything's prompt) uses one half, the error is measured on the other half, so the
numbers are hold-out errors. Errors: median |z_ai - z_arcore| / z_arcore, and the share of points within
5 % and 10 %.
"""
import argparse, glob, json, os, struct, sys

import numpy as np
from PIL import Image

MEAN = np.array([0.485, 0.456, 0.406], np.float32)
STD = np.array([0.229, 0.224, 0.225], np.float32)
CONF_MIN = 128.0 / 255.0 - 1e-4
W_IMG, H_IMG = 1080, 1920


def read_pcl(path):
    with open(path, "rb") as f:
        n = struct.unpack("<I", f.read(4))[0]
        return np.frombuffer(f.read(16 * n), np.float32).reshape(n, 4)


def read_tms(path):
    v = [float(x) for x in open(path).read().split()]
    return v  # timestamp sharpness cx cy fx fy


def frames(dataset):
    return sorted(int(os.path.basename(p)[:-4]) for p in glob.glob(os.path.join(dataset, "*.pcl")))


def name(dataset, i, ext):
    return os.path.join(dataset, "%08d%s" % (i, ext))


def project(pts, tms, flip_v):
    _, _, cx, cy, fx, fy = tms[:6]
    z = pts[:, 2]
    u = fx * pts[:, 0] / z + cx
    v = fy * pts[:, 1] / z + cy
    if flip_v:
        v = H_IMG - 1 - v
    return u, v, z


def select(dataset, count):
    out = []
    for i in frames(dataset):
        if not os.path.exists(name(dataset, i, ".jpg")) or not os.path.exists(name(dataset, i, ".tms")):
            continue
        p = read_pcl(name(dataset, i, ".pcl"))
        if (p[:, 3] >= CONF_MIN).sum() >= 800 and len(read_tms(name(dataset, i, ".tms"))) >= 6:
            out.append(i)
    if len(out) > count:
        idx = np.linspace(0, len(out) - 1, count).round().astype(int)
        out = [out[k] for k in idx]
    return out


def split(n, seed, u=None, v=None, mode="random"):
    """True = fit / prompt half. "random": every other point at random. "blocks": a 4 x 6 checkerboard
    of image blocks, so the held-out points lie in gaps of 270 x 320 px without ARCore depth nearby
    (what AI depth has to fill)."""
    if mode in ("blocks", "bigblocks"):
        nx, ny = (4, 6) if mode == "blocks" else (2, 3)
        bx = np.clip((u / W_IMG * nx).astype(int), 0, nx - 1)
        by = np.clip((v / H_IMG * ny).astype(int), 0, ny - 1)
        return ((bx + by + seed) % 2) == 0
    rng = np.random.default_rng(seed)
    m = np.zeros(n, bool)
    m[rng.permutation(n)[: n // 2]] = True
    return m


def make_prompt(u, v, z, ph, pw):
    """Dense ph x pw metric-depth prompt (portrait) from points: cell mean, then nearest fill."""
    grid = np.zeros((ph, pw), np.float64)
    cnt = np.zeros((ph, pw), np.float64)
    gx = np.clip((u / W_IMG * pw).astype(int), 0, pw - 1)
    gy = np.clip((v / H_IMG * ph).astype(int), 0, ph - 1)
    np.add.at(grid, (gy, gx), z)
    np.add.at(cnt, (gy, gx), 1)
    have = cnt > 0
    grid[have] /= cnt[have]
    # nearest fill by repeated 4-neighbour dilation
    while not have.all():
        g2, h2 = grid.copy(), have.copy()
        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            sg = np.roll(grid, (dy, dx), (0, 1))
            sh = np.roll(have, (dy, dx), (0, 1))
            if dy == 1: sh[0, :] = False
            if dy == -1: sh[-1, :] = False
            if dx == 1: sh[:, 0] = False
            if dx == -1: sh[:, -1] = False
            take = ~h2 & sh
            g2[take] = sg[take]
            h2 |= take
        if (h2 == have).all():
            break
        grid, have = g2, h2
    return grid.astype(np.float32)


def bilinear(img, x, y):
    h, w = img.shape
    x = np.clip(x, 0, w - 1.001)
    y = np.clip(y, 0, h - 1.001)
    x0, y0 = x.astype(int), y.astype(int)
    fx, fy = x - x0, y - y0
    return (img[y0, x0] * (1 - fx) * (1 - fy) + img[y0, x0 + 1] * fx * (1 - fy) +
            img[y0 + 1, x0] * (1 - fx) * fy + img[y0 + 1, x0 + 1] * fx * fy)


def huber_fit(a, t, iters=10, delta=0.05):
    """Robust t ~ s*a + b with Huber weights on relative residuals (IRLS)."""
    w = np.ones_like(t)
    s, b = 1.0, 0.0
    for _ in range(iters):
        A = np.stack([a, np.ones_like(a)], 1) * w[:, None]
        sol, *_ = np.linalg.lstsq(A, t * w, rcond=None)
        s, b = sol
        r = np.abs((s * a + b - t) / np.maximum(np.abs(t), 1e-6))
        w = np.where(r <= delta, 1.0, delta / np.maximum(r, 1e-9))
        w = np.sqrt(w)
    return s, b


def cmd_prep(a):
    h, w = map(int, a.size.split("x"))
    os.makedirs(a.work, exist_ok=True)
    sel = select(a.dataset, a.frames)
    meta = {"frames": sel, "size": [h, w]}
    for i in sel:
        img = Image.open(name(a.dataset, i, ".jpg")).convert("RGB")
        assert img.size == (W_IMG, H_IMG), img.size
        x = (np.asarray(img.resize((w, h), Image.BILINEAR), np.float32) / 255.0 - MEAN) / STD
        np.ascontiguousarray(x.transpose(2, 0, 1)).astype("<f4").tofile(os.path.join(a.work, "%08d_img_%dx%d.f32" % (i, h, w)))
        if a.prompt:
            ph, pw = map(int, a.prompt.split("x"))
            p = read_pcl(name(a.dataset, i, ".pcl"))
            p = p[(p[:, 3] >= CONF_MIN) & (p[:, 2] > 0.05)]
            u, v, z = project(p, read_tms(name(a.dataset, i, ".tms")), a.flip_v)
            fit = split(len(p), i, u, v, a.holdout)
            ok = fit & (u >= 0) & (u < W_IMG) & (v >= 0) & (v < H_IMG)
            grid = make_prompt(u[ok], v[ok], z[ok], ph, pw)
            lo, hi = float(grid.min()), float(grid.max())
            suffix = "" if a.holdout == "random" else "_" + a.holdout
            ((grid - lo) / max(hi - lo, 1e-6)).astype("<f4").tofile(os.path.join(a.work, "%08d_prompt_%dx%d%s.f32" % (i, ph, pw, suffix)))
            meta.setdefault("prompt_minmax" + ("" if a.holdout == "random" else "_" + a.holdout), {})[str(i)] = [lo, hi]
    mp = os.path.join(a.work, "meta_%dx%d.json" % (h, w))
    if os.path.exists(mp):   # keep the other hold-out mode's prompt ranges
        old = json.load(open(mp))
        old.update(meta)
        meta = old
    json.dump(meta, open(mp, "w"))
    print(json.dumps(meta))


def cmd_score(a):
    h, w = map(int, a.size.split("x"))
    meta = json.load(open(os.path.join(a.work, "meta_%dx%d.json" % (h, w))))
    rows = []
    for i in meta["frames"]:
        out = os.path.join(a.work, "%08d_%s.out.f32" % (i, a.tag))
        if not os.path.exists(out):
            continue
        pred = np.fromfile(out, "<f4").reshape(h, w)
        p = read_pcl(name(a.dataset, i, ".pcl"))
        p = p[(p[:, 3] >= CONF_MIN) & (p[:, 2] > 0.05)]
        u, v, z = project(p, read_tms(name(a.dataset, i, ".tms")), a.flip_v)
        fit = split(len(p), i, u, v, a.holdout)
        ok = (u >= 0) & (u < W_IMG) & (v >= 0) & (v < H_IMG)
        r = bilinear(pred, (u + 0.5) * w / W_IMG - 0.5, (v + 0.5) * h / H_IMG - 0.5)
        tr, te = fit & ok, ~fit & ok
        res = {}
        if a.kind == "disparity":
            s, b = huber_fit(r[tr], 1.0 / z[tr])
            zp = 1.0 / np.maximum(s * r[te] + b, 1e-6)
            res["fit"] = [float(s), float(b)]
        elif a.kind == "depth":
            s, b = huber_fit(r[tr], z[tr])
            zp = s * r[te] + b
            res["fit"] = [float(s), float(b)]
        else:  # metric_prompt: output 0..1 in the prompt's min/max units
            lo, hi = meta["prompt_minmax" + ("" if a.holdout == "random" else "_" + a.holdout)][str(i)]
            zp = r[te] * (hi - lo) + lo
        if a.local > 0 and a.kind != "metric_prompt":
            # AI depth at the fit points, ratio to ARCore, median per coarse cell, nearest fill
            zf = 1.0 / np.maximum(s * r[tr] + b, 1e-6) if a.kind == "disparity" else s * r[tr] + b
            gx, gy = int(np.ceil(W_IMG / a.local)), int(np.ceil(H_IMG / a.local))
            cx_ = np.clip((u[tr] / a.local).astype(int), 0, gx - 1)
            cy_ = np.clip((v[tr] / a.local).astype(int), 0, gy - 1)
            ratio = np.full((gy, gx), np.nan)
            lr = np.log(z[tr] / np.maximum(zf, 1e-6))
            for yy in range(gy):
                for xx in range(gx):
                    m_ = (cx_ == xx) & (cy_ == yy)
                    if m_.sum() >= 5:
                        ratio[yy, xx] = np.median(lr[m_])
            have = ~np.isnan(ratio)
            if have.any():
                ys, xs = np.nonzero(have)
                yy, xx = np.mgrid[0:gy, 0:gx]
                d2 = (yy[..., None] - ys) ** 2 + (xx[..., None] - xs) ** 2
                filled = ratio[ys, xs][np.argmin(d2, -1)]
                # bilinear between cell centres
                fx_ = np.clip(u[te] / a.local - 0.5, 0, gx - 1.001)
                fy_ = np.clip(v[te] / a.local - 0.5, 0, gy - 1.001)
                x0, y0 = np.minimum(fx_.astype(int), gx - 2 if gx > 1 else 0), np.minimum(fy_.astype(int), gy - 2 if gy > 1 else 0)
                tx, ty = fx_ - x0, fy_ - y0
                x1, y1 = np.minimum(x0 + 1, gx - 1), np.minimum(y0 + 1, gy - 1)
                corr = (filled[y0, x0] * (1 - tx) * (1 - ty) + filled[y0, x1] * tx * (1 - ty) +
                        filled[y1, x0] * (1 - tx) * ty + filled[y1, x1] * tx * ty)
                zp = zp * np.exp(corr)
        e = np.abs(zp - z[te]) / z[te]
        # baseline without AI: depth of the nearest fit-half ARCore point in the image
        tu, tv, tz = u[tr], v[tr], z[tr]
        nn = np.empty(int(te.sum()), np.float32)
        qu, qv = u[te], v[te]
        for k0 in range(0, len(qu), 512):
            d2 = (qu[k0:k0 + 512, None] - tu[None]) ** 2 + (qv[k0:k0 + 512, None] - tv[None]) ** 2
            nn[k0:k0 + 512] = tz[np.argmin(d2, 1)]
        en = np.abs(nn - z[te]) / z[te]
        res.update(frame=i, n=int(te.sum()), med=float(np.median(e)), p5=float((e < 0.05).mean()),
                   p10=float((e < 0.10).mean()), zmed=float(np.median(z[te])),
                   nn_med=float(np.median(en)), nn_p10=float((en < 0.10).mean()))
        rows.append(res)
    if not rows:
        print("no outputs")
        return
    summary = {"tag": a.tag, "kind": a.kind, "frames": len(rows),
               "median_rel_err": float(np.median([r["med"] for r in rows])),
               "within_5pct": float(np.mean([r["p5"] for r in rows])),
               "within_10pct": float(np.mean([r["p10"] for r in rows])),
               "nearest_arcore_median_rel_err": float(np.median([r["nn_med"] for r in rows])),
               "nearest_arcore_within_10pct": float(np.mean([r["nn_p10"] for r in rows])), "holdout": a.holdout,
               "local": a.local}
    for r in rows:
        print(json.dumps(r))
    print("SUMMARY " + json.dumps(summary))


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    for c in ("prep", "score"):
        s = sub.add_parser(c)
        s.add_argument("--dataset", required=True)
        s.add_argument("--work", required=True)
        s.add_argument("--size", required=True, help="model input HxW, e.g. 518x294")
        s.add_argument("--flip-v", action="store_true", help="intrinsics measure v from the bottom")
        s.add_argument("--holdout", default="random", choices=["random", "blocks", "bigblocks"])
        if c == "score":
            s.add_argument("--local", type=int, default=0,
                           help="after the global fit, correct the AI depth with the median ARCore/AI depth "
                                "ratio of a coarse grid (cells of LOCAL x LOCAL px, empty cells from the nearest one)")
        if c == "prep":
            s.add_argument("--frames", type=int, default=12)
            s.add_argument("--prompt", default="", help="prompt HxW for Prompt Depth Anything, e.g. 160x90")
        else:
            s.add_argument("--tag", required=True)
            s.add_argument("--kind", required=True, choices=["disparity", "depth", "metric_prompt"])
    a = ap.parse_args()
    {"prep": cmd_prep, "score": cmd_score}[a.cmd](a)


if __name__ == "__main__":
    main()
