#!/usr/bin/env python3
"""Generate the 10 Parallax icon concepts (3 SVG layers each) and preview.html.

Run from anywhere:  python branding/parallax/tools/generate.py

Every concept is defined below as plain geometry on Android's 108x108 dp
adaptive-icon canvas. Key art stays inside the 66 dp safe circle
(centre 54,54, radius 33); `check_fit` warns if a point strays outside r=32.
The emitted SVGs are small, hand-readable files with no fonts or rasters.
"""
import math
import os
import re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C = 54.0  # canvas centre
SAFE_R = 32.0  # warn if art goes beyond this (true safe radius is 33)

# ----------------------------------------------------------------- helpers


def f(v):
    """Format a number compactly."""
    s = f"{v:.2f}".rstrip("0").rstrip(".")
    return "0" if s in ("-0", "") else s


def pts(points):
    return " ".join(f"{f(x)},{f(y)}" for x, y in points)


def poly_d(points):
    return "M" + " L".join(f"{f(x)},{f(y)}" for x, y in points) + "Z"


FIT_POINTS = []


def track(points):
    FIT_POINTS.extend(points)
    return points


def check_fit(name):
    worst = max((math.hypot(x - C, y - C) for x, y in FIT_POINTS), default=0)
    flag = "OK " if worst <= SAFE_R else "OUT"
    print(f"  [{flag}] {name}: furthest tracked point r={worst:.1f}")
    FIT_POINTS.clear()


def inset(poly, d):
    """Inset a convex polygon (any winding) by distance d."""
    n = len(poly)
    area = sum(poly[i][0] * poly[(i + 1) % n][1] - poly[(i + 1) % n][0] * poly[i][1] for i in range(n))
    sgn = 1 if area > 0 else -1
    lines = []
    for i in range(n):
        (x1, y1), (x2, y2) = poly[i], poly[(i + 1) % n]
        dx, dy = x2 - x1, y2 - y1
        L = math.hypot(dx, dy)
        nx, ny = -dy / L * sgn, dx / L * sgn  # inward normal
        lines.append(((x1 + nx * d, y1 + ny * d), (dx, dy)))
    out = []
    for i in range(n):
        (p, r), (q, s) = lines[i - 1], lines[i]
        den = r[0] * s[1] - r[1] * s[0]
        t = ((q[0] - p[0]) * s[1] - (q[1] - p[1]) * s[0]) / den
        out.append((p[0] + r[0] * t, p[1] + r[1] * t))
    return out


def svg(body, defs=""):
    d = f"<defs>{defs}</defs>\n" if defs else ""
    return ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 108 108" width="108" height="108">\n'
            f"{d}{body}\n</svg>\n")


def bg_solid(color):
    return svg(f'<rect width="108" height="108" fill="{color}"/>')


def bg_linear(c1, c2, x1=0, y1=0, x2=1, y2=1):
    defs = (f'<linearGradient id="g" x1="{x1}" y1="{y1}" x2="{x2}" y2="{y2}">'
            f'<stop offset="0" stop-color="{c1}"/><stop offset="1" stop-color="{c2}"/></linearGradient>')
    return svg('<rect width="108" height="108" fill="url(#g)"/>', defs)


def bg_radial(c1, c2, cx=0.5, cy=0.5, r=0.6):
    defs = (f'<radialGradient id="g" cx="{cx}" cy="{cy}" r="{r}">'
            f'<stop offset="0" stop-color="{c1}"/><stop offset="1" stop-color="{c2}"/></radialGradient>')
    return svg('<rect width="108" height="108" fill="url(#g)"/>', defs)


def arc_pts(cx, cy, r, a0, a1, n=24):
    """Sample an arc (degrees, screen coords) for fit tracking."""
    return [(cx + r * math.cos(math.radians(a0 + (a1 - a0) * i / n)),
             cy + r * math.sin(math.radians(a0 + (a1 - a0) * i / n))) for i in range(n + 1)]


MONO = "#000000"
NL = chr(10)
CONCEPTS = []


def concept(num, slug, name, rationale, palette, notes=""):
    def deco(fn):
        CONCEPTS.append(dict(num=num, slug=slug, name=name, rationale=rationale,
                             palette=palette, notes=notes, fn=fn))
        return fn
    return deco


# ------------------------------------------------------------ 01 Shift
@concept(1, "shift", "Shift",
         "Two views of the same scene, shifted sideways: where they overlap is where parallax turns into depth.",
         [("#151A3D", "ink background"), ("#6F7DFF", "far view"), ("#FF6A4D", "near view"), ("#FFE3D9", "overlap")])
def c01():
    a, dx, rr = 21.0, 9.0, 3.0  # half-diagonal, half offset, corner rounding (via round stroke)

    def diamond(cx, ha):
        return [(cx - ha, C), (cx, C - ha), (cx + ha, C), (cx, C + ha)]
    far, near = diamond(C - dx, a), diamond(C + dx, a)
    lap = [(C + dx - a, C), (C, C - (a - dx)), (C - dx + a, C), (C, C + (a - dx))]
    track([(C - dx - a, C), (C + dx + a, C), (C - dx, C - a), (C + dx, C + a)])

    def rounded(poly, col, extra=""):
        return (f'<polygon fill="{col}" stroke="{col}" stroke-width="{f(2 * rr)}" stroke-linejoin="round"{extra} '
                f'points="{pts(inset(poly, rr))}"/>')
    fg = svg(NL.join([rounded(far, "#6F7DFF"), rounded(near, "#FF6A4D"), rounded(lap, "#FFE3D9")]))
    # Mono: the far view becomes a chevron that stops `g` short of the near view.
    g = 3.2
    e = a + g * math.sqrt(2)
    lx = C + dx - e  # left vertex of the expanded near diamond
    # far top-right edge: x - y = (C - dx) - (C - a)  ;  near-expanded top-left edge: x + y = lx + C
    k1 = (C - dx) - (C - a)
    xi = (k1 + lx + C) / 2
    yi = xi - k1
    chevron = [(C - dx - a, C), (C - dx, C - a), (xi, yi), (lx, C), (xi, 2 * C - yi), (C - dx, C + a)]
    chev = (f'<path fill="{MONO}" stroke="{MONO}" stroke-width="{f(2 * rr)}" stroke-linejoin="round" '
            f'd="{poly_d(inset_concave_chevron(chevron, rr))}"/>')
    mono = svg(chev + NL + rounded(near, MONO))
    return fg, bg_linear("#1E2452", "#0D1029"), mono


def inset_concave_chevron(poly, d):
    """Offset a simple polygon inward by d, edge by edge (fine for this chevron)."""
    n = len(poly)
    area = sum(poly[i][0] * poly[(i + 1) % n][1] - poly[(i + 1) % n][0] * poly[i][1] for i in range(n))
    sgn = 1 if area > 0 else -1
    lines = []
    for i in range(n):
        (x1, y1), (x2, y2) = poly[i], poly[(i + 1) % n]
        dx_, dy_ = x2 - x1, y2 - y1
        L = math.hypot(dx_, dy_)
        nx, ny = -dy_ / L * sgn, dx_ / L * sgn
        lines.append(((x1 + nx * d, y1 + ny * d), (dx_, dy_)))
    out = []
    for i in range(n):
        (p, r), (q, s_) = lines[i - 1], lines[i]
        den = r[0] * s_[1] - r[1] * s_[0]
        t = ((q[0] - p[0]) * s_[1] - (q[1] - p[1]) * s_[0]) / den
        out.append((p[0] + r[0] * t, p[1] + r[1] * t))
    return out


# ------------------------------------------------------------ 02 Facet
@concept(2, "facet", "Facet",
         "A low-poly icosahedron: the triangle mesh every scan becomes, cut like a gem.",
         [("#0B3B46", "deep teal background"), ("#B8F5E6", "lit face"), ("#3FD6BE", "mid face"), ("#12897C", "shadow face")])
def c02():
    R, r = 31.0, 15.5

    def P(rad, deg):
        return (C + rad * math.cos(math.radians(deg)), C - rad * math.sin(math.radians(deg)))
    H = {a: P(R, a) for a in (90, 150, 210, 270, 330, 30)}
    T = {a: P(r, a) for a in (30, 150, 270)}
    faces = [
        (T[30], T[150], T[270]),
        (T[30], T[150], H[90]), (T[150], T[270], H[210]), (T[270], T[30], H[330]),
        (T[30], H[90], H[30]), (T[30], H[30], H[330]),
        (T[150], H[150], H[90]), (T[150], H[210], H[150]),
        (T[270], H[270], H[210]), (T[270], H[330], H[270]),
    ]
    track(list(H.values()))
    light = (-0.5, -0.62, 0.6)
    ln = math.sqrt(sum(v * v for v in light))
    light = tuple(v / ln for v in light)
    shades = ["#12897C", "#1FAF9C", "#3FD6BE", "#83EBD6", "#B8F5E6"]
    cols, monos = [], []
    for face in faces:
        cx = sum(p[0] for p in face) / 3 - C
        cy = sum(p[1] for p in face) / 3 - C
        z = math.sqrt(max(R * R - cx * cx - cy * cy, 1))
        n = math.sqrt(cx * cx + cy * cy + z * z)
        b = (cx * light[0] + cy * light[1] + z * light[2]) / n
        idx = max(0, min(4, int((b - 0.15) / 0.17)))
        cols.append(f'<polygon fill="{shades[idx]}" points="{pts(inset(list(face), 0.7))}"/>')
        monos.append(f'<polygon points="{pts(inset(list(face), 1.5))}"/>')
    fg = svg(NL.join(cols))
    mono = svg(f'<g fill="{MONO}">' + NL + NL.join(monos) + NL + "</g>")
    # Notification glyph (24 dp, unmasked): 7 faces instead of 10 so the gaps
    # stay a full 1 dp wide. Each outer pair of triangles is coplanar in this
    # projection (T lies on the H-H chord), so it merges into one triangle.
    k, cc = 10.5 / R, 12.0

    def n(p):
        return (cc + (p[0] - C) * k, cc + (p[1] - C) * k)
    simple = [
        (T[30], T[150], T[270]),
        (T[30], T[150], H[90]), (T[150], T[270], H[210]), (T[270], T[30], H[330]),
        (H[90], H[30], H[330]), (H[210], H[150], H[90]), (H[330], H[270], H[210]),
    ]
    glyph = "".join(f'<polygon points="{pts(inset([n(p) for p in face], 0.5))}"/>' for face in simple)
    notif = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="24" height="24">' + NL
             + f'<g fill="#FFFFFF">{glyph}</g>' + NL + "</svg>" + NL)
    return fg, bg_radial("#145664", "#08262E", 0.35, 0.3, 0.9), mono, notif


# ------------------------------------------------------------ 03 Contour
@concept(3, "contour", "Stripe",
         "Straight light stripes bend as they cross an object: structured-light depth, drawn as a contour stack.",
         [("#F3EDE2", "paper background"), ("#1B2F52", "stripe ink"), ("#E5484D", "accent stripe")])
def c03():
    ys = [30, 41, 52, 63, 74]
    scx, scy, sr, k = 54, 57, 19, 0.4
    paths, monos = [], []
    for i, y in enumerate(ys):
        half = math.sqrt(max(29.5 ** 2 - (y - C) ** 2, 0))
        if half < 8:
            continue
        xs = [C - half + (2 * half) * j / 40 for j in range(41)]
        line = []
        for x in xs:
            dz = sr * sr - (x - scx) ** 2 - (y - scy) ** 2
            disp = k * math.sqrt(dz) if dz > 0 else 0
            line.append((x, y - disp))
        track([(line[0][0] - 2.5, line[0][1]), (line[-1][0] + 2.5, line[-1][1])])
        d = "M" + " L".join(f"{f(x)},{f(yy)}" for x, yy in line)
        # simplify: drop collinear interior points on the straight parts
        d = simplify_polyline(line)
        color = "#E5484D" if i == 2 else "#1B2F52"
        paths.append(f'<path stroke="{color}" d="{d}"/>')
        monos.append(f'<path d="{d}"/>')
    attrs = 'fill="none" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"'
    fg = svg(f'<g {attrs}>\n' + "\n".join(paths) + "\n</g>")
    mono = svg(f'<g {attrs} stroke="{MONO}">\n' + "\n".join(monos) + "\n</g>")
    return fg, bg_solid("#F3EDE2"), mono


def simplify_polyline(line):
    keep = [line[0]]
    for a, b in zip(line[1:-1], line[2:]):
        p = keep[-1]
        cross = (a[0] - p[0]) * (b[1] - p[1]) - (a[1] - p[1]) * (b[0] - p[0])
        if abs(cross) > 0.05:
            keep.append(a)
    keep.append(line[-1])
    return "M" + " L".join(f"{f(x)},{f(y)}" for x, y in keep)


# ------------------------------------------------------------ 04 Extrude P
@concept(4, "extrude-p", "Block P",
         "A solid, extruded “P” whose side faces show the depth the app recovers from a flat camera.",
         [("#FFB627", "amber background"), ("#FF8A1F", "amber shade"), ("#FFFFFF", "front face"), ("#6B2A00", "depth face")])
def c04():
    # P outline: stem x0..x0+sw, height h; bowl height bh with round right side.
    x0, y0, sw, h, bh, bw, o = 35.0, 29.0, 12.0, 45.0, 28.0, 33.0, 5.5
    br = bh / 2  # bowl radius
    xr = x0 + bw - br  # bowl arc centre x
    ycb = y0 + br
    hole_t, hole_b = y0 + 9, y0 + bh - 9
    hr = (hole_b - hole_t) / 2
    hx0 = x0 + sw
    hxr = xr - 2  # hole arc centre x
    outer = (f"M{f(x0)},{f(y0)}H{f(xr)}A{f(br)},{f(br)} 0 0 1 {f(xr)},{f(y0 + bh)}"
             f"H{f(x0 + sw)}V{f(y0 + h)}H{f(x0)}Z")
    hole = (f"M{f(hx0)},{f(hole_t)}H{f(hxr)}A{f(hr)},{f(hr)} 0 0 1 {f(hxr)},{f(hole_b)}H{f(hx0)}Z")
    # Sweep of outline along v=(o,o): unshifted up/left parts, shifted down/right parts.
    s45 = math.sqrt(0.5)
    tx, ty = xr + br * s45, ycb - br * s45  # tangent point at -45 deg
    sweep = (f"M{f(x0)},{f(y0)}H{f(xr)}A{f(br)},{f(br)} 0 0 1 {f(tx)},{f(ty)}"
             f"L{f(tx + o)},{f(ty + o)}A{f(br)},{f(br)} 0 0 1 {f(xr + o)},{f(y0 + bh + o)}"
             f"H{f(x0 + sw + o)}V{f(y0 + h + o)}H{f(x0 + o)}Z")
    # Through the counter we see background where hole ∩ (hole+v).
    yy = hole_t + o
    dx = math.sqrt(max(hr * hr - (yy - (hole_t + hr)) ** 2, 0))
    see = (f"M{f(hx0 + o)},{f(yy)}H{f(hxr + dx)}A{f(hr)},{f(hr)} 0 0 1 {f(hxr)},{f(hole_b)}H{f(hx0 + o)}Z")
    track([(x0, y0), (x0, y0 + h), (x0 + o, y0 + h + o), (x0 + sw + o, y0 + h + o)]
          + arc_pts(xr + o, ycb + o, br, -45, 90) + arc_pts(xr, ycb, br, -90, -45))
    fg = svg(f'<path fill="#6B2A00" fill-rule="evenodd" d="{sweep}{see}"/>\n'
             f'<path fill="#FFFFFF" fill-rule="evenodd" d="{outer}{hole}"/>')
    mono = svg(f'<path fill="{MONO}" fill-opacity="0.45" fill-rule="evenodd" d="{sweep}{see}"/>\n'
               f'<path fill="{MONO}" fill-rule="evenodd" d="{outer}{hole}"/>')
    return fg, bg_linear("#FFC542", "#FF8A1F", 0, 0, 0.4, 1), mono


# ------------------------------------------------------------ 05 Lens cube
def hex_cube(cx, cy, r):
    def P(deg):
        return (cx + r * math.cos(math.radians(deg)), cy + r * math.sin(math.radians(deg)))
    c = (cx, cy)
    top = [c, P(210), P(270), P(330)]
    left = [c, P(90), P(150), P(210)]
    right = [c, P(330), P(30), P(90)]
    return top, left, right


@concept(5, "lens-cube", "Lens Cube",
         "A plain camera whose lens holds a cube: an ordinary phone camera that sees in 3D.",
         [("#1D2731", "slate background"), ("#F4F6F8", "camera body"), ("#7DD3FC", "cube light"), ("#0EA5E9", "cube mid"), ("#075985", "cube dark")])
def c05():
    body = "M37,38H44L47.5,32H60.5L64,38H71A9,9 0 0 1 80,47V69A9,9 0 0 1 71,78H37A9,9 0 0 1 28,69V47A9,9 0 0 1 37,38Z"
    lens = "M54,42.5A15.5,15.5 0 1 0 54,73.5A15.5,15.5 0 1 0 54,42.5Z"
    flash = "M69,45.5a2.5,2.5 0 1 0 5,0a2.5,2.5 0 1 0 -5,0Z"
    track(arc_pts(37, 47, 9, 180, 270) + arc_pts(37, 69, 9, 90, 180) + arc_pts(71, 69, 9, 0, 90)
          + [(47.5, 32), (60.5, 32)])
    top, left, right = hex_cube(54, 58, 11)
    fg = svg(f'<path fill="#F4F6F8" fill-rule="evenodd" d="{body}{lens}{flash}"/>\n'
             f'<polygon fill="#7DD3FC" points="{pts(top)}"/>\n'
             f'<polygon fill="#0EA5E9" points="{pts(left)}"/>\n'
             f'<polygon fill="#075985" points="{pts(right)}"/>')
    faces = "".join(f'<polygon points="{pts(inset(p, 0.9))}"/>' for p in (top, left, right))
    mono = svg(f'<g fill="{MONO}"><path fill-rule="evenodd" d="{body}{lens}{flash}"/>\n{faces}</g>')
    return fg, bg_linear("#26323E", "#141B22"), mono


# ------------------------------------------------------------ 06 Point cloud
@concept(6, "point-cloud", "Cloud",
         "A sphere made only of sampled points, near points larger: what the scanner actually sees before meshing.",
         [("#0E1A14", "night-green background"), ("#D9F99D", "near points"), ("#65C466", "far points")])
def c06():
    N, R = 150, 28.0
    ga = math.pi * (3 - math.sqrt(5))
    tilt = math.radians(25)
    near, far, monos = [], [], []
    for i in range(N):
        yv = 1 - 2 * (i + 0.5) / N
        rr = math.sqrt(1 - yv * yv)
        th = ga * i
        x, z = rr * math.cos(th), rr * math.sin(th)
        # tilt towards viewer around x axis
        y2 = yv * math.cos(tilt) - z * math.sin(tilt)
        z2 = yv * math.sin(tilt) + z * math.cos(tilt)
        if z2 < -0.15:
            continue
        px, py = C + R * x, C - R * y2
        rad = 0.75 + 1.75 * max(z2, 0)
        dot = f'<circle cx="{f(px)}" cy="{f(py)}" r="{f(rad)}"/>'
        (near if z2 > 0.45 else far).append(dot)
        monos.append(f'<circle cx="{f(px)}" cy="{f(py)}" r="{f(rad + 0.15)}"/>')
        track([(px + (rad if px > C else -rad), py + (rad if py > C else -rad))])
    fg = svg(f'<g fill="#65C466">{"".join(far)}</g>\n<g fill="#D9F99D">{"".join(near)}</g>')
    mono = svg(f'<g fill="{MONO}">{"".join(monos)}</g>')
    return fg, bg_radial("#173326", "#0A130E", 0.5, 0.45, 0.75), mono


# ------------------------------------------------------------ 07 Baseline
@concept(7, "baseline", "Baseline",
         "Two viewpoints a short baseline apart, sight lines meeting on one point: stereo depth in its simplest form.",
         [("#0B5D4B", "green background"), ("#FFFFFF", "viewpoints and rays"), ("#FFD166", "target point")])
def c07():
    L, Rr, T = (35.5, 68.0), (72.5, 68.0), (54.0, 33.5)
    eye_w, eye_h = 9.5, 5.8

    def eye(cx, cy):
        return (f"M{f(cx - eye_w)},{f(cy)}Q{f(cx)},{f(cy - eye_h * 2)} {f(cx + eye_w)},{f(cy)}"
                f"Q{f(cx)},{f(cy + eye_h * 2)} {f(cx - eye_w)},{f(cy)}Z"
                f"M{f(cx - 3.6)},{f(cy)}a3.6,3.6 0 1 0 7.2,0a3.6,3.6 0 1 0 -7.2,0Z")
    eyes = eye(*L) + eye(*Rr)
    rays = f"M{f(L[0])},{f(L[1] - 7)}L{f(T[0])},{f(T[1])}L{f(Rr[0])},{f(Rr[1] - 7)}"
    track([(L[0] - eye_w, L[1]), (Rr[0] + eye_w, Rr[1]), (L[0], L[1] + eye_h), (Rr[0], Rr[1] + eye_h),
           (T[0], T[1] - 7)])
    target = f'<circle cx="{f(T[0])}" cy="{f(T[1])}" r="6.5"/>'
    fg = svg(f'<path fill="none" stroke="#FFFFFF" stroke-opacity="0.9" stroke-width="4.5" stroke-linecap="round" stroke-linejoin="round" d="{rays}"/>\n'
             f'<path fill="#FFFFFF" fill-rule="evenodd" d="{eyes}"/>\n'
             f'<g fill="#FFD166">{target}</g>')
    mono = svg(f'<g fill="{MONO}"><path fill="none" stroke="{MONO}" stroke-width="4.5" stroke-linecap="round" stroke-linejoin="round" d="{rays}"/>\n'
               f'<path fill-rule="evenodd" d="{eyes}"/>{target}</g>')
    return fg, bg_linear("#0E7A62", "#08443A"), mono


# ------------------------------------------------------------ 08 Diorama
@concept(8, "diorama", "Diorama",
         "An isometric cut-away room with one object inside: the app scans spaces, not just things.",
         [("#0B2545", "navy background"), ("#FFB703", "floor"), ("#8ECAE6", "lit wall"), ("#3C8DB5", "shade wall"), ("#FB5607", "object")])
def c08():
    s, hgt, t = 31.0, 19.0, 3.6
    ex = (math.cos(math.radians(30)), math.sin(math.radians(30)))
    ey = (-ex[0], ex[1])

    def add(p, v, k=1.0):
        return (p[0] + v[0] * k, p[1] + v[1] * k)
    up = (0, -1)
    B = (C, 0)
    # floor
    F = [B, add(B, ex, s), add(add(B, ex, s), ey, s), add(B, ey, s)]
    WL = [B, add(B, ey, s), add(add(B, ey, s), up, hgt), add(B, up, hgt)]  # left wall (lit)
    WR = [B, add(B, up, hgt), add(add(B, ex, s), up, hgt), add(B, ex, s)]  # right wall
    Bt = add(B, up, hgt)
    capL = [Bt, add(Bt, ey, s), add(add(Bt, ey, s), ex, -t), add(Bt, ex, -t)]
    capR = [Bt, add(Bt, ey, -t), add(add(Bt, ex, s), ey, -t), add(Bt, ex, s)]
    capC = [Bt, add(Bt, ex, -t), add(add(Bt, ex, -t), ey, -t), add(Bt, ey, -t)]
    endL = [add(B, ey, s), add(add(B, ey, s), ex, -t), add(add(add(B, ey, s), ex, -t), up, hgt), add(add(B, ey, s), up, hgt)]
    endR = [add(B, ex, s), add(add(B, ex, s), up, hgt), add(add(add(B, ex, s), up, hgt), ey, -t), add(add(B, ex, s), ey, -t)]
    # small box on the floor
    bs, bh = 10.0, 9.0
    b0 = add(add(B, ex, 13), ey, 12)
    btop0 = add(b0, up, bh)
    boxT = [btop0, add(btop0, ex, bs), add(add(btop0, ex, bs), ey, bs), add(btop0, ey, bs)]
    boxL = [add(btop0, ey, bs), add(add(btop0, ex, bs), ey, bs), add(add(b0, ex, bs), ey, bs), add(b0, ey, bs)]
    boxR = [add(add(btop0, ex, bs), ey, bs), add(btop0, ex, bs), add(b0, ex, bs), add(add(b0, ex, bs), ey, bs)]
    groups = [(F, "#FFB703"), (WL, "#8ECAE6"), (WR, "#3C8DB5"), (capL, "#F1F7FB"), (capR, "#F1F7FB"),
              (capC, "#F1F7FB"), (endL, "#5FA8CF"), (endR, "#24688C"),
              (boxT, "#FF8A4C"), (boxL, "#FB5607"), (boxR, "#C2410C")]
    # centre vertically: shift all polys so the bounding box is centred on C
    allp = [p for g, _ in groups for p in g]
    ymin, ymax = min(p[1] for p in allp), max(p[1] for p in allp)
    dy = C - (ymin + ymax) / 2 + 1
    groups = [([(x, y + dy) for x, y in g], col) for g, col in groups]
    track([p for g, _ in groups for p in g])
    fg = svg("\n".join(f'<polygon fill="{col}" points="{pts(g)}"/>' for g, col in groups))
    # mono: floor + walls (caps merged into walls) + box, separated by gaps
    Fm, WLm, WRm = groups[0][0], groups[1][0], groups[2][0]
    capm = [groups[i][0] for i in (3, 4, 5, 6, 7)]
    boxm = [groups[i][0] for i in (8, 9, 10)]
    mono_polys = [inset(Fm, 1.0)]
    mono_polys += [inset(WLm, 1.0), inset(WRm, 1.0)]
    mono_polys += [inset(p, 0.3) for p in capm]
    mono_polys += [inset(p, 0.7) for p in boxm]
    mono_floor = f'<polygon fill-opacity="0.55" points="{pts(mono_polys[0])}"/>'
    rest = "".join(f'<polygon points="{pts(p)}"/>' for p in mono_polys[1:])
    mono = svg(f'<g fill="{MONO}">{mono_floor}\n{rest}</g>')
    return fg, bg_linear("#123A66", "#081B33"), mono


# ------------------------------------------------------------ 09 Sweep
def catmull(points, n=8):
    out = []
    P = [points[0]] + points + [points[-1]]
    for i in range(1, len(P) - 2):
        p0, p1, p2, p3 = P[i - 1], P[i], P[i + 1], P[i + 2]
        for j in range(n):
            t = j / n
            t2, t3 = t * t, t * t * t
            out.append(tuple(0.5 * ((2 * p1[k]) + (-p0[k] + p2[k]) * t + (2 * p0[k] - 5 * p1[k] + 4 * p2[k] - p3[k]) * t2
                                    + (-p0[k] + 3 * p1[k] - 3 * p2[k] + p3[k]) * t3) for k in range(2)))
    out.append(points[-1])
    return out


@concept(9, "sweep", "Sweep",
         "A scan line passes over a vase: wireframe above, solid captured model below — the moment of scanning.",
         [("#0A1C22", "deep background"), ("#F1F5F9", "captured surface"), ("#7DA3AE", "wireframe"), ("#FF4F7B", "scan line")])
def c09():
    prof = [(29, 9.5), (32, 7.5), (39, 8), (47, 14.5), (56, 17.5), (66, 16.5), (74, 12.5), (79, 10.5)]
    curve = catmull([(w, y) for y, w in prof], 6)  # (halfwidth, y)
    scan_y = 55.0

    def outline(y_from, y_to):
        seg = [(w, y) for w, y in curve if y_from <= y <= y_to]
        return seg
    lower = outline(scan_y, 80)
    # interpolate the half width at scan_y
    for (w1, y1), (w2, y2) in zip(curve, curve[1:]):
        if y1 <= scan_y <= y2:
            ws = w1 + (w2 - w1) * (scan_y - y1) / (y2 - y1)
    right = [(C + ws, scan_y)] + [(C + w, y) for w, y in lower]
    left = [(C - w, y) for w, y in reversed(lower)] + [(C - ws, scan_y)]
    solid = "M" + " L".join(f"{f(x)},{f(y)}" for x, y in right + left) + "Z"
    upper = [(w, y) for w, y in curve if y <= scan_y] + [(ws, scan_y)]
    up_r = " L".join(f"{f(C + w)},{f(y)}" for w, y in upper)
    up_l = " L".join(f"{f(C - w)},{f(y)}" for w, y in upper)
    lip = upper[0]
    wire_outline = (f"M{f(C - lip[0])},{f(lip[1])}L{f(C + lip[0])},{f(lip[1])}"
                    f"M{up_r}M{up_l}")
    rings = []
    for yr in (38, 47):
        w = min(curve, key=lambda p: abs(p[1] - yr))[0]
        rings.append(f"M{f(C - w)},{f(yr)}A{f(w)},{f(w * 0.28)} 0 0 0 {f(C + w)},{f(yr)}")
    wire = wire_outline + "".join(rings)
    track([(C + w, y) for w, y in curve] + [(23, scan_y), (85, scan_y)])
    scan = f"M24,{f(scan_y)}H84"
    defs = ('<linearGradient id="s" gradientUnits="userSpaceOnUse" x1="21" y1="0" x2="87" y2="0">'
            '<stop offset="0" stop-color="#FF4F7B" stop-opacity="0"/><stop offset=".18" stop-color="#FF4F7B"/>'
            '<stop offset=".82" stop-color="#FF4F7B"/><stop offset="1" stop-color="#FF4F7B" stop-opacity="0"/></linearGradient>')
    fg = svg(f'<path fill="#F1F5F9" d="{solid}"/>\n'
             f'<path fill="none" stroke="#7DA3AE" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round" d="{wire}"/>\n'
             f'<path stroke="url(#s)" stroke-width="4.5" stroke-linecap="round" d="M21,{f(scan_y)}H87"/>', defs)
    mono = svg(f'<g fill="{MONO}"><path d="{solid}"/></g>\n'
               f'<path fill="none" stroke="{MONO}" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round" d="{wire}"/>\n'
               f'<path stroke="{MONO}" stroke-width="4.5" stroke-linecap="round" d="{scan}"/>')
    return fg, bg_linear("#10303A", "#06141A"), mono


# ------------------------------------------------------------ 10 Tunnel
@concept(10, "tunnel", "Tunnel",
         "Nested arches stepping from hot to bright toward a vanishing point: depth as pure colour and perspective.",
         [("#1A1210", "warm-black background"), ("#D9480F", "near arch"), ("#F08C00", "mid arch"), ("#FFC53D", "far arch"), ("#FFF3BF", "vanishing light")])
def c10():
    V = (54.0, 47.0)

    def arch(scale):
        hw = 22.0 * scale
        cx, cy = V[0], V[1] + (49.0 - V[1]) * scale  # arc centre
        bottom = V[1] + (76.0 - V[1]) * scale
        return (f"M{f(cx - hw)},{f(bottom)}V{f(cy)}A{f(hw)},{f(hw)} 0 0 1 {f(cx + hw)},{f(cy)}V{f(bottom)}Z",
                (cx, cy, hw, bottom))
    scales = [1.0, 0.72, 0.48, 0.26]
    cols = ["#D9480F", "#F08C00", "#FFC53D", "#FFF3BF"]
    shapes = []
    for sc, col in zip(scales, cols):
        d, (cx, cy, hw, bottom) = arch(sc)
        if sc == 1.0:
            track(arc_pts(cx, cy, hw, 180, 360) + [(cx - hw, bottom), (cx + hw, bottom)])
        shapes.append((d, col))
    fg = svg("\n".join(f'<path fill="{col}" d="{d}"/>' for d, col in shapes))
    mono = svg(f'<path fill="{MONO}" fill-rule="evenodd" d="{"".join(d for d, _ in shapes)}"/>')
    return fg, bg_radial("#2A1A14", "#140D0B", 0.5, 0.42, 0.7), mono


# --------------------------------------------------------------- output


def main():
    meta = []
    for c in CONCEPTS:
        layers = c["fn"]()
        fg, bg, mono = layers[:3]
        notif = layers[3] if len(layers) > 3 else None
        check_fit(c["name"])
        folder = os.path.join(ROOT, f"concept-{c['num']:02d}-{c['slug']}")
        os.makedirs(folder, exist_ok=True)
        files = [("foreground.svg", fg), ("background.svg", bg), ("monochrome.svg", mono)]
        if notif:
            files.append(("notification.svg", notif))
        for fname, data in files:
            with open(os.path.join(folder, fname), "w", encoding="utf-8", newline="\n") as fh:
                fh.write(data)
        meta.append(dict(c, fg=fg, bg=bg, mono=mono, notif=notif, folder=os.path.basename(folder)))
    build_preview(meta)


def build_preview(meta):
    import json
    tpl_path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "preview_template.html")
    with open(tpl_path, encoding="utf-8") as fh:
        tpl = fh.read()
    data = [dict(num=m["num"], slug=m["slug"], folder=m["folder"], name=m["name"], rationale=m["rationale"],
                 palette=m["palette"], fg=m["fg"], bg=m["bg"], mono=m["mono"], notif=m["notif"]) for m in meta]
    out = tpl.replace("/*__DATA__*/[]", json.dumps(data, ensure_ascii=False))
    with open(os.path.join(ROOT, "preview.html"), "w", encoding="utf-8", newline="\n") as fh:
        fh.write(out)
    print("wrote preview.html", len(out), "bytes")


if __name__ == "__main__":
    main()
