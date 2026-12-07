#!/usr/bin/env python3
"""Where does the AI-depth model differ from the ARCore-only model of the same dataset?

  python tools/ml/compare_meshes.py off.obj on.obj [--png out.png]

For every triangle of each model: the distance from its centroid to the nearest point of the other
model's surface (sampled densely). Reports the area of the "on" model that is new (farther than
5 cm from the "off" surface), near (1-5 cm: possibly a second, offset layer) or shared (< 1 cm),
and the area of the "off" model the "on" model no longer has. With --png, top and front views of
both models coloured by that distance.
"""
import argparse, sys

import numpy as np
from scipy.spatial import cKDTree


def load(path):
    v, f = [], []
    with open(path, encoding="utf-8", errors="replace") as fh:
        for line in fh:
            if line.startswith("v "):
                v.append([float(x) for x in line.split()[1:4]])
            elif line.startswith("f "):
                f.append([int(t.split("/")[0]) - 1 for t in line.split()[1:4]])
    return np.array(v, np.float64), np.array(f, np.int64)


def samples(v, f, per_m2=40000):
    """Points spread over the surface (about per_m2 per square metre) and per-face areas."""
    a, b, c = v[f[:, 0]], v[f[:, 1]], v[f[:, 2]]
    area = 0.5 * np.linalg.norm(np.cross(b - a, c - a), axis=1)
    n = np.maximum(1, (area * per_m2).astype(int))
    idx = np.repeat(np.arange(len(f)), n)
    r1, r2 = np.random.default_rng(0).random((2, len(idx)))
    s = np.sqrt(r1)
    pts = (1 - s)[:, None] * a[idx] + (s * (1 - r2))[:, None] * b[idx] + (s * r2)[:, None] * c[idx]
    return pts, area, (a + b + c) / 3


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("off")
    ap.add_argument("on")
    ap.add_argument("--png", default="")
    a = ap.parse_args()
    vo, fo = load(a.off)
    vn, fn = load(a.on)
    po, area_o, co = samples(vo, fo)
    pn, area_n, cn = samples(vn, fn)
    d_on = cKDTree(po).query(cn)[0]    # on-faces vs off surface
    d_off = cKDTree(pn).query(co)[0]   # off-faces vs on surface
    def share(d, area, lo, hi):
        m = (d >= lo) & (d < hi)
        return float(area[m].sum())
    print(f"off model: {area_o.sum():.2f} m2, on model: {area_n.sum():.2f} m2")
    print(f"on model area shared with off (< 1 cm): {share(d_on, area_n, 0, 0.01):.2f} m2")
    print(f"on model area 1-5 cm from off (offset layer?): {share(d_on, area_n, 0.01, 0.05):.2f} m2")
    print(f"on model area new (> 5 cm from off): {share(d_on, area_n, 0.05, 1e9):.2f} m2")
    print(f"off model area missing in on (> 5 cm): {share(d_off, area_o, 0.05, 1e9):.2f} m2")
    if a.png:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        fig, ax = plt.subplots(2, 2, figsize=(12, 10))
        for col, (c, d, name) in enumerate(((co, d_off, "ARCore only"), (cn, d_on, "AI depth on"))):
            for row, (i, j, view) in enumerate(((0, 2, "top (x, z)"), (0, 1, "front (x, y)"))):
                sc = ax[row, col].scatter(c[:, i], c[:, j], c=np.clip(d, 0, 0.1), s=0.5, cmap="viridis", vmin=0, vmax=0.1)
                ax[row, col].set_title(f"{name}, {view}; colour: distance to the other model (0-10 cm)")
                ax[row, col].set_aspect("equal")
        fig.colorbar(sc, ax=ax.ravel().tolist(), shrink=0.6)
        fig.savefig(a.png, dpi=110)
        print("wrote", a.png)


if __name__ == "__main__":
    sys.exit(main())
