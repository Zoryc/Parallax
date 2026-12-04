#!/usr/bin/env python3
"""Mesh and texture statistics for comparing 3D Live Scanner exports (OBJ + MTL + PNG).

Usage:
    python tools/mesh_stats.py scans/<before>/model/<name>.obj
    python tools/mesh_stats.py before.obj after.obj            # side by side
    python tools/mesh_stats.py a.obj --weld 0.0005 --json stats.json

Geometry (after welding vertices whose positions fall in the same --weld cell,
default 0.5 mm; the app splits vertices along texture seams, so without welding
the mesh would fall apart into texture charts):
  triangles         faces after fan-triangulation
  degenerate        triangles with two corners welded together (dropped)
  components        connected components (triangles sharing a welded vertex)
  largest_comp      share of triangles in the largest component
  open_edge_share   edges used by exactly one triangle / all unique edges
  nonmanifold_edges edges used by more than two triangles
  area_m2, bbox_m   surface area and bounding-box size (OBJ units, metres)

Texture (each map_Kd image of the MTL; needs numpy and Pillow):
  size              width x height
  used              share of texels that are not empty background (alpha 0 or pure black)
  lap_var           variance of the 3x3 Laplacian of the grey image over used texels
                    away from chart borders; higher = sharper. Only compare
                    numbers from similar scenes and the same texture settings.
  grad_mean         mean gradient magnitude over the same texels
"""
import argparse
import json
import os
import sys


def load_obj(path):
    verts, faces, mtllib = [], [], None
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("v "):
                p = line.split()
                verts.append((float(p[1]), float(p[2]), float(p[3])))
            elif line.startswith("f "):
                idx = []
                for tok in line.split()[1:]:
                    i = int(tok.split("/")[0])
                    idx.append(i - 1 if i > 0 else len(verts) + i)
                for k in range(1, len(idx) - 1):
                    faces.append((idx[0], idx[k], idx[k + 1]))
            elif line.startswith("mtllib ") and mtllib is None:
                mtllib = line.split(None, 1)[1].strip()
    return verts, faces, mtllib


class DSU:
    def __init__(self, n):
        self.p = list(range(n))

    def find(self, a):
        p = self.p
        while p[a] != a:
            p[a] = p[p[a]]
            a = p[a]
        return a

    def union(self, a, b):
        a, b = self.find(a), self.find(b)
        if a != b:
            self.p[b] = a


def geometry_stats(verts, faces, weld):
    cell = {}
    remap = []
    for (x, y, z) in verts:
        key = (round(x / weld), round(y / weld), round(z / weld))
        remap.append(cell.setdefault(key, len(cell)))
    tris = []
    degenerate = 0
    for (a, b, c) in faces:
        a, b, c = remap[a], remap[b], remap[c]
        if a == b or b == c or a == c:
            degenerate += 1
        else:
            tris.append((a, b, c))
    dsu = DSU(len(cell))
    edges = {}
    for (a, b, c) in tris:
        dsu.union(a, b)
        dsu.union(a, c)
        for e in ((a, b), (b, c), (c, a)):
            e = (e[0], e[1]) if e[0] < e[1] else (e[1], e[0])
            edges[e] = edges.get(e, 0) + 1
    comp_tris = {}
    for (a, _b, _c) in tris:
        r = dsu.find(a)
        comp_tris[r] = comp_tris.get(r, 0) + 1
    open_edges = sum(1 for n in edges.values() if n == 1)
    nonmanifold = sum(1 for n in edges.values() if n > 2)

    # area and bbox from the original (unwelded) positions
    area = 0.0
    for (a, b, c) in faces:
        ax, ay, az = verts[a]
        bx, by, bz = verts[b]
        cx, cy, cz = verts[c]
        ux, uy, uz = bx - ax, by - ay, bz - az
        vx, vy, vz = cx - ax, cy - ay, cz - az
        nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        area += 0.5 * (nx * nx + ny * ny + nz * nz) ** 0.5
    if verts:
        mins = [min(v[i] for v in verts) for i in range(3)]
        maxs = [max(v[i] for v in verts) for i in range(3)]
        bbox = [round(maxs[i] - mins[i], 3) for i in range(3)]
    else:
        bbox = [0, 0, 0]
    return {
        "obj_vertices": len(verts),
        "welded_vertices": len(cell),
        "triangles": len(faces),
        "degenerate": degenerate,
        "components": len(comp_tris),
        "largest_comp": round(max(comp_tris.values()) / len(tris), 4) if tris else 0,
        "components_ge_100_tris": sum(1 for n in comp_tris.values() if n >= 100),
        "unique_edges": len(edges),
        "open_edges": open_edges,
        "open_edge_share": round(open_edges / len(edges), 4) if edges else 0,
        "nonmanifold_edges": nonmanifold,
        "area_m2": round(area, 4),
        "bbox_m": bbox,
    }


def texture_paths(obj_path, mtllib):
    if not mtllib:
        return []
    mtl = os.path.join(os.path.dirname(obj_path), mtllib)
    if not os.path.exists(mtl):
        return []
    out = []
    with open(mtl, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("map_Kd "):
                p = os.path.join(os.path.dirname(mtl), line.split(None, 1)[1].strip())
                if p not in out and os.path.exists(p):
                    out.append(p)
    return out


def texture_stats(path):
    import numpy as np
    from PIL import Image
    im = Image.open(path)
    w, h = im.size
    rgba = np.asarray(im.convert("RGBA"), dtype=np.float32)
    grey = 0.299 * rgba[..., 0] + 0.587 * rgba[..., 1] + 0.114 * rgba[..., 2]
    used = (rgba[..., 3] > 0) & (rgba[..., :3].max(axis=2) > 0)
    # Interior: the texel and its 8 neighbours are used (keeps chart borders out).
    interior = used.copy()
    interior[1:-1, 1:-1] = used[1:-1, 1:-1]
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            interior[1:-1, 1:-1] &= used[1 + dy:h - 1 + dy, 1 + dx:w - 1 + dx]
    interior[0, :] = interior[-1, :] = False
    interior[:, 0] = interior[:, -1] = False
    lap = np.zeros_like(grey)
    lap[1:-1, 1:-1] = (grey[:-2, 1:-1] + grey[2:, 1:-1] + grey[1:-1, :-2] + grey[1:-1, 2:]
                       - 4 * grey[1:-1, 1:-1])
    gx = np.zeros_like(grey)
    gy = np.zeros_like(grey)
    gx[:, 1:-1] = (grey[:, 2:] - grey[:, :-2]) / 2
    gy[1:-1, :] = (grey[2:, :] - grey[:-2, :]) / 2
    sel = interior
    n = int(sel.sum())
    return {
        "file": os.path.basename(path),
        "size": "%dx%d" % (w, h),
        "used": round(float(used.mean()), 4),
        "lap_var": round(float(lap[sel].var()), 2) if n else None,
        "grad_mean": round(float(np.hypot(gx, gy)[sel].mean()), 3) if n else None,
    }


def stats_for(path, weld):
    verts, faces, mtllib = load_obj(path)
    s = {"obj": path}
    s.update(geometry_stats(verts, faces, weld))
    tex = []
    try:
        for p in texture_paths(path, mtllib):
            tex.append(texture_stats(p))
    except ImportError as e:
        tex = [{"error": "texture stats need numpy and Pillow: %s" % e}]
    s["textures"] = tex
    lv = [t["lap_var"] for t in tex if t.get("lap_var") is not None]
    gm = [t["grad_mean"] for t in tex if t.get("grad_mean") is not None]
    s["tex_lap_var_mean"] = round(sum(lv) / len(lv), 2) if lv else None
    s["tex_grad_mean"] = round(sum(gm) / len(gm), 3) if gm else None
    return s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("obj", nargs="+", help="one or two OBJ files")
    ap.add_argument("--weld", type=float, default=0.0005, help="weld cell size in OBJ units (default 0.0005)")
    ap.add_argument("--json", help="write the statistics to this JSON file")
    args = ap.parse_args()
    all_stats = [stats_for(p, args.weld) for p in args.obj]
    keys = [k for k in all_stats[0] if k not in ("obj", "textures")]
    names = [os.path.basename(os.path.dirname(os.path.dirname(os.path.abspath(p)))) or p for p in args.obj]
    print("%-24s" % "" + "".join("%-26s" % n[:25] for n in names))
    for k in keys:
        print("%-24s" % k + "".join("%-26s" % str(s[k]) for s in all_stats))
    for s, n in zip(all_stats, names):
        print("\ntextures of %s:" % n)
        for t in s["textures"]:
            print("  " + ", ".join("%s=%s" % kv for kv in t.items()))
    if args.json:
        with open(args.json, "w", encoding="utf-8") as f:
            json.dump(all_stats if len(all_stats) > 1 else all_stats[0], f, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
