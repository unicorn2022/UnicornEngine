#!/usr/bin/env python3
"""Generate a high-craft Vocaloid / Luo Tianyi Live Concert Arena glTF scene.

Outputs:
- Content/Scenes/LuoTianyiDate/Assets/LuoTianyiConcertStage.gltf + .bin
- Procedural PBR & HDR-emissive textures under Assets/textures/concert_*.png

Coordinate Convention (glTF Y-up, meters):
  AssetImporter.cpp maps (x_g, y_g, z_g) -> UE (X=-z_g*100, Y=+x_g*100, Z=+y_g*100)
  - Y = 0.0m: Main stage deck top surface (Luo Tianyi stands at origin facing +Z)
  - +Z: Front of stage / camera & main audience sea of lightsticks
  - -Z: Back of stage / giant curved LED screen & elevated light riser
  - +/-X: Stage left / right wings, trusses, speakers, angled wing screens
"""

from __future__ import annotations

import json
import math
import os
from typing import List, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
ASSETS_DIR = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets")
TEX_DIR = os.path.join(ASSETS_DIR, "textures")
OUT_GLTF = os.path.join(ASSETS_DIR, "LuoTianyiConcertStage.gltf")
OUT_BIN = os.path.join(ASSETS_DIR, "LuoTianyiConcertStage.bin")


# ---------------------------------------------------------------------------
# Procedural Concert Textures
# ---------------------------------------------------------------------------

def _load_font(size: int):
    for p in (
        r"C:\Windows\Fonts\segoeui.ttf",
        r"C:\Windows\Fonts\segoeuib.ttf",
        r"C:\Windows\Fonts\arialbd.ttf",
        r"C:\Windows\Fonts\arial.ttf",
    ):
        if os.path.exists(p):
            try:
                return ImageFont.truetype(p, size)
            except Exception:
                pass
    return ImageFont.load_default()


def generate_textures() -> None:
    os.makedirs(TEX_DIR, exist_ok=True)

    # 1. Main Curved LED Screen (1024 x 512)
    W, H = 1024, 512
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    nx = (xx / (W - 1)) * 2.0 - 1.0
    ny = (yy / (H - 1)) * 2.0 - 1.0
    r = np.hypot(nx * 1.15, ny + 0.12)

    # Deep midnight cosmic indigo -> subtle Tianyi-blue / violet glow core
    bg_r = np.clip(6 + 22 * np.exp(-r * 2.1) + 18 * np.exp(-((nx + 0.65) ** 2 + (ny + 0.1) ** 2) * 2.2), 0, 255)
    bg_g = np.clip(10 + 48 * np.exp(-r * 1.9) + 12 * np.exp(-((nx - 0.65) ** 2 + (ny - 0.2) ** 2) * 2.0), 0, 255)
    bg_b = np.clip(28 + 95 * np.exp(-r * 1.55) + 45 * np.exp(-((nx + 0.65) ** 2) * 1.8), 0, 255)

    # Diagonal subtle LED pixel scanline grid
    grid = (0.90 + 0.10 * ((xx.astype(np.int32) % 4 != 0) & (yy.astype(np.int32) % 4 != 0)))
    arr = np.stack([bg_r * grid, bg_g * grid, bg_b * grid], axis=-1).astype(np.uint8)
    img = Image.fromarray(arr, mode="RGB")
    glow = Image.new("RGB", (W, H), (0, 0, 0))
    dg = ImageDraw.Draw(glow)

    # Aurora waves across mid-lower screen
    for wave_i, (col, amp, freq, ph, y0, lw) in enumerate([
        ((60, 200, 255), 34, 2.2, 0.2, 300, 5),
        ((165, 95, 255), 26, 2.8, 1.4, 330, 4),
        ((255, 95, 185), 20, 3.4, 2.6, 355, 3),
    ]):
        pts = []
        for x in range(0, W + 8, 8):
            t = x / float(W)
            y = y0 + amp * math.sin(t * math.pi * 2.0 * freq + ph) + 12 * math.cos(t * math.pi * 4.0)
            pts.append((x, y))
        dg.line(pts, fill=col, width=lw)

    # Concentric star halo rings behind center stage
    cx, cy = W // 2, int(H * 0.44)
    for rad, col, lw in [(195, (48, 168, 255), 4), (162, (120, 224, 255), 2), (128, (180, 120, 255), 3)]:
        dg.ellipse((cx - rad, cy - rad, cx + rad, cy + rad), outline=col, width=lw)

    # Subtle 4-point star flare inside halo
    star_pts = []
    for k in range(8):
        ang = k * math.pi / 4.0 - math.pi / 2.0
        rr = 96 if k % 2 == 0 else 28
        star_pts.append((cx + rr * math.cos(ang), cy + rr * math.sin(ang)))
    dg.polygon(star_pts, outline=(180, 240, 255), width=3)

    # Glowing music equalizer spectrum bars along bottom edge
    rng = np.random.default_rng(14)
    n_bars = 56
    bar_w = W / n_bars
    for bi in range(n_bars):
        dist = abs(bi - n_bars * 0.5) / (n_bars * 0.5)
        h_val = (1.0 - 0.55 * dist) * float(rng.uniform(42, 165))
        x0 = int(bi * bar_w + 3)
        x1 = int((bi + 1) * bar_w - 3)
        y1 = H - 22
        y0 = int(y1 - h_val)
        # Cyan center blending to violet/pink wings
        t_col = min(1.0, dist * 1.15)
        cr = int(75 + 165 * t_col)
        cg = int(212 - 90 * t_col)
        cb = int(255 - 25 * t_col)
        dg.rectangle((x0, y0, x1, y1), fill=(cr, cg, cb))

    # Scattered cosmic stars / bokeh dots
    for _ in range(140):
        sx = int(rng.integers(12, W - 12))
        sy = int(rng.integers(12, H - 120))
        sr = int(rng.choice([1, 1, 2, 3, 4]))
        sc = [(140, 235, 255), (255, 240, 195), (210, 150, 255), (255, 160, 215)][int(rng.integers(0, 4))]
        dg.ellipse((sx - sr, sy - sr, sx + sr, sy + sr), fill=sc)

    # Crisp glowing concert title
    f_big = _load_font(54)
    f_sub = _load_font(22)
    title = "LUO TIANYI"
    sub = "LIVE CONCERT · STARLIGHT STAGE"
    tb = dg.textbbox((0, 0), title, font=f_big)
    sb = dg.textbbox((0, 0), sub, font=f_sub)
    dg.text((cx - (tb[2] - tb[0]) // 2, cy - 36), title, font=f_big, fill=(215, 248, 255))
    dg.text((cx - (sb[2] - sb[0]) // 2, cy + 32), sub, font=f_sub, fill=(110, 215, 255))

    # Frame border trim
    dg.rectangle((4, 4, W - 5, H - 5), outline=(90, 210, 255), width=6)

    glow_blur = glow.filter(ImageFilter.GaussianBlur(radius=9.0))
    comp = np.clip(np.asarray(img, np.float32) + np.asarray(glow_blur, np.float32) * 0.95 + np.asarray(glow, np.float32) * 0.85, 0, 255).astype(np.uint8)
    Image.fromarray(comp, mode="RGB").save(os.path.join(TEX_DIR, "concert_main_led.png"))

    # 2. Side Wing LED Screen (512 x 512)
    SW, SH = 512, 512
    syy, sxx = np.mgrid[0:SH, 0:SW].astype(np.float32)
    snx = (sxx / (SW - 1)) * 2.0 - 1.0
    sny = (syy / (SH - 1)) * 2.0 - 1.0
    sr = np.hypot(snx, sny)
    sbg = np.stack([
        np.clip(8 + 26 * np.exp(-sr * 1.9), 0, 255),
        np.clip(12 + 40 * np.exp(-sr * 1.8), 0, 255),
        np.clip(30 + 96 * np.exp(-sr * 1.4), 0, 255),
    ], axis=-1).astype(np.uint8)
    simg = Image.fromarray(sbg, mode="RGB")
    sglow = Image.new("RGB", (SW, SH), (0, 0, 0))
    sdg = ImageDraw.Draw(sglow)
    for k in range(4):
        rad = 70 + k * 42
        pts = [(256, 256 - rad), (256 + rad, 256), (256, 256 + rad), (256 - rad, 256)]
        col = (80, 215, 255) if k % 2 == 0 else (185, 105, 255)
        sdg.polygon(pts, outline=col, width=4)
    for bi in range(20):
        bh = int(rng.uniform(35, 150))
        x0 = 26 + bi * 23
        col = (70, 200, 255) if bi % 2 == 0 else (200, 105, 255)
        sdg.rectangle((x0, SH - 28 - bh, x0 + 16, SH - 28), fill=col)
    sdg.rectangle((4, 4, SW - 5, SH - 5), outline=(102, 204, 255), width=6)
    sblur = sglow.filter(ImageFilter.GaussianBlur(radius=7.0))
    scomp = np.clip(np.asarray(simg, np.float32) + np.asarray(sblur, np.float32) * 0.9 + np.asarray(sglow, np.float32) * 0.85, 0, 255).astype(np.uint8)
    Image.fromarray(scomp, mode="RGB").save(os.path.join(TEX_DIR, "concert_wing_led.png"))

    # 3. Glossy Dark Stage Floor Albedo / MetallicRoughness / Emissive Ring (1024 x 1024)
    FW, FH = 1024, 1024
    fyy, fxx = np.mgrid[0:FH, 0:FW].astype(np.float32)
    fx = (fxx / (FW - 1)) * 2.0 - 1.0
    fy = (fyy / (FH - 1)) * 2.0 - 1.0
    fr = np.hypot(fx, fy)
    # Dark obsidian brushed tile grid
    tile_x = (fxx % 64 < 2)
    tile_y = (fyy % 64 < 2)
    seam = (tile_x | tile_y).astype(np.float32)
    f_albedo = np.stack([
        np.clip(20 + 6 * np.sin(fxx * 0.08) * np.cos(fyy * 0.08) - 10 * seam, 6, 40),
        np.clip(24 + 8 * np.sin(fxx * 0.08) * np.cos(fyy * 0.08) - 10 * seam, 8, 48),
        np.clip(38 + 12 * np.sin(fxx * 0.08) * np.cos(fyy * 0.08) - 12 * seam, 14, 66),
    ], axis=-1).astype(np.uint8)
    Image.fromarray(f_albedo, mode="RGB").save(os.path.join(TEX_DIR, "concert_floor_albedo.png"))

    # MetallicRoughness (G=roughness, B=metallic): glossy reflective tiles (0.16..0.24), matte seams
    rough = np.clip(0.16 + 0.05 * np.sin(fxx * 0.05) + 0.35 * seam, 0.14, 0.65)
    metal = np.clip(0.62 - 0.35 * seam, 0.2, 0.72)
    mr = np.stack([np.full_like(rough, 255), (rough * 255), (metal * 255)], axis=-1).astype(np.uint8)
    Image.fromarray(mr, mode="RGB").save(os.path.join(TEX_DIR, "concert_floor_mr.png"))

    # Emissive geometric star-compass ring centered on stage deck!
    fem = Image.new("RGB", (FW, FH), (0, 0, 0))
    fdg = ImageDraw.Draw(fem)
    fc = FW // 2
    for rad, col, lw in [(230, (70, 200, 255), 8), (195, (180, 240, 255), 4), (355, (145, 95, 255), 6), (425, (60, 185, 255), 5)]:
        fdg.ellipse((fc - rad, fc - rad, fc + rad, fc + rad), outline=col, width=lw)
    # 8-point subtle compass rays
    for k in range(8):
        ang = k * math.pi / 4.0
        x0, y0 = fc + 195 * math.cos(ang), fc + 195 * math.sin(ang)
        x1, y1 = fc + 355 * math.cos(ang), fc + 355 * math.sin(ang)
        col = (95, 215, 255) if k % 2 == 0 else (180, 120, 255)
        fdg.line((x0, y0, x1, y1), fill=col, width=4)
    # Inner hexagon star
    for off in (0.0, math.pi / 4.0):
        pts = [(fc + 165 * math.cos(off + k * math.pi / 2.0), fc + 165 * math.sin(off + k * math.pi / 2.0)) for k in range(4)]
        fdg.polygon(pts, outline=(135, 230, 255), width=4)
    fblur = fem.filter(ImageFilter.GaussianBlur(radius=6.0))
    fcomp = np.clip(np.asarray(fblur, np.float32) * 0.85 + np.asarray(fem, np.float32) * 0.95, 0, 255).astype(np.uint8)
    Image.fromarray(fcomp, mode="RGB").save(os.path.join(TEX_DIR, "concert_floor_emissive.png"))
    print("[tex] Generated concert LED, wing, and reflective floor textures.")


# ---------------------------------------------------------------------------
# Minimal glTF Mesh Builder (grouped by material for clean draw calls!)
# ---------------------------------------------------------------------------

class MatBucket:
    def __init__(self, mat_idx: int):
        self.mat_idx = mat_idx
        self.pos: List[Tuple[float, float, float]] = []
        self.nrm: List[Tuple[float, float, float]] = []
        self.uv: List[Tuple[float, float]] = []
        self.idx: List[int] = []

    def add_quad_ccw(
        self,
        p0: Tuple[float, float, float],
        p1: Tuple[float, float, float],
        p2: Tuple[float, float, float],
        p3: Tuple[float, float, float],
        normal: Tuple[float, float, float],
        uv0=(0.0, 0.0), uv1=(1.0, 0.0), uv2=(1.0, 1.0), uv3=(0.0, 1.0),
    ) -> None:
        """Add CCW quad with outward normal."""
        base = len(self.pos)
        self.pos.extend([p0, p1, p2, p3])
        self.nrm.extend([normal, normal, normal, normal])
        self.uv.extend([uv0, uv1, uv2, uv3])
        self.idx.extend([base, base + 1, base + 2, base, base + 2, base + 3])

    def add_box(self, center, size, rot_y_deg: float = 0.0, uv_scale: float = 1.0) -> None:
        cx, cy, cz = center
        hx, hy, hz = size[0] * 0.5, size[1] * 0.5, size[2] * 0.5
        ry = math.radians(rot_y_deg)
        c, s = math.cos(ry), math.sin(ry)

        def xf(x, y, z):
            return (cx + x * c + z * s, cy + y, cz - x * s + z * c)

        def nf(nx, ny, nz):
            return (nx * c + nz * s, ny, -nx * s + nz * c)

        faces = [
            # +Z front
            ((-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz), (0, 0, 1)),
            # -Z back
            ((hx, -hy, -hz), (-hx, -hy, -hz), (-hx, hy, -hz), (hx, hy, -hz), (0, 0, -1)),
            # +X right
            ((hx, -hy, hz), (hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz), (1, 0, 0)),
            # -X left
            ((-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz), (-hx, hy, -hz), (-1, 0, 0)),
            # +Y top
            ((-hx, hy, hz), (hx, hy, hz), (hx, hy, -hz), (-hx, hy, -hz), (0, 1, 0)),
            # -Y bottom
            ((-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz), (0, -1, 0)),
        ]
        for a, b, c0, d, n in faces:
            self.add_quad_ccw(
                xf(*a), xf(*b), xf(*c0), xf(*d), nf(*n),
                (0, 0), (uv_scale, 0), (uv_scale, uv_scale), (0, uv_scale),
            )

    def add_strut(self, p0, p1, radius: float = 0.032, segs: int = 6) -> None:
        a = np.array(p0, dtype=np.float64)
        b = np.array(p1, dtype=np.float64)
        d = b - a
        ln = float(np.linalg.norm(d))
        if ln < 1e-5:
            return
        u = d / ln
        ref = np.array([0.0, 1.0, 0.0]) if abs(u[1]) < 0.9 else np.array([1.0, 0.0, 0.0])
        v = np.cross(u, ref); v /= np.linalg.norm(v)
        w = np.cross(u, v)
        for k in range(segs):
            a0 = 2.0 * math.pi * k / segs
            a1 = 2.0 * math.pi * (k + 1) / segs
            n0 = math.cos(a0) * v + math.sin(a0) * w
            n1 = math.cos(a1) * v + math.sin(a1) * w
            p00 = tuple(a + n0 * radius)
            p01 = tuple(a + n1 * radius)
            p11 = tuple(b + n1 * radius)
            p10 = tuple(b + n0 * radius)
            nm = n0 + n1; nm /= max(1e-9, float(np.linalg.norm(nm)))
            self.add_quad_ccw(p00, p01, p11, p10, (float(nm[0]), float(nm[1]), float(nm[2])))

    def add_cylinder_y(self, center, radius: float, height: float, segs: int = 16, cap_top: bool = True) -> None:
        cx, cy, cz = center
        y0, y1 = cy - height * 0.5, cy + height * 0.5
        for k in range(segs):
            a0 = 2.0 * math.pi * k / segs
            a1 = 2.0 * math.pi * (k + 1) / segs
            x0, z0 = cx + radius * math.cos(a0), cz + radius * math.sin(a0)
            x1, z1 = cx + radius * math.cos(a1), cz + radius * math.sin(a1)
            am = 0.5 * (a0 + a1)
            nm = (math.cos(am), 0.0, math.sin(am))
            self.add_quad_ccw((x0, y0, z0), (x1, y0, z1), (x1, y1, z1), (x0, y1, z0), nm)
            if cap_top:
                base = len(self.pos)
                self.pos.extend([(cx, y1, cz), (x1, y1, z1), (x0, y1, z0)])
                self.nrm.extend([(0.0, 1.0, 0.0)] * 3)
                self.uv.extend([(0.5, 0.5), (0.5 + 0.5 * math.cos(a1), 0.5 + 0.5 * math.sin(a1)), (0.5 + 0.5 * math.cos(a0), 0.5 + 0.5 * math.sin(a0))])
                self.idx.extend([base, base + 1, base + 2])


def build_concert_stage() -> None:
    generate_textures()

    # Materials
    # 0: Stage glossy floor (with luminous star-compass ring)
    # 1: Dark brushed stage apron / frame / dark metal
    # 2: Truss brushed silver-charcoal aluminum
    # 3: Main curved LED screen
    # 4: Side wing LED screen
    # 5: Neon Tianyi-Blue (#66CCFF)
    # 6: Neon Electric Violet (#B066FF)
    # 7: Neon Sakura Pink (#FF66B2)
    # 8: Warm Gold / Spot Lens
    # 9: Arena Dark Enclosure Floor/Walls
    # 10: Audience Lightstick Cyan
    # 11: Audience Lightstick Pink
    # 12: Audience Lightstick White-Gold
    # 13: Speaker Grill Dark
    buckets = {i: MatBucket(i) for i in range(14)}

    def B(i: int) -> MatBucket:
        return buckets[i]

    # 1. Main Stage Deck (Y = 0.0m flush top surface!)
    # UV maps cleanly over the circular 10m x 10m center area so the star ring centers at (0,0,0)!
    B(0).add_quad_ccw(
        (-5.5, 0.0, 3.0), (5.5, 0.0, 3.0), (5.5, 0.0, -4.4), (-5.5, 0.0, -4.4),
        (0.0, 1.0, 0.0), (0.0, 0.85), (1.0, 0.85), (1.0, 0.05),
    )
    # Front thrust T-runway (Y = 0.0m)
    B(1).add_quad_ccw(
        (-2.1, 0.0, 5.2), (2.1, 0.0, 5.2), (2.1, 0.0, 3.0), (-2.1, 0.0, 3.0),
        (0.0, 1.0, 0.0), (0, 0), (1, 0), (1, 1),
    )
    # Stage solid apron/platform body below Y = 0.0m
    B(1).add_box((0.0, -0.56, -0.7), (11.0, 1.12, 7.4))
    B(1).add_box((0.0, -0.56, 4.1), (4.2, 1.12, 2.2))

    # Glowing Tianyi-Blue LED rim strips around stage & T-runway top edge
    B(5).add_box((0.0, -0.04, 5.22), (4.30, 0.09, 0.06))
    B(5).add_box((-2.12, -0.04, 4.1), (0.06, 0.09, 2.24))
    B(5).add_box((2.12, -0.04, 4.1), (0.06, 0.09, 2.24))
    B(5).add_box((-3.82, -0.04, 3.02), (3.44, 0.09, 0.06))
    B(5).add_box((3.82, -0.04, 3.02), (3.44, 0.09, 0.06))
    B(5).add_box((-5.52, -0.04, -0.7), (0.06, 0.09, 7.44))
    B(5).add_box((5.52, -0.04, -0.7), (0.06, 0.09, 7.44))
    # Lower violet accent trim
    B(6).add_box((0.0, -0.96, 5.22), (4.28, 0.07, 0.06))
    B(6).add_box((-3.82, -0.96, 3.02), (3.42, 0.07, 0.06))
    B(6).add_box((3.82, -0.96, 3.02), (3.42, 0.07, 0.06))

    # Recessed subwoofers under front stage lip
    for sx in (-4.4, -3.2, 3.2, 4.4):
        B(13).add_box((sx, -0.52, 3.05), (0.90, 0.65, 0.14))
        B(5).add_box((sx, -0.20, 3.12), (0.90, 0.03, 0.03))

    # Rear elevated light riser + 3 side steps
    B(1).add_box((0.0, 0.28, -5.0), (11.6, 0.56, 1.8))
    B(5).add_box((0.0, 0.54, -4.09), (11.6, 0.06, 0.05))
    for st in range(3):
        yy = 0.14 + st * 0.18
        zz = -3.72 - st * 0.34
        for sx in (-4.4, 4.4):
            B(1).add_box((sx, yy * 0.5, zz), (2.2, yy, 0.34))
            B(5).add_box((sx, yy - 0.01, zz + 0.175), (2.2, 0.03, 0.025))

    # 2. Giant Curved Main LED Screen (11.6m wide x 5.6m tall, Y=0.72..6.32)
    n_seg = 24
    arc_ang = math.radians(52.0)
    arc_rad = 12.6
    arc_cz = 7.2
    y_bot, y_top = 0.72, 6.32
    for s in range(n_seg):
        a0 = -arc_ang * 0.5 + arc_ang * (s / n_seg)
        a1 = -arc_ang * 0.5 + arc_ang * ((s + 1) / n_seg)
        x0, z0 = arc_rad * math.sin(a0), arc_cz - arc_rad * math.cos(a0)
        x1, z1 = arc_rad * math.sin(a1), arc_cz - arc_rad * math.cos(a1)
        am = 0.5 * (a0 + a1)
        nrm = (-math.sin(am), 0.0, math.cos(am))
        u0, u1 = s / n_seg, (s + 1) / n_seg
        # Front glowing LED face (facing +Z toward camera)
        B(3).add_quad_ccw((x0, y_bot, z0), (x1, y_bot, z1), (x1, y_top, z1), (x0, y_top, z0), nrm, (u0, 1.0), (u1, 1.0), (u1, 0.0), (u0, 0.0))
        # Dark backing plate behind LED
        bx0, bz0 = (arc_rad + 0.18) * math.sin(a0), arc_cz - (arc_rad + 0.18) * math.cos(a0)
        bx1, bz1 = (arc_rad + 0.18) * math.sin(a1), arc_cz - (arc_rad + 0.18) * math.cos(a1)
        B(1).add_quad_ccw((bx1, y_bot, bz1), (bx0, y_bot, bz0), (bx0, y_top, bz0), (bx1, y_top, bz1), (-nrm[0], 0.0, -nrm[2]))
    # LED top/bottom neon cyan border rails
    for s in range(n_seg):
        a0 = -arc_ang * 0.5 + arc_ang * (s / n_seg)
        a1 = -arc_ang * 0.5 + arc_ang * ((s + 1) / n_seg)
        p0b = (arc_rad * math.sin(a0), y_bot, arc_cz - arc_rad * math.cos(a0) + 0.05)
        p1b = (arc_rad * math.sin(a1), y_bot, arc_cz - arc_rad * math.cos(a1) + 0.05)
        p0t = (arc_rad * math.sin(a0), y_top, arc_cz - arc_rad * math.cos(a0) + 0.05)
        p1t = (arc_rad * math.sin(a1), y_top, arc_cz - arc_rad * math.cos(a1) + 0.05)
        B(5).add_strut(p0b, p1b, 0.06, 6)
        B(5).add_strut(p0t, p1t, 0.06, 6)

    # 3. Twin Angled Wing LED Screens
    for side in (-1.0, 1.0):
        wx, wy, wz = side * 7.1, 3.3, -3.1
        rot_y = -side * 30.0
        B(1).add_box((wx, wy, wz), (3.4, 4.4, 0.22), rot_y_deg=rot_y)
        ry = math.radians(rot_y)
        c, sn = math.cos(ry), math.sin(ry)
        hw, hh = 1.60, 2.10
        def wf(lx, ly, lz):
            return (wx + lx * c + lz * sn, wy + ly, wz - lx * sn + lz * c)
        wn = (sn, 0.0, c)
        B(4).add_quad_ccw(wf(-hw, -hh, 0.13), wf(hw, -hh, 0.13), wf(hw, hh, 0.13), wf(-hw, hh, 0.13), wn, (0, 1), (1, 1), (1, 0), (0, 0))
        B(6 if side > 0 else 5).add_box(wf(0, hh + 0.05, 0.10), (3.42, 0.09, 0.08), rot_y_deg=rot_y)
        B(6 if side > 0 else 5).add_box(wf(0, -hh - 0.05, 0.10), (3.42, 0.09, 0.08), rot_y_deg=rot_y)

    # 4. Three Layered Sweeping Overhead Neon Halo Arches
    for arch_mat, rx, ry_h, z_pos, thick in [
        (5, 6.2, 7.6, -4.1, 0.095),
        (6, 6.8, 8.2, -3.0, 0.080),
        (7, 7.4, 8.8, -1.6, 0.070),
    ]:
        segs = 32
        for k in range(segs):
            a0 = math.pi * (k / segs)
            a1 = math.pi * ((k + 1) / segs)
            p0 = (rx * math.cos(a0), ry_h * math.sin(a0), z_pos)
            p1 = (rx * math.cos(a1), ry_h * math.sin(a1), z_pos)
            B(arch_mat).add_strut(p0, p1, thick, 8)

    # 5. Box-Truss Rigging Towers & Overhead Bridges
    def add_vertical_truss(tx, tz, height, width=0.44, bays=10):
        hw = width * 0.5
        corners = [(-hw, -hw), (hw, -hw), (hw, hw), (-hw, hw)]
        for cx, cz in corners:
            B(2).add_strut((tx + cx, 0.0, tz + cz), (tx + cx, height, tz + cz), 0.036, 6)
        bh = height / bays
        for bi in range(bays):
            y0, y1 = bi * bh, (bi + 1) * bh
            for ci in range(4):
                c0, c1 = corners[ci], corners[(ci + 1) % 4]
                B(2).add_strut((tx + c0[0], y1, tz + c0[1]), (tx + c1[0], y1, tz + c1[1]), 0.020, 5)
                if bi % 2 == 0:
                    B(2).add_strut((tx + c0[0], y0, tz + c0[1]), (tx + c1[0], y1, tz + c1[1]), 0.018, 5)
                else:
                    B(2).add_strut((tx + c1[0], y0, tz + c1[1]), (tx + c0[0], y1, tz + c0[1]), 0.018, 5)

    def add_horizontal_truss_x(x0, x1, ty, tz, width=0.42, bays=14):
        hw = width * 0.5
        corners = [(-hw, -hw), (hw, -hw), (hw, hw), (-hw, hw)]
        for cy, cz in corners:
            B(2).add_strut((x0, ty + cy, tz + cz), (x1, ty + cy, tz + cz), 0.034, 6)
        dx = (x1 - x0) / bays
        for bi in range(bays):
            xa, xb = x0 + bi * dx, x0 + (bi + 1) * dx
            for ci in range(4):
                c0, c1 = corners[ci], corners[(ci + 1) % 4]
                B(2).add_strut((xb, ty + c0[0], tz + c0[1]), (xb, ty + c1[0], tz + c1[1]), 0.018, 5)
                B(2).add_strut((xa, ty + c0[0], tz + c0[1]), (xb, ty + c1[0], tz + c1[1]), 0.016, 5)

    for tx, tz in [(-5.8, -4.4), (5.8, -4.4), (-5.8, 1.8), (5.8, 1.8)]:
        add_vertical_truss(tx, tz, 7.6)
    add_horizontal_truss_x(-6.0, 6.0, 7.3, -4.4, bays=14)
    add_horizontal_truss_x(-6.0, 6.0, 6.9, 1.8, bays=14)
    add_horizontal_truss_x(-5.8, 5.8, 7.1, -1.3, bays=12)

    # 14 Moving-head spotlight fixtures with glowing lenses
    spot_mats = [5, 6, 7, 8]
    for i, sx in enumerate(np.linspace(-4.6, 4.6, 7)):
        # Front truss lights
        B(1).add_box((float(sx), 6.52, 1.8), (0.30, 0.34, 0.30))
        B(spot_mats[i % 4]).add_cylinder_y((float(sx), 6.32, 1.8), 0.11, 0.06, segs=12, cap_top=False)
        # Rear truss lights
        B(1).add_box((float(sx), 6.92, -4.4), (0.30, 0.34, 0.30))
        B(spot_mats[(i + 2) % 4]).add_cylinder_y((float(sx), 6.72, -4.4), 0.11, 0.06, segs=12, cap_top=False)

    # Floor-edge LED par fixtures (far outside dance area)
    for sx in (-4.8, -3.5, 3.5, 4.8):
        B(1).add_box((sx, 0.10, -3.5), (0.28, 0.20, 0.24))
        B(5 if abs(sx) > 4.0 else 7).add_box((sx, 0.21, -3.45), (0.22, 0.04, 0.16))

    # Twin J-curved suspended line-array PA speakers
    for side in (-1.0, 1.0):
        px = side * 6.45
        for bi in range(6):
            by = 5.9 - bi * 0.34
            bz = 1.2 + bi * 0.05
            B(13).add_box((px, by, bz), (0.95, 0.28, 0.56), rot_y_deg=-side * 16.0)
            B(5).add_box((px, by, bz + 0.29), (0.82, 0.03, 0.02), rot_y_deg=-side * 16.0)

    # 6. Dark Concert Arena Floor, Curved Backdrop Walls & Tiered Balcony Rings
    B(9).add_quad_ccw(
        (-28.0, -1.12, 26.0), (28.0, -1.12, 26.0), (28.0, -1.12, -20.0), (-28.0, -1.12, -20.0),
        (0.0, 1.0, 0.0), (0, 0), (1, 0), (1, 1),
    )
    # Circular dark arena wall shell + 2 subtle glowing balcony light bands
    w_segs = 32
    w_rad = 22.0
    for k in range(w_segs):
        a0 = 2.0 * math.pi * (k / w_segs)
        a1 = 2.0 * math.pi * ((k + 1) / w_segs)
        x0, z0 = w_rad * math.cos(a0), w_rad * math.sin(a0)
        x1, z1 = w_rad * math.cos(a1), w_rad * math.sin(a1)
        am = 0.5 * (a0 + a1)
        nrm = (-math.cos(am), 0.0, -math.sin(am))  # inward facing!
        B(9).add_quad_ccw((x1, -1.12, z1), (x0, -1.12, z0), (x0, 11.5, z0), (x1, 11.5, z1), nrm)
        # Subtle balcony neon ribbon
        B(5 if k % 2 == 0 else 6).add_strut((x0 * 0.985, 3.2, z0 * 0.985), (x1 * 0.985, 3.2, z1 * 0.985), 0.045, 5)
        B(7 if k % 3 == 0 else 5).add_strut((x0 * 0.985, 6.4, z0 * 0.985), (x1 * 0.985, 6.4, z1 * 0.985), 0.040, 5)

    # 7. Glowing Audience Lightstick Sea (front + flanking sides!)
    rng = np.random.default_rng(712)
    stick_mats = [10, 10, 10, 10, 11, 12]  # mostly Tianyi-blue!
    # Front cheering rows (behind camera & flanking camera sightline)
    for row in range(6):
        rz = 6.2 + row * 1.45
        n_ppl = 22 + row * 3
        for pi in range(n_ppl):
            px = (pi - (n_ppl - 1) * 0.5) * 0.72 + float(rng.uniform(-0.18, 0.18))
            pz = rz + float(rng.uniform(-0.22, 0.22))
            if abs(px) < 1.8 and pz < 7.2:
                continue  # keep camera immediate lens clear
            py = -0.10 + float(rng.uniform(-0.16, 0.26)) + row * 0.08
            m = stick_mats[int(rng.integers(0, len(stick_mats)))]
            B(m).add_strut((px, py, pz), (px + float(rng.uniform(-0.08, 0.08)), py + 0.34, pz + float(rng.uniform(-0.06, 0.06))), 0.032, 5)
    # Flanking side-stage cheering crowd (clearly visible right in hero camera!)
    for side in (-1.0, 1.0):
        for row in range(4):
            rx = side * (6.8 + row * 1.15)
            for pi in range(9):
                pz = -2.8 + pi * 0.88 + float(rng.uniform(-0.18, 0.18))
                px = rx + float(rng.uniform(-0.22, 0.22))
                py = -0.05 + float(rng.uniform(-0.15, 0.28)) + row * 0.12
                m = stick_mats[int(rng.integers(0, len(stick_mats)))]
                B(m).add_strut((px, py, pz), (px + float(rng.uniform(-0.08, 0.08)), py + 0.34, pz + float(rng.uniform(-0.06, 0.06))), 0.032, 5)

    # ------------------------------------------------------------------
    # Write glTF + .bin
    # ------------------------------------------------------------------
    blob = bytearray()
    buffer_views = []
    accessors = []

    def add_acc(arr: np.ndarray, acc_type: str, comp_type: int, target: int) -> int:
        raw = np.ascontiguousarray(arr)
        while len(blob) % 4 != 0:
            blob.append(0)
        off = len(blob)
        data = raw.tobytes()
        blob.extend(data)
        bv_i = len(buffer_views)
        buffer_views.append({"buffer": 0, "byteOffset": off, "byteLength": len(data), "target": target})
        acc_i = len(accessors)
        entry = {"bufferView": bv_i, "componentType": comp_type, "count": int(raw.shape[0]), "type": acc_type}
        if acc_type == "VEC3":
            entry["min"] = [float(x) for x in raw.min(axis=0)]
            entry["max"] = [float(x) for x in raw.max(axis=0)]
        accessors.append(entry)
        return acc_i

    primitives = []
    total_tris = 0
    for mi in sorted(buckets.keys()):
        bk = buckets[mi]
        if not bk.idx:
            continue
        pos = np.array(bk.pos, dtype=np.float32)
        nrm = np.array(bk.nrm, dtype=np.float32)
        uv = np.array(bk.uv, dtype=np.float32)
        idx = np.array(bk.idx, dtype=np.uint32)
        p_acc = add_acc(pos, "VEC3", 5126, 34962)
        n_acc = add_acc(nrm, "VEC3", 5126, 34962)
        u_acc = add_acc(uv, "VEC2", 5126, 34962)
        i_acc = add_acc(idx, "SCALAR", 5125, 34963)
        primitives.append({
            "attributes": {"POSITION": p_acc, "NORMAL": n_acc, "TEXCOORD_0": u_acc},
            "indices": i_acc,
            "material": mi,
        })
        total_tris += len(idx) // 3

    images = [
        {"uri": "textures/concert_main_led.png"},
        {"uri": "textures/concert_wing_led.png"},
        {"uri": "textures/concert_floor_albedo.png"},
        {"uri": "textures/concert_floor_mr.png"},
        {"uri": "textures/concert_floor_emissive.png"},
    ]
    samplers = [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]
    textures = [{"sampler": 0, "source": i} for i in range(len(images))]

    materials = [
        # 0: Floor glossy tiles + star ring
        {
            "name": "Concert_Floor",
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 2}, "metallicRoughnessTexture": {"index": 3}, "metallicFactor": 1.0, "roughnessFactor": 1.0},
            "emissiveTexture": {"index": 4},
            "emissiveFactor": [1.6, 1.6, 1.6],
        },
        # 1: Dark brushed stage metal
        {"name": "Concert_DarkMetal", "pbrMetallicRoughness": {"baseColorFactor": [0.06, 0.07, 0.11, 1.0], "metallicFactor": 0.65, "roughnessFactor": 0.34}},
        # 2: Truss aluminum
        {"name": "Concert_Truss", "pbrMetallicRoughness": {"baseColorFactor": [0.42, 0.46, 0.54, 1.0], "metallicFactor": 0.88, "roughnessFactor": 0.28}},
        # 3: Main curved LED wall
        {
            "name": "Concert_MainLED",
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 0}, "metallicFactor": 0.0, "roughnessFactor": 0.35},
            "emissiveTexture": {"index": 0},
            "emissiveFactor": [1.25, 1.25, 1.25],
        },
        # 4: Wing LED screen
        {
            "name": "Concert_WingLED",
            "pbrMetallicRoughness": {"baseColorTexture": {"index": 1}, "metallicFactor": 0.0, "roughnessFactor": 0.35},
            "emissiveTexture": {"index": 1},
            "emissiveFactor": [1.20, 1.20, 1.20],
        },
        # 5: Neon Tianyi-Blue
        {"name": "Concert_NeonCyan", "pbrMetallicRoughness": {"baseColorFactor": [0.40, 0.82, 1.0, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [0.75, 1.85, 2.60]},
        # 6: Neon Electric Violet
        {"name": "Concert_NeonViolet", "pbrMetallicRoughness": {"baseColorFactor": [0.70, 0.40, 1.0, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [1.45, 0.70, 2.40]},
        # 7: Neon Sakura Pink
        {"name": "Concert_NeonPink", "pbrMetallicRoughness": {"baseColorFactor": [1.0, 0.45, 0.72, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [2.20, 0.75, 1.45]},
        # 8: Warm Gold Spot Lens
        {"name": "Concert_SpotGold", "pbrMetallicRoughness": {"baseColorFactor": [1.0, 0.88, 0.62, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.15}, "emissiveFactor": [2.50, 2.10, 1.25]},
        # 9: Arena Dark Enclosure
        {"name": "Concert_ArenaWall", "pbrMetallicRoughness": {"baseColorFactor": [0.025, 0.030, 0.055, 1.0], "metallicFactor": 0.15, "roughnessFactor": 0.82}},
        # 10: Audience Lightstick Cyan
        {"name": "Concert_StickCyan", "pbrMetallicRoughness": {"baseColorFactor": [0.40, 0.85, 1.0, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [0.65, 1.75, 2.50]},
        # 11: Audience Lightstick Pink
        {"name": "Concert_StickPink", "pbrMetallicRoughness": {"baseColorFactor": [1.0, 0.50, 0.78, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [2.10, 0.80, 1.50]},
        # 12: Audience Lightstick Gold-White
        {"name": "Concert_StickGold", "pbrMetallicRoughness": {"baseColorFactor": [1.0, 0.94, 0.74, 1.0], "metallicFactor": 0.0, "roughnessFactor": 0.2}, "emissiveFactor": [2.10, 1.90, 1.20]},
        # 13: Speaker Grill Dark
        {"name": "Concert_Speaker", "pbrMetallicRoughness": {"baseColorFactor": [0.04, 0.04, 0.055, 1.0], "metallicFactor": 0.45, "roughnessFactor": 0.62}},
    ]

    gltf = {
        "asset": {"version": "2.0", "generator": "UnicornEngine Concert Stage Generator"},
        "scene": 0,
        "scenes": [{"name": "LuoTianyiConcertArena", "nodes": [0]}],
        "nodes": [{"name": "LuoTianyiConcertStage_Root", "mesh": 0}],
        "meshes": [{"name": "ConcertStageMesh", "primitives": primitives}],
        "materials": materials,
        "textures": textures,
        "images": images,
        "samplers": samplers,
        "bufferViews": buffer_views,
        "accessors": accessors,
        "buffers": [{"uri": "LuoTianyiConcertStage.bin", "byteLength": len(blob)}],
    }

    with open(OUT_BIN, "wb") as f:
        f.write(blob)
    with open(OUT_GLTF, "w", encoding="utf-8") as f:
        json.dump(gltf, f, ensure_ascii=False, indent=2)
    print(f"[stage] Saved {OUT_GLTF} ({total_tris:,} tris, {len(primitives)} mats, bin={len(blob):,} bytes)")


if __name__ == "__main__":
    build_concert_stage()
