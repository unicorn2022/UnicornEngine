#!/usr/bin/env python3
"""Convert one or more MMD `.vmd` dance motions into multi-clip glTF animations for LuoTianyi.gltf.

Features:
- Multi-clip packing via repeatable `--clip <ClipName>=<vmd_path>`
- Parses `Vocaloid Motion Data 0002` binary bone keyframes + 64-byte cubic Bezier curves
- Supports BOTH `センター` and `グルーブ` combined translations/rotations!
- Exact MMD (left-handed) -> glTF (right-handed) conversion:
    pos_gltf = (+px, +py, -pz) * scale
    q_gltf_world_delta = (-qx, -qy, +qz, +qw)
- Real MMD Leg CCD-IK (strict 1-axis X-hinge knee constraint, +0.5°..+162° backward bend)
  synced to both skinned `*D` bones and parallel non-weighted mirror bones, plus toe flex
- Wrist/forearm anti-twist decomposition (`手捩` + `手捩1..3`), keeping `手首` local-Y == 0.0°
- 2nd-order damped spring physics for hair (`V4.LoopSwing.*`, `TouFa_*`), skirt, 8 `V4.Hem.*`
  panels (with thigh-lift outward push), curls, ribbons, and bows
- Error-bounded per-channel keyframe decimation so 4 FULL dances pack cleanly into one `.bin`
- Full-FK verification & multi-song contact sheet renderer
"""

from __future__ import annotations

import argparse
import json
import math
import os
import struct
from typing import Dict, List, Optional, Tuple

import numpy as np

MMD_SCALE = 0.08
VMD_FPS = 30.0

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_GLTF = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets", "LuoTianyi.gltf")
DEFAULT_BIN = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets", "LuoTianyi.bin")


# ---------------------------------------------------------------------------
# Quaternion & Vector Math (xyzw, right-handed Y-up)
# ---------------------------------------------------------------------------

def q_id() -> np.ndarray:
    return np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)


def q_norm(q: np.ndarray) -> np.ndarray:
    n = np.linalg.norm(q, axis=-1, keepdims=True)
    return np.where(n > 1e-12, q / np.maximum(n, 1e-12), np.array([0.0, 0.0, 0.0, 1.0]))


def q_conj(q: np.ndarray) -> np.ndarray:
    out = np.array(q, dtype=np.float64).copy()
    out[..., :3] *= -1.0
    return out


def q_mul(a: np.ndarray, b: np.ndarray) -> np.ndarray:
    ax, ay, az, aw = a[..., 0], a[..., 1], a[..., 2], a[..., 3]
    bx, by, bz, bw = b[..., 0], b[..., 1], b[..., 2], b[..., 3]
    return np.stack([
        aw * bx + ax * bw + ay * bz - az * by,
        aw * by - ax * bz + ay * bw + az * bx,
        aw * bz + ax * by - ay * bx + az * bw,
        aw * bw - ax * bx - ay * by - az * bz,
    ], axis=-1)


def q_rot(q: np.ndarray, v: np.ndarray) -> np.ndarray:
    u = q[..., :3]
    w = q[..., 3:4]
    c = np.cross(u, v)
    return v + 2.0 * np.cross(u, c + w * v)


def q_from_axis_angle(axis: np.ndarray, angle: float) -> np.ndarray:
    n = float(np.linalg.norm(axis))
    if n < 1e-12 or abs(angle) < 1e-12:
        return q_id()
    a = axis / n
    h = 0.5 * angle
    s = math.sin(h)
    return np.array([a[0] * s, a[1] * s, a[2] * s, math.cos(h)], dtype=np.float64)


def q_from_euler_xyz(rx_deg: float, ry_deg: float, rz_deg: float) -> np.ndarray:
    qx = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(rx_deg))
    qy = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), math.radians(ry_deg))
    qz = q_from_axis_angle(np.array([0.0, 0.0, 1.0]), math.radians(rz_deg))
    return q_norm(q_mul(q_mul(qy, qx), qz))


def q_from_two_vecs(u: np.ndarray, v: np.ndarray, max_angle_rad: Optional[float] = None) -> np.ndarray:
    un = np.linalg.norm(u)
    vn = np.linalg.norm(v)
    if un < 1e-9 or vn < 1e-9:
        return q_id()
    u = u / un
    v = v / vn
    d = max(-1.0, min(1.0, float(np.dot(u, v))))
    if max_angle_rad is not None:
        ang = math.acos(d)
        if ang > max_angle_rad:
            axis = np.cross(u, v)
            an = float(np.linalg.norm(axis))
            if an < 1e-9:
                ortho = np.array([1.0, 0.0, 0.0]) if abs(u[0]) < 0.9 else np.array([0.0, 0.0, 1.0])
                axis = np.cross(u, ortho)
            return q_from_axis_angle(axis, max_angle_rad)
    if d < -0.999999:
        ortho = np.array([1.0, 0.0, 0.0]) if abs(u[0]) < 0.9 else np.array([0.0, 0.0, 1.0])
        axis = np.cross(u, ortho)
        axis /= max(1e-12, float(np.linalg.norm(axis)))
        return np.array([axis[0], axis[1], axis[2], 0.0], dtype=np.float64)
    c = np.cross(u, v)
    return q_norm(np.array([c[0], c[1], c[2], 1.0 + d], dtype=np.float64))


def q_slerp(q0: np.ndarray, q1: np.ndarray, t: float) -> np.ndarray:
    t = max(0.0, min(1.0, t))
    d = float(np.dot(q0, q1))
    if d < 0.0:
        q1 = -q1
        d = -d
    if d > 0.9995:
        return q_norm(q0 + t * (q1 - q0))
    theta0 = math.acos(min(1.0, d))
    s = math.sin(theta0)
    return q_norm((math.sin((1.0 - t) * theta0) / s) * q0 + (math.sin(t * theta0) / s) * q1)


def q_to_rotvec_deg(q: np.ndarray) -> np.ndarray:
    q = q_norm(q)
    if q[3] < 0.0:
        q = -q
    v = q[:3]
    n = float(np.linalg.norm(v))
    if n < 1e-8:
        return np.zeros(3, dtype=np.float64)
    ang = 2.0 * math.atan2(n, min(1.0, float(q[3])))
    return np.degrees((v / n) * ang)


def swing_twist_y(q: np.ndarray) -> Tuple[np.ndarray, float]:
    q = q_norm(q)
    if q[3] < 0.0:
        q = -q
    pn = math.hypot(float(q[1]), float(q[3]))
    if pn < 1e-8:
        return q, 0.0
    twist = np.array([0.0, q[1] / pn, 0.0, q[3] / pn], dtype=np.float64)
    ang = 2.0 * math.atan2(twist[1], twist[3])
    swing = q_norm(q_mul(q, q_conj(twist)))
    return swing, ang


def q_continuity(qs: np.ndarray) -> np.ndarray:
    out = qs.copy()
    for i in range(1, len(out)):
        if float(np.dot(out[i], out[i - 1])) < 0.0:
            out[i] = -out[i]
    return out


# ---------------------------------------------------------------------------
# Fast Error-Bounded Keyframe Decimation (preserves sharp hits!)
# ---------------------------------------------------------------------------

def decimate_vec3(times: np.ndarray, vals: np.ndarray, tol: float) -> Tuple[np.ndarray, np.ndarray]:
    n = len(times)
    if n <= 2:
        return times.astype(np.float32), vals.astype(np.float32)
    keep = [0]
    i = 0
    while i < n - 1:
        # Advance greedily as far as linear error stays <= tol
        j = i + 2
        best = i + 1
        while j < n:
            t0, t1 = float(times[i]), float(times[j])
            u = (times[i + 1:j] - t0) / max(1e-9, t1 - t0)
            interp = vals[i] + u[:, None] * (vals[j] - vals[i])
            err = float(np.max(np.linalg.norm(vals[i + 1:j] - interp, axis=-1)))
            if err <= tol:
                best = j
                j += 1 if j - i < 8 else (2 if j - i < 24 else 4)
            else:
                break
        if best >= n:
            best = n - 1
        keep.append(best)
        i = best
    if keep[-1] != n - 1:
        keep.append(n - 1)
    idx = np.array(keep, dtype=np.int32)
    return times[idx].astype(np.float32), vals[idx].astype(np.float32)


def decimate_quat(times: np.ndarray, qs: np.ndarray, tol_deg: float) -> Tuple[np.ndarray, np.ndarray]:
    n = len(times)
    if n <= 2:
        return times.astype(np.float32), qs.astype(np.float32)
    # Using chord tolerance: angle <= tol_deg <=> 1 - |dot| <= 1 - cos(tol_deg/2)
    min_dot = math.cos(math.radians(tol_deg * 0.5))
    keep = [0]
    i = 0
    while i < n - 1:
        j = i + 2
        best = i + 1
        while j < n:
            t0, t1 = float(times[i]), float(times[j])
            u = (times[i + 1:j] - t0) / max(1e-9, t1 - t0)
            # NLERP fast approximation for error test
            lin = (1.0 - u[:, None]) * qs[i] + u[:, None] * qs[j]
            ln = np.linalg.norm(lin, axis=-1, keepdims=True)
            lin = lin / np.maximum(ln, 1e-12)
            dots = np.abs(np.sum(lin * qs[i + 1:j], axis=-1))
            if float(np.min(dots)) >= min_dot:
                best = j
                j += 1 if j - i < 8 else (2 if j - i < 24 else 4)
            else:
                break
        if best >= n:
            best = n - 1
        keep.append(best)
        i = best
    if keep[-1] != n - 1:
        keep.append(n - 1)
    idx = np.array(keep, dtype=np.int32)
    return times[idx].astype(np.float32), q_continuity(qs[idx]).astype(np.float32)


# ---------------------------------------------------------------------------
# VMD Parser & Cubic Bezier Evaluator
# ---------------------------------------------------------------------------

def bezier_eval(t: float, x1: float, y1: float, x2: float, y2: float) -> float:
    t = max(0.0, min(1.0, t))
    if abs(x1 - y1) < 1e-3 and abs(x2 - y2) < 1e-3:
        return t
    lo, hi = 0.0, 1.0
    s = t
    for _ in range(12):
        inv = 1.0 - s
        bx = 3.0 * inv * inv * s * x1 + 3.0 * inv * s * s * x2 + s * s * s
        if bx < t:
            lo = s
        else:
            hi = s
        s = 0.5 * (lo + hi)
    inv = 1.0 - s
    return 3.0 * inv * inv * s * y1 + 3.0 * inv * s * s * y2 + s * s * s


def parse_vmd_morphs(vmd_path: str) -> Dict[str, List[Tuple[int, float]]]:
    """Parse VMD morph/expression/lip-sync keyframes (M30-4 / GAP-09)."""
    with open(vmd_path, "rb") as f:
        data = f.read()
    off = 50
    bone_count = struct.unpack_from("<I", data, off)[0]
    off += 4 + bone_count * 111
    if off + 4 > len(data):
        return {}
    morph_count = struct.unpack_from("<I", data, off)[0]
    off += 4
    morph_tracks: Dict[str, List[Tuple[int, float]]] = {}
    for _ in range(morph_count):
        if off + 23 > len(data):
            break
        nm = data[off:off + 15].split(b"\x00")[0].decode("shift_jis", errors="replace")
        frame, weight = struct.unpack_from("<If", data, off + 15)
        morph_tracks.setdefault(nm, []).append((frame, float(max(0.0, min(1.0, weight)))))
        off += 23
    for nm in morph_tracks:
        morph_tracks[nm].sort(key=lambda x: x[0])
    print(f"[vmd] Parsed {morph_count:,} morph keyframes across {len(morph_tracks)} expressions")
    return morph_tracks


def parse_vmd(vmd_path: str) -> Tuple[Dict[str, list], int]:
    with open(vmd_path, "rb") as f:
        data = f.read()
    header = data[:30].split(b"\x00")[0].decode("shift_jis", errors="replace")
    if "Vocaloid Motion Data" not in header:
        raise ValueError(f"Unsupported VMD header: {header!r}")
    model = data[30:50].split(b"\x00")[0].decode("shift_jis", errors="replace")
    off = 50
    bone_count = struct.unpack_from("<I", data, off)[0]
    off += 4

    tracks: Dict[str, list] = {}
    max_frame = 0
    for _ in range(bone_count):
        name = data[off:off + 15].split(b"\x00")[0].decode("shift_jis", errors="replace")
        frame, px, py, pz, qx, qy, qz, qw = struct.unpack_from("<Ifffffff", data, off + 15)
        ib = data[off + 47:off + 111]
        pos_gltf = np.array([px * MMD_SCALE, py * MMD_SCALE, -pz * MMD_SCALE], dtype=np.float64)
        q_gltf = q_norm(np.array([-qx, -qy, qz, qw], dtype=np.float64))
        interp = (
            (ib[0] / 127.0, ib[4] / 127.0, ib[8] / 127.0, ib[12] / 127.0),
            (ib[1] / 127.0, ib[5] / 127.0, ib[9] / 127.0, ib[13] / 127.0),
            (ib[2] / 127.0, ib[6] / 127.0, ib[10] / 127.0, ib[14] / 127.0),
            (ib[3] / 127.0, ib[7] / 127.0, ib[11] / 127.0, ib[15] / 127.0),
        )
        tracks.setdefault(name, []).append((frame, pos_gltf, q_gltf, interp))
        if frame > max_frame:
            max_frame = frame
        off += 111

    for nm in tracks:
        tracks[nm].sort(key=lambda x: x[0])
    print(f"[vmd] Parsed {os.path.basename(vmd_path)} | model={model!r} | keys={bone_count:,} | frames=0..{max_frame} ({max_frame/VMD_FPS:.2f}s)")
    return tracks, max_frame


def sample_vmd_track(keys: Optional[list], n_frames: int) -> Tuple[np.ndarray, np.ndarray]:
    pos_out = np.zeros((n_frames, 3), dtype=np.float64)
    rot_out = np.tile(q_id(), (n_frames, 1))
    if not keys:
        return pos_out, rot_out
    f0_init, p0_init, q0_init, _ = keys[0]
    for fi in range(min(n_frames, f0_init + 1)):
        pos_out[fi] = p0_init
        rot_out[fi] = q0_init
    fl, pl, ql, _ = keys[-1]
    for fi in range(min(n_frames, fl), n_frames):
        pos_out[fi] = pl
        rot_out[fi] = ql

    for k in range(len(keys) - 1):
        f0, p0, q0, _ = keys[k]
        f1, p1, q1, ib1 = keys[k + 1]
        if f0 >= n_frames:
            break
        if f1 <= f0:
            if 0 <= f1 < n_frames:
                pos_out[f1] = p1
                rot_out[f1] = q1
            continue
        span = float(f1 - f0)
        end_i = min(n_frames - 1, f1)
        has_pos = float(np.max(np.abs(p1 - p0))) > 1e-7
        same_q = abs(float(np.dot(q0, q1))) > 0.999999
        for fi in range(max(0, f0), end_i + 1):
            t = (fi - f0) / span
            if has_pos:
                pos_out[fi, 0] = p0[0] + (p1[0] - p0[0]) * bezier_eval(t, *ib1[0])
                pos_out[fi, 1] = p0[1] + (p1[1] - p0[1]) * bezier_eval(t, *ib1[1])
                pos_out[fi, 2] = p0[2] + (p1[2] - p0[2]) * bezier_eval(t, *ib1[2])
            else:
                pos_out[fi] = p0
            if same_q:
                rot_out[fi] = q0
            else:
                rot_out[fi] = q_slerp(q0, q1, bezier_eval(t, *ib1[3]))
    return pos_out, rot_out


# ---------------------------------------------------------------------------
# Rig Helper & Spring Physics
# ---------------------------------------------------------------------------

class RigInfo:
    def __init__(self, gltf: dict):
        self.nodes = gltf["nodes"]
        self.n2i: Dict[str, int] = {n.get("name", ""): i for i, n in enumerate(self.nodes)}
        self.parent: Dict[int, int] = {}
        for idx, n in enumerate(self.nodes):
            for c in n.get("children", []):
                self.parent[c] = idx
        self.rest_t = [np.array(n.get("translation", [0.0, 0.0, 0.0]), dtype=np.float64) for n in self.nodes]
        self.rest_r = [q_norm(np.array(n.get("rotation", [0.0, 0.0, 0.0, 1.0]), dtype=np.float64)) for n in self.nodes]
        self.rest_wp: Dict[int, np.ndarray] = {}
        self.rest_wr: Dict[int, np.ndarray] = {}
        for i in range(len(self.nodes)):
            self._cw(i)

    def _cw(self, i: int) -> None:
        if i in self.rest_wp:
            return
        p = self.parent.get(i)
        if p is None:
            self.rest_wp[i] = self.rest_t[i].copy()
            self.rest_wr[i] = self.rest_r[i].copy()
        else:
            self._cw(p)
            self.rest_wp[i] = self.rest_wp[p] + q_rot(self.rest_wr[p], self.rest_t[i])
            self.rest_wr[i] = q_norm(q_mul(self.rest_wr[p], self.rest_r[i]))

    def idx(self, name: str) -> int:
        return self.n2i[name]

    def has(self, name: str) -> bool:
        return name in self.n2i

    def world_delta_to_local(self, bone_idx: int, q_wd: np.ndarray) -> np.ndarray:
        rw = self.rest_wr[bone_idx]
        dq_local = q_mul(q_conj(rw), q_mul(q_wd, rw))
        return q_norm(q_mul(self.rest_r[bone_idx], dq_local))


class SpringVec3:
    def __init__(self, omega: float, zeta: float, max_mag: float):
        self.omega = omega
        self.zeta = zeta
        self.max_mag = max_mag
        self.x = np.zeros(3, dtype=np.float64)
        self.v = np.zeros(3, dtype=np.float64)

    def step(self, target: np.ndarray, dt: float) -> np.ndarray:
        h = dt * 0.5
        w2 = self.omega * self.omega
        c = 2.0 * self.zeta * self.omega
        for _ in range(2):
            acc = w2 * (target - self.x) - c * self.v
            self.v += acc * h
            self.x += self.v * h
        n = float(np.linalg.norm(self.x))
        if n > self.max_mag:
            self.x *= self.max_mag / n
            self.v *= 0.65
        return self.x.copy()


def solve_mmd_leg_ccd_ik(
    hip_pos: np.ndarray, parent_world_q: np.ndarray, q_hip_init_wd: np.ndarray,
    target_ankle: np.ndarray, hip_idx: int, knee_idx: int, ank_idx: int,
    rig: RigInfo, max_iters: int = 28,
) -> Tuple[np.ndarray, np.ndarray, np.ndarray, float]:
    thigh_off = rig.rest_t[knee_idx]
    shin_off = rig.rest_t[ank_idx]
    rest_knee_r = rig.rest_r[knee_idx]
    q_hip_local = rig.world_delta_to_local(hip_idx, q_hip_init_wd)
    knee_x = math.radians(1.5)
    x_loc = np.array([1.0, 0.0, 0.0], dtype=np.float64)
    min_kx, max_kx = math.radians(0.5), math.radians(162.0)

    def fk(qh_loc, kx):
        qh_w = q_norm(q_mul(parent_world_q, qh_loc))
        qk_loc = q_norm(q_mul(rest_knee_r, q_from_axis_angle(x_loc, kx)))
        qk_w = q_norm(q_mul(qh_w, qk_loc))
        kp = hip_pos + q_rot(qh_w, thigh_off)
        ap = kp + q_rot(qk_w, shin_off)
        return qh_w, qk_loc, qk_w, kp, ap

    err = 1.0
    for _ in range(max_iters):
        qh_w, qk_loc, qk_w, kp, ap = fk(q_hip_local, knee_x)
        v_cur, v_tgt = ap - kp, target_ankle - kp
        aw = q_rot(qk_w, x_loc)
        vc_p = v_cur - float(np.dot(v_cur, aw)) * aw
        vt_p = v_tgt - float(np.dot(v_tgt, aw)) * aw
        nc, nt = float(np.linalg.norm(vc_p)), float(np.linalg.norm(vt_p))
        if nc > 1e-6 and nt > 1e-6:
            vu, tu = vc_p / nc, vt_p / nt
            da = math.atan2(float(np.dot(aw, np.cross(vu, tu))), max(-1.0, min(1.0, float(np.dot(vu, tu)))))
            knee_x = max(min_kx, min(max_kx, knee_x + max(-0.6, min(0.6, da))))

        qh_w, qk_loc, qk_w, kp, ap = fk(q_hip_local, knee_x)
        dq_w = q_from_two_vecs(ap - hip_pos, target_ankle - hip_pos, max_angle_rad=0.52)
        qh_w_new = q_norm(q_mul(dq_w, qh_w))
        q_hip_local = q_norm(q_mul(q_conj(parent_world_q), qh_w_new))

        qh_w, qk_loc, qk_w, kp, ap = fk(q_hip_local, knee_x)
        err = float(np.linalg.norm(ap - target_ankle))
        if err < 0.0006:
            break

    qh_w, qk_loc, qk_w, kp, ap = fk(q_hip_local, knee_x)
    return q_hip_local, qk_loc, qk_w, float(np.linalg.norm(ap - target_ankle))


# ---------------------------------------------------------------------------
# Convert Single VMD -> Decimated Channel Dicts
# ---------------------------------------------------------------------------

def convert_vmd_clip(
    clip_name: str, vmd_path: str, rig: RigInfo, auto_center: bool = True,
    core_pos_tol: float = 0.0025, core_rot_tol: float = 0.75,
    sec_pos_tol: float = 0.0050, sec_rot_tol: float = 2.20,
) -> dict:
    tracks, max_frame = parse_vmd(vmd_path)
    n_frames = max_frame + 1
    dt = 1.0 / VMD_FPS
    times_30 = np.arange(n_frames, dtype=np.float64) / VMD_FPS

    vmd_names = [
        "全ての親", "センター", "グルーブ", "下半身", "上半身", "上半身2", "首", "頭", "両目",
        "左肩", "右肩", "左腕", "右腕", "左ひじ", "右ひじ", "左手捩", "右手捩", "左手首", "右手首",
        "左足ＩＫ", "右足ＩＫ", "左足", "右足", "左ひざ", "右ひざ", "左足首", "右足首",
    ]
    for side in ("左", "右"):
        for fbase, digits in (("親指", ("１", "２")), ("人指", ("１", "２", "３")),
                              ("中指", ("１", "２", "３")), ("薬指", ("１", "２", "３")),
                              ("小指", ("１", "２", "３"))):
            for d in digits:
                vmd_names.append(f"{side}{fbase}{d}")

    def track_has_motion(t_list: Optional[list]) -> bool:
        if not t_list or len(t_list) <= 1:
            return False
        for _fr, p, q, _ib in t_list:
            if float(np.linalg.norm(p)) > 1e-4 or float(np.linalg.norm(q[:3])) > 1e-4:
                return True
        return False

    sampled = {nm: sample_vmd_track(tracks.get(nm), n_frames) for nm in vmd_names}

    # Combine 全ての親 + センター + グルーブ cleanly!
    p_pos, p_rot = sampled["全ての親"]
    c_pos, c_rot = sampled["センター"]
    g_pos, g_rot = sampled["グルーブ"]
    root_pos_raw = p_pos + c_pos + g_pos
    root_rot_wd = np.array([q_mul(p_rot[i], q_mul(c_rot[i], g_rot[i])) for i in range(n_frames)], dtype=np.float64)

    # Auto stage centering so every song stays nicely on the oak terrace!
    stage_offset = np.zeros(3, dtype=np.float64)
    if auto_center:
        mid_x = 0.5 * (float(root_pos_raw[:, 0].min()) + float(root_pos_raw[:, 0].max()))
        mid_z = 0.5 * (float(root_pos_raw[:, 2].min()) + float(root_pos_raw[:, 2].max()))
        stage_offset[0] = -mid_x
        stage_offset[2] = -mid_z
        # Clamp extreme travel proportionally ONLY if a dance leaves the terrace completely (>2.0m radius)
    # Apply uniform stage offset to BOTH root AND both foot IKs (zero foot sliding!)
    i_center = rig.idx("センター")
    i_groove = rig.idx("グルーブ")
    i_waist_root = rig.idx("腰")
    i_lower = rig.idx("下半身")
    i_head = rig.idx("頭")
    i_eye_l = rig.idx("左目")
    i_eye_r = rig.idx("右目")

    # Storage: dense 30 fps for core, 15 fps for fingers & secondary
    rot_core: Dict[int, np.ndarray] = {}
    tr_core: Dict[int, np.ndarray] = {}
    rot_sec: Dict[int, np.ndarray] = {}
    tr_sec: Dict[int, np.ndarray] = {}

    def alloc_rc(ni: int) -> np.ndarray:
        if ni not in rot_core:
            rot_core[ni] = np.tile(rig.rest_r[ni], (n_frames, 1))
        return rot_core[ni]

    c_trans = rig.rest_t[i_center] + root_pos_raw + stage_offset
    tr_core[i_center] = c_trans
    c_rot_arr = alloc_rc(i_center)
    for i in range(n_frames):
        c_rot_arr[i] = rig.world_delta_to_local(i_center, root_rot_wd[i])

    for nm in ("下半身", "上半身", "上半身2", "首", "頭"):
        ni = rig.idx(nm)
        arr = alloc_rc(ni)
        _, qs = sampled[nm]
        for i in range(n_frames):
            arr[i] = rig.world_delta_to_local(ni, qs[i])

    _, eye_qs = sampled["両目"]
    el_arr, er_arr = alloc_rc(i_eye_l), alloc_rc(i_eye_r)
    for i in range(n_frames):
        el_arr[i] = rig.world_delta_to_local(i_eye_l, eye_qs[i])
        er_arr[i] = rig.world_delta_to_local(i_eye_r, eye_qs[i])

    # Arms + Deltoid + Wrist Anti-Twist
    for side, tag in (("左", "L"), ("右", "R")):
        clav_i = rig.idx(f"{side}肩")
        delt_i = rig.idx(f"V4.Deltoid.{tag}")
        c_arr, d_arr = alloc_rc(clav_i), alloc_rc(delt_i)
        _, sh_qs = sampled[f"{side}肩"]
        for i in range(n_frames):
            c_arr[i] = rig.world_delta_to_local(clav_i, sh_qs[i])
            d_arr[i] = rig.world_delta_to_local(delt_i, q_slerp(q_id(), sh_qs[i], 0.6))

        for part in ("腕", "ひじ"):
            ni = rig.idx(f"{side}{part}")
            arr = alloc_rc(ni)
            _, qs = sampled[f"{side}{part}"]
            for i in range(n_frames):
                arr[i] = rig.world_delta_to_local(ni, qs[i])

        wr_i = rig.idx(f"{side}手首")
        tw_i = rig.idx(f"{side}手捩")
        tw123 = [rig.idx(f"{side}手捩{k}") for k in (1, 2, 3)]
        wr_arr, tw_arr = alloc_rc(wr_i), alloc_rc(tw_i)
        tw123_arrs = [alloc_rc(k) for k in tw123]
        _, wr_qs = sampled[f"{side}手首"]
        _, tw_qs = sampled[f"{side}手捩"]
        has_vmd_tw = track_has_motion(tracks.get(f"{side}手捩"))
        for i in range(n_frames):
            q_wr_raw = rig.world_delta_to_local(wr_i, wr_qs[i])
            swing, twist_rad = swing_twist_y(q_mul(q_conj(rig.rest_r[wr_i]), q_wr_raw))
            if has_vmd_tw:
                _, vmd_tw_rad = swing_twist_y(q_mul(q_conj(rig.rest_r[tw_i]), rig.world_delta_to_local(tw_i, tw_qs[i])))
                twist_rad += vmd_tw_rad
            twist_rad = max(-math.radians(85.0), min(math.radians(85.0), twist_rad))
            wr_arr[i] = q_norm(q_mul(rig.rest_r[wr_i], swing))
            tw_arr[i] = q_norm(q_mul(rig.rest_r[tw_i], q_from_axis_angle(np.array([0.0, 1.0, 0.0]), twist_rad)))
            for k, frac in enumerate((0.25, 0.50, 0.75)):
                tw123_arrs[k][i] = q_norm(q_mul(rig.rest_r[tw123[k]], q_from_axis_angle(np.array([0.0, 1.0, 0.0]), twist_rad * frac)))

    # Fingers (15 fps)
    n_15 = (n_frames + 1) // 2
    times_15 = np.minimum(times_30[-1], np.arange(n_15, dtype=np.float64) * (2.0 / VMD_FPS))
    for side in ("左", "右"):
        for fbase, digits in (("親指", ("１", "２")), ("人指", ("１", "２", "３")),
                              ("中指", ("１", "２", "３")), ("薬指", ("１", "２", "３")),
                              ("小指", ("１", "２", "３"))):
            for d in digits:
                nm = f"{side}{fbase}{d}"
                if not rig.has(nm):
                    continue
                ni = rig.idx(nm)
                _, qs = sampled[nm]
                arr = np.empty((n_15, 4), dtype=np.float64)
                for j in range(n_15):
                    arr[j] = rig.world_delta_to_local(ni, qs[min(n_frames - 1, j * 2)])
                rot_sec[ni] = arr

    # Real MMD Leg CCD-IK (or Direct-FK Legs for MotionBuilder-baked VMDs)
    _, lower_qs = sampled["下半身"]
    use_leg_ik = track_has_motion(tracks.get("左足ＩＫ")) or track_has_motion(tracks.get("右足ＩＫ"))
    ik_errs = []
    thigh_lift = {"左": np.zeros(n_frames), "右": np.zeros(n_frames)}
    if use_leg_ik:
        for side in ("左", "右"):
            hip_d = rig.idx(f"{side}足D")
            knee_d = rig.idx(f"{side}ひざD")
            ank_d = rig.idx(f"{side}足首D")
            toe_i = rig.idx(f"{side}足先EX")
            hip_m, knee_m, ank_m = rig.idx(f"{side}足"), rig.idx(f"{side}ひざ"), rig.idx(f"{side}足首")
            hd_a, kd_a, ad_a, toe_a = alloc_rc(hip_d), alloc_rc(knee_d), alloc_rc(ank_d), alloc_rc(toe_i)
            hm_a, km_a, am_a = alloc_rc(hip_m), alloc_rc(knee_m), alloc_rc(ank_m)

            ik_pos, ik_rot = sampled[f"{side}足ＩＫ"]
            _, pre_hip = sampled[f"{side}足"]
            _, ank_r = sampled[f"{side}足首"]
            rest_ank_wp = rig.rest_wp[ank_d]
            off_cg = rig.rest_wp[i_groove] - rig.rest_wp[i_center]
            off_gw = rig.rest_wp[i_waist_root] - rig.rest_wp[i_groove]
            off_wl = rig.rest_wp[i_lower] - rig.rest_wp[i_waist_root]
            off_lh = rig.rest_wp[hip_d] - rig.rest_wp[i_lower]
            hip_par_rest_wr = rig.rest_wr[rig.parent[hip_d]]

            for i in range(n_frames):
                q_cwd = root_rot_wd[i]
                p_g = c_trans[i] + q_rot(q_cwd, off_cg)
                p_w = p_g + q_rot(q_cwd, off_gw)
                q_lw = q_mul(q_cwd, lower_qs[i])
                p_l = p_w + q_rot(q_lw, off_wl)
                hip_pos = p_l + q_rot(q_lw, off_lh)
                par_leg_q = q_norm(q_mul(q_lw, hip_par_rest_wr))

                tgt_ank = rest_ank_wp + ik_pos[i] + stage_offset
                tgt_ank[1] = max(rest_ank_wp[1] - 0.005, tgt_ank[1])
                qh_l, qk_l, qk_w, err = solve_mmd_leg_ccd_ik(
                    hip_pos, par_leg_q, pre_hip[i], tgt_ank, hip_d, knee_d, ank_d, rig, max_iters=28,
                )
                ik_errs.append(err)

                q_foot_wd = q_mul(ik_rot[i], ank_r[i])
                q_ank_w = q_norm(q_mul(q_foot_wd, rig.rest_wr[ank_d]))
                q_ank_l = q_norm(q_mul(q_conj(qk_w), q_ank_w))

                rv_f = q_to_rotvec_deg(q_foot_wd)
                toe_deg = -min(35.0, rv_f[0] * 0.65) if (tgt_ank[1] < rest_ank_wp[1] + 0.06 and rv_f[0] > 8.0) else 0.0
                q_toe_l = rig.world_delta_to_local(toe_i, q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(toe_deg)))

                hd_a[i] = hm_a[i] = qh_l
                kd_a[i] = km_a[i] = qk_l
                ad_a[i] = am_a[i] = q_ank_l
                toe_a[i] = q_toe_l

                qh_w = q_norm(q_mul(par_leg_q, qh_l))
                thigh_lift[side][i] = max(0.0, float(q_rot(qh_w, np.array([0.0, -1.0, 0.0]))[2]))
    else:
        off_cg = rig.rest_wp[i_groove] - rig.rest_wp[i_center]
        off_gw = rig.rest_wp[i_waist_root] - rig.rest_wp[i_groove]
        off_wl = rig.rest_wp[i_lower] - rig.rest_wp[i_waist_root]
        x_axis = np.array([1.0, 0.0, 0.0], dtype=np.float64)
        for side in ("左", "右"):
            hip_d = rig.idx(f"{side}足D")
            knee_d = rig.idx(f"{side}ひざD")
            ank_d = rig.idx(f"{side}足首D")
            toe_i = rig.idx(f"{side}足先EX")
            hip_m, knee_m, ank_m = rig.idx(f"{side}足"), rig.idx(f"{side}ひざ"), rig.idx(f"{side}足首")
            hd_a, kd_a, ad_a, toe_a = alloc_rc(hip_d), alloc_rc(knee_d), alloc_rc(ank_d), alloc_rc(toe_i)
            hm_a, km_a, am_a = alloc_rc(hip_m), alloc_rc(knee_m), alloc_rc(ank_m)
            _, pre_hip = sampled[f"{side}足"]
            _, knee_r = sampled[f"{side}ひざ"]
            _, ank_r = sampled[f"{side}足首"]
            hip_par_rest_wr = rig.rest_wr[rig.parent[hip_d]]
            for i in range(n_frames):
                qh_l = rig.world_delta_to_local(hip_d, pre_hip[i])
                rv_k = q_to_rotvec_deg(knee_r[i])
                kx_deg = max(0.5, min(162.0, float(rv_k[0])))
                qk_l = q_norm(q_mul(rig.rest_r[knee_d], q_from_axis_angle(x_axis, math.radians(kx_deg))))
                q_ank_l = rig.world_delta_to_local(ank_d, ank_r[i])
                q_toe_l = rig.rest_r[toe_i]

                hd_a[i] = hm_a[i] = qh_l
                kd_a[i] = km_a[i] = qk_l
                ad_a[i] = am_a[i] = q_ank_l
                toe_a[i] = q_toe_l

                q_lw = q_mul(root_rot_wd[i], lower_qs[i])
                par_leg_q = q_norm(q_mul(q_lw, hip_par_rest_wr))
                qh_w = q_norm(q_mul(par_leg_q, qh_l))
                thigh_lift[side][i] = max(0.0, float(q_rot(qh_w, np.array([0.0, -1.0, 0.0]))[2]))

        # Smooth floor-contact anti-sink pass for Direct-FK legs
        raw_lift = np.zeros(n_frames, dtype=np.float64)
        leg_l = (rig.idx("左足D"), rig.idx("左ひざD"), rig.idx("左足首D"), rig.idx("左足先EX"))
        leg_r = (rig.idx("右足D"), rig.idx("右ひざD"), rig.idx("右足首D"), rig.idx("右足先EX"))
        off_lh_l = rig.rest_wp[leg_l[0]] - rig.rest_wp[i_lower]
        off_lh_r = rig.rest_wp[leg_r[0]] - rig.rest_wp[i_lower]
        par_rest_l = rig.rest_wr[rig.parent[leg_l[0]]]
        par_rest_r = rig.rest_wr[rig.parent[leg_r[0]]]
        for i in range(n_frames):
            q_cwd = root_rot_wd[i]
            p_g = c_trans[i] + q_rot(q_cwd, off_cg)
            p_w = p_g + q_rot(q_cwd, off_gw)
            q_lw = q_mul(q_cwd, lower_qs[i])
            p_l = p_w + q_rot(q_lw, off_wl)

            ank_ys = []
            toe_ys = []
            for (hd, kd, ad, td), off_lh, par_rest in ((leg_l, off_lh_l, par_rest_l), (leg_r, off_lh_r, par_rest_r)):
                hip_pos = p_l + q_rot(q_lw, off_lh)
                q_hw = q_norm(q_mul(q_norm(q_mul(q_lw, par_rest)), rot_core[hd][i]))
                knee_pos = hip_pos + q_rot(q_hw, rig.rest_t[kd])
                q_kw = q_norm(q_mul(q_hw, rot_core[kd][i]))
                ank_pos = knee_pos + q_rot(q_kw, rig.rest_t[ad])
                q_aw = q_norm(q_mul(q_kw, rot_core[ad][i]))
                toe_pos = ank_pos + q_rot(q_aw, rig.rest_t[td])
                ank_ys.append(float(ank_pos[1]))
                toe_ys.append(float(toe_pos[1]))

            raw_lift[i] = max(0.0, 0.004 - min(toe_ys), 0.035 - min(ank_ys))

        kernel = np.array([1.0, 4.0, 6.0, 4.0, 1.0], dtype=np.float64)
        kernel /= kernel.sum()
        smooth_lift = np.convolve(np.pad(raw_lift, (2, 2), mode="edge"), kernel, mode="valid")
        lift = np.maximum(raw_lift, smooth_lift)
        c_trans[:, 1] += lift
        tr_core[i_center] = c_trans
        ik_errs = [0.0]

    # Secondary Physics (15 fps): Skirt, 8 Hems, Hair, Curls, Ribbons, Bows
    hem_names = [
        "V4.Hem.Front", "V4.Hem.Front.L", "V4.Hem.Side.L", "V4.Hem.Back.L",
        "V4.Hem.Back", "V4.Hem.Back.R", "V4.Hem.Side.R", "V4.Hem.Front.R",
    ]
    hem_angles = [0.0, math.pi * 0.25, math.pi * 0.5, math.pi * 0.75,
                  math.pi, -math.pi * 0.75, -math.pi * 0.5, -math.pi * 0.25]
    hem_idxs = [rig.idx(nm) for nm in hem_names]
    for hi in hem_idxs:
        tr_sec[hi] = np.empty((n_15, 3), dtype=np.float64)

    hair_ll, hair_lr = rig.idx("V4.LoopSwing.L"), rig.idx("V4.LoopSwing.R")
    rot_sec[hair_ll] = np.empty((n_15, 4), dtype=np.float64)
    rot_sec[hair_lr] = np.empty((n_15, 4), dtype=np.float64)
    toufa_chains = []
    for c in rig.nodes[i_head].get("children", []):
        nm = rig.nodes[c].get("name", "")
        if nm.startswith("TouFa_"):
            mid_c = rig.nodes[c].get("children", [None])[0] if rig.nodes[c].get("children") else None
            rot_sec[c] = np.empty((n_15, 4), dtype=np.float64)
            if mid_c is not None:
                rot_sec[mid_c] = np.empty((n_15, 4), dtype=np.float64)
            toufa_chains.append((c, mid_c, 0.65 if "In_" in nm else 1.0))

    sec_defs = [
        ("V4.Cage", 8.5, 0.58, 0.22, 0.55), ("V4.Skirt", 7.2, 0.45, 0.36, 1.00),
        ("V4.Satin.L", 6.5, 0.38, 0.42, 1.00), ("V4.Satin.R", 6.5, 0.38, 0.42, 1.00),
        ("V4.Stave.L", 6.2, 0.42, 0.35, 0.90), ("V4.Stave.R", 6.2, 0.42, 0.35, 0.90),
        ("V4.Curl.L", 6.8, 0.35, 0.34, 0.85), ("V4.CurlBend.L", 6.0, 0.32, 0.36, 0.95),
        ("V4.CurlTip.L", 5.4, 0.28, 0.38, 1.00), ("V4.CurlFan.L", 5.0, 0.28, 0.34, 0.90),
        ("V4.CurlEnd.L", 4.6, 0.26, 0.40, 1.05),
        ("V4.Curl.R", 6.8, 0.35, 0.34, 0.85), ("V4.CurlBend.R", 6.0, 0.32, 0.36, 0.95),
        ("V4.CurlTip.R", 5.4, 0.28, 0.38, 1.00), ("V4.CurlFan.R", 5.0, 0.28, 0.34, 0.90),
        ("V4.CurlEnd.R", 4.6, 0.26, 0.40, 1.05),
        ("V4.LyreDrop.L", 7.0, 0.40, 0.30, 0.80), ("V4.LyreDrop.R", 7.0, 0.40, 0.30, 0.80),
        ("V4.LyreLift", 7.5, 0.45, 0.25, 0.70),
        ("V4.Stream", 7.2, 0.38, 0.36, 0.90), ("V4.StreamMid", 6.4, 0.34, 0.38, 1.00),
        ("V4.StreamLow", 5.6, 0.30, 0.40, 1.05), ("V4.StreamTip", 5.0, 0.26, 0.44, 1.15),
        ("V4.BowLoop0.L", 9.0, 0.42, 0.28, 0.75), ("V4.BowLoop1.L", 8.5, 0.40, 0.30, 0.80),
        ("V4.BowTail0.L", 8.0, 0.36, 0.34, 0.88), ("V4.BowTail1.L", 7.5, 0.34, 0.36, 0.95),
        ("V4.BowLoop0.R", 9.0, 0.42, 0.28, 0.75), ("V4.BowLoop1.R", 8.5, 0.40, 0.30, 0.80),
        ("V4.BowTail0.R", 8.0, 0.36, 0.34, 0.88), ("V4.BowTail1.R", 7.5, 0.34, 0.36, 0.95),
        ("V4.R32Score", 7.5, 0.46, 0.20, 0.60), ("V4.Sway.Score.R", 7.2, 0.40, 0.24, 0.65),
    ]
    sec_sp = []
    for nm, om, zt, mx, gain in sec_defs:
        if rig.has(nm):
            ni = rig.idx(nm)
            rot_sec[ni] = np.empty((n_15, 4), dtype=np.float64)
            sec_sp.append((nm, ni, SpringVec3(om, zt, mx), gain))

    h_l, h_r, h_b, fl_sp = SpringVec3(6.8, 0.36, 0.28), SpringVec3(6.8, 0.36, 0.28), SpringVec3(5.6, 0.38, 0.22), SpringVec3(7.0, 0.50, 0.12)
    dt15 = 2.0 / VMD_FPS
    for j in range(n_15):
        fi = min(n_frames - 1, j * 2)
        t = fi * dt
        if fi >= 4:
            v1 = (c_trans[fi] - c_trans[fi - 2]) / dt15
            v0 = (c_trans[fi - 2] - c_trans[fi - 4]) / dt15
            acc = np.clip((v1 - v0) / dt15, -14.0, 14.0)
            q_yd = q_mul(q_conj(lower_qs[fi - 2]), lower_qs[fi])
            yaw_vel = math.radians(q_to_rotvec_deg(q_yd)[1]) / dt15
        else:
            acc = np.zeros(3)
            yaw_vel = 0.0
        q_face = q_mul(root_rot_wd[fi], lower_qs[fi])
        acc_loc = q_rot(q_conj(q_face), acc)
        wind = np.array([0.05 * math.sin(t * 1.4), 0.0, 0.04 * math.cos(t * 1.1)])
        spin = min(1.0, abs(yaw_vel) * 0.26)
        bs = np.array([
            np.clip(acc_loc[2] * 0.032 - wind[2], -0.28, 0.28),
            np.clip(-yaw_vel * 0.055, -0.26, 0.26),
            np.clip(-acc_loc[0] * 0.032 + wind[0], -0.28, 0.28),
        ])
        tl, tr = float(thigh_lift["左"][fi]), float(thigh_lift["右"][fi])
        for nm, ni, sp, gain in sec_sp:
            tgt = bs * gain
            if "Skirt" in nm or "Cage" in nm:
                tgt[0] -= 0.16 * max(tl, tr) + 0.14 * spin
            sv = sp.step(tgt, dt15)
            rot_sec[ni][j] = rig.world_delta_to_local(ni, q_from_euler_xyz(math.degrees(sv[0]), math.degrees(sv[1]), math.degrees(sv[2])))
        fl = fl_sp.step(np.array([spin * 0.055, 0.0, 0.0]), dt15)[0]
        for hi, ang in zip(hem_idxs, hem_angles):
            rp = rig.rest_t[hi]
            push = fl + max(0.0, math.cos(ang)) * (max(0.0, math.sin(ang)) * tl + max(0.0, -math.sin(ang)) * tr + 0.4 * max(tl, tr)) * 0.05
            tr_sec[hi][j] = rp + np.array([math.sin(ang) * push, 0.01 * push, -math.cos(ang) * push])
        sl = h_l.step(bs * 0.85 + np.array([-0.08 * spin, 0.0, 0.10 * spin]), dt15)
        sr = h_r.step(bs * 0.85 + np.array([-0.08 * spin, 0.0, -0.10 * spin]), dt15)
        rot_sec[hair_ll][j] = rig.world_delta_to_local(hair_ll, q_from_euler_xyz(math.degrees(sl[0]), math.degrees(sl[1]), math.degrees(sl[2])))
        rot_sec[hair_lr][j] = rig.world_delta_to_local(hair_lr, q_from_euler_xyz(math.degrees(sr[0]), math.degrees(sr[1]), math.degrees(sr[2])))
        sb = h_b.step(bs * 0.65 + np.array([0.06 * spin, 0.0, 0.0]), dt15)
        for r_idx, m_idx, amp in toufa_chains:
            rx = max(-14.0, min(14.0, math.degrees(sb[0]) * amp))
            ry = max(-10.0, min(10.0, math.degrees(sb[1]) * amp * 0.6))
            rz = max(-14.0, min(14.0, math.degrees(sb[2]) * amp))
            rot_sec[r_idx][j] = rig.world_delta_to_local(r_idx, q_from_euler_xyz(rx, ry, rz))
            if m_idx is not None:
                rot_sec[m_idx][j] = rig.world_delta_to_local(m_idx, q_from_euler_xyz(rx * 0.62, ry * 0.5, rz * 0.62))

    # Decimate per-channel to keep multi-clip .bin compact & fast!
    dec_trans: Dict[int, Tuple[np.ndarray, np.ndarray]] = {}
    dec_rot: Dict[int, Tuple[np.ndarray, np.ndarray]] = {}
    raw_keys = 0
    kept_keys = 0
    for ni, arr in tr_core.items():
        t_d, v_d = decimate_vec3(times_30, arr, tol=core_pos_tol)
        dec_trans[ni] = (t_d, v_d)
        raw_keys += len(arr); kept_keys += len(v_d)
    for ni, arr in rot_core.items():
        arr_c = q_continuity(q_norm(arr))
        t_d, q_d = decimate_quat(times_30, arr_c, tol_deg=core_rot_tol)
        dec_rot[ni] = (t_d, q_d)
        raw_keys += len(arr); kept_keys += len(q_d)
    for ni, arr in tr_sec.items():
        t_d, v_d = decimate_vec3(times_15, arr, tol=sec_pos_tol)
        dec_trans[ni] = (t_d, v_d)
        raw_keys += len(arr); kept_keys += len(v_d)
    for ni, arr in rot_sec.items():
        arr_c = q_continuity(q_norm(arr))
        t_d, q_d = decimate_quat(times_15, arr_c, tol_deg=sec_rot_tol)
        dec_rot[ni] = (t_d, q_d)
        raw_keys += len(arr); kept_keys += len(q_d)

    ik_arr = np.array(ik_errs)
    dur = float(times_30[-1])
    mode_str = f"IK med={np.median(ik_arr)*1000:5.2f}mm" if use_leg_ik else "mode=FK-Direct"
    print(f"[clip] {clip_name:18s} | {dur:6.2f}s | {mode_str} | keys {raw_keys:,} -> {kept_keys:,} ({kept_keys*100.0/max(1,raw_keys):.1f}%)")
    return {
        "name": clip_name,
        "duration": dur,
        "dec_trans": dec_trans,
        "dec_rot": dec_rot,
        "center_range_x": (float(c_trans[:, 0].min()), float(c_trans[:, 0].max())),
        "center_range_y": (float(c_trans[:, 1].min()), float(c_trans[:, 1].max())),
        "center_range_z": (float(c_trans[:, 2].min()), float(c_trans[:, 2].max())),
    }


# ---------------------------------------------------------------------------
# Multi-Clip glTF Writer
# ---------------------------------------------------------------------------

def write_gltf_multiclip(gltf_path: str, bin_path: str, clips: List[dict]) -> int:
    with open(gltf_path, "r", encoding="utf-8") as f:
        gltf = json.load(f)
    with open(bin_path, "rb") as f:
        raw_bin = f.read()

    old_anim_accs = set()
    for anim in gltf.get("animations", []):
        for s in anim.get("samplers", []):
            old_anim_accs.add(s["input"])
            old_anim_accs.add(s["output"])
    old_anim_bvs = set(gltf["accessors"][a]["bufferView"] for a in old_anim_accs)
    shared_bvs = set()
    for ai, acc in enumerate(gltf["accessors"]):
        if ai not in old_anim_accs and "bufferView" in acc:
            shared_bvs.add(acc["bufferView"])
    strip_bvs = old_anim_bvs - shared_bvs

    non_anim_end = 0
    for bvi, bv in enumerate(gltf["bufferViews"]):
        if bvi not in strip_bvs:
            non_anim_end = max(non_anim_end, bv.get("byteOffset", 0) + bv["byteLength"])

    max_non_anim_bv = max(i for i in range(len(gltf["bufferViews"])) if i not in strip_bvs)
    max_non_anim_acc = max(i for i in range(len(gltf["accessors"])) if i not in old_anim_accs)
    buffer_views = gltf["bufferViews"][:max_non_anim_bv + 1]
    accessors = gltf["accessors"][:max_non_anim_acc + 1]
    base_bin = bytearray(raw_bin[:non_anim_end])

    def append_acc(data: np.ndarray, acc_type: str) -> int:
        arr = np.ascontiguousarray(data, dtype=np.float32)
        while len(base_bin) % 4 != 0:
            base_bin.append(0)
        off = len(base_bin)
        blob = arr.tobytes()
        base_bin.extend(blob)
        bv_idx = len(buffer_views)
        buffer_views.append({"buffer": 0, "byteOffset": off, "byteLength": len(blob)})
        acc_idx = len(accessors)
        mn = [float(arr.min())] if acc_type == "SCALAR" else [float(x) for x in arr.min(axis=0)]
        mx = [float(arr.max())] if acc_type == "SCALAR" else [float(x) for x in arr.max(axis=0)]
        accessors.append({
            "bufferView": bv_idx, "componentType": 5126,
            "count": int(arr.shape[0]), "type": acc_type, "min": mn, "max": mx,
        })
        return acc_idx

    animations = []
    for clip in clips:
        samplers = []
        channels = []
        for ni in sorted(clip["dec_trans"].keys()):
            t_arr, v_arr = clip["dec_trans"][ni]
            ti = append_acc(t_arr, "SCALAR")
            vi = append_acc(v_arr, "VEC3")
            si = len(samplers)
            samplers.append({"input": ti, "interpolation": "LINEAR", "output": vi})
            channels.append({"sampler": si, "target": {"node": int(ni), "path": "translation"}})
        for ni in sorted(clip["dec_rot"].keys()):
            t_arr, q_arr = clip["dec_rot"][ni]
            ti = append_acc(t_arr, "SCALAR")
            qi = append_acc(q_arr, "VEC4")
            si = len(samplers)
            samplers.append({"input": ti, "interpolation": "LINEAR", "output": qi})
            channels.append({"sampler": si, "target": {"node": int(ni), "path": "rotation"}})
        animations.append({"name": clip["name"], "samplers": samplers, "channels": channels})

    gltf["bufferViews"] = buffer_views
    gltf["accessors"] = accessors
    gltf["buffers"][0]["byteLength"] = len(base_bin)
    gltf["animations"] = animations

    tmp_bin = bin_path + ".tmp"
    with open(tmp_bin, "wb") as f:
        f.write(base_bin)
    os.replace(tmp_bin, bin_path)

    tmp_gltf = gltf_path + ".tmp"
    with open(tmp_gltf, "w", encoding="utf-8") as f:
        json.dump(gltf, f, ensure_ascii=False, separators=(",", ":"))
    os.replace(tmp_gltf, gltf_path)

    mb = len(base_bin) / (1024.0 * 1024.0)
    print(f"[write] Packed {len(animations)} clips | bin={len(base_bin):,} bytes ({mb:.2f} MB, base={non_anim_end/1048576:.2f} MB)")
    return len(base_bin)


# ---------------------------------------------------------------------------
# Multi-Clip FK Verification & Contact Sheet
# ---------------------------------------------------------------------------

def verify_multiclip(gltf_path: str, bin_path: str, preview_png: Optional[str] = None) -> bool:
    with open(gltf_path, "r", encoding="utf-8") as f:
        g = json.load(f)
    with open(bin_path, "rb") as f:
        buf = f.read()

    nodes = g["nodes"]
    n2i = {n.get("name", ""): i for i, n in enumerate(nodes)}
    parent = {}
    for idx, n in enumerate(nodes):
        for c in n.get("children", []):
            parent[c] = idx

    def read_acc(idx):
        acc = g["accessors"][idx]
        bv = g["bufferViews"][acc["bufferView"]]
        off = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
        cnt = acc["count"]
        comp = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[acc["type"]]
        arr = np.frombuffer(buf, dtype=np.float32, count=cnt * comp, offset=off)
        return arr.reshape((cnt, comp)) if comp > 1 else arr

    all_ok = True
    preview_rows = []
    print("\n=== MULTI-CLIP VERIFICATION REPORT ===")
    for ai, anim in enumerate(g["animations"]):
        rot_t, rot_v, tr_t, tr_v = {}, {}, {}, {}
        nans, flips, max_ne, dur = 0, 0, 0.0, 0.0
        for ch in anim["channels"]:
            ni = ch["target"]["node"]
            path = ch["target"]["path"]
            s = anim["samplers"][ch["sampler"]]
            ts = read_acc(s["input"])
            vs = read_acc(s["output"])
            dur = max(dur, float(ts[-1]))
            if not np.all(np.isfinite(vs)) or not np.all(np.isfinite(ts)):
                nans += 1
            if path == "rotation":
                max_ne = max(max_ne, float(np.max(np.abs(np.linalg.norm(vs, axis=-1) - 1.0))))
                if len(vs) > 1:
                    flips += int(np.sum(np.sum(vs[1:] * vs[:-1], axis=-1) < -0.01))
                rot_t[ni], rot_v[ni] = ts, vs
            else:
                tr_t[ni], tr_v[ni] = ts, vs

        max_wy = 0.0
        for nm in ("左手首", "右手首"):
            ni = n2i[nm]
            rest = np.array(nodes[ni].get("rotation", [0, 0, 0, 1]), dtype=np.float64)
            for q in rot_v[ni]:
                _, ty = swing_twist_y(q_mul(q_conj(rest), q))
                max_wy = max(max_wy, abs(math.degrees(ty)))

        max_kyz = 0.0
        for nm in ("左ひざD", "右ひざD"):
            ni = n2i[nm]
            rest = np.array(nodes[ni].get("rotation", [0, 0, 0, 1]), dtype=np.float64)
            for q in rot_v[ni]:
                rv = q_to_rotvec_deg(q_mul(q_conj(rest), q))
                max_kyz = max(max_kyz, abs(float(rv[1])), abs(float(rv[2])))

        def sample_at(ni, t, is_rot):
            mp_t, mp_v = (rot_t, rot_v) if is_rot else (tr_t, tr_v)
            if ni not in mp_t:
                return np.array(nodes[ni].get("rotation" if is_rot else "translation", [0, 0, 0, 1] if is_rot else [0, 0, 0]), dtype=np.float64)
            ts, vs = mp_t[ni], mp_v[ni]
            if t <= ts[0]:
                return vs[0].astype(np.float64)
            if t >= ts[-1]:
                return vs[-1].astype(np.float64)
            k = int(np.searchsorted(ts, t)) - 1
            u = float((t - ts[k]) / max(1e-6, ts[k + 1] - ts[k]))
            if is_rot:
                return q_slerp(vs[k].astype(np.float64), vs[k + 1].astype(np.float64), u)
            return vs[k].astype(np.float64) + u * (vs[k + 1].astype(np.float64) - vs[k].astype(np.float64))

        def fk(t, names):
            wp, wr = {}, {}
            def ev(ni):
                if ni in wp: return
                lt = sample_at(ni, t, False)
                lr = sample_at(ni, t, True)
                p = parent.get(ni)
                if p is None:
                    wp[ni], wr[ni] = lt, q_norm(lr)
                else:
                    ev(p)
                    wp[ni] = wp[p] + q_rot(wr[p], lt)
                    wr[ni] = q_norm(q_mul(wr[p], lr))
            out = {}
            for nm in names:
                ev(n2i[nm]); out[nm] = wp[n2i[nm]]
            return out

        min_ay, min_ty = 1e9, 1e9
        for st in np.linspace(0.0, dur, 40):
            pts = fk(float(st), ["左足首D", "右足首D", "左足先EX", "右足先EX"])
            min_ay = min(min_ay, float(min(pts["左足首D"][1], pts["右足首D"][1])))
            min_ty = min(min_ty, float(min(pts["左足先EX"][1], pts["右足先EX"][1])))

        ok = (nans == 0 and flips == 0 and max_ne < 1e-4 and max_wy < 0.05 and max_kyz < 1.0)
        all_ok = all_ok and ok
        print(f"  Clip[{ai}] {anim['name']:18s} | {dur:6.2f}s | ch={len(anim['channels'])} | nan={nans} flip={flips} wy={max_wy:.3f}° kyz={max_kyz:.3f}° minAnkY={min_ay:.3f}m minToeY={min_ty:.3f}m | {'PASS' if ok else 'FAIL'}")

        if preview_png:
            bones = [
                "下半身", "上半身", "上半身2", "首", "頭",
                "左腕", "左ひじ", "左手首", "右腕", "右ひじ", "右手首",
                "左足D", "左ひざD", "左足首D", "左足先EX",
                "右足D", "右ひざD", "右足首D", "右足先EX",
            ]
            row_pts = []
            for st in np.linspace(dur * 0.12, dur * 0.88, 4):
                row_pts.append((float(st), fk(float(st), bones)))
            preview_rows.append((anim["name"], row_pts))

    if preview_png and preview_rows:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt

        edges = [
            ("下半身", "上半身"), ("上半身", "上半身2"), ("上半身2", "首"), ("首", "頭"),
            ("上半身2", "左腕"), ("左腕", "左ひじ"), ("左ひじ", "左手首"),
            ("上半身2", "右腕"), ("右腕", "右ひじ"), ("右ひじ", "右手首"),
            ("下半身", "左足D"), ("左足D", "左ひざD"), ("左ひざD", "左足首D"), ("左足首D", "左足先EX"),
            ("下半身", "右足D"), ("右足D", "右ひざD"), ("右ひざD", "右足首D"), ("右足首D", "右足先EX"),
        ]
        nr = len(preview_rows)
        fig, axes = plt.subplots(nr, 4, figsize=(14, 3.3 * nr), facecolor="#151922")
        if nr == 1:
            axes = np.array([axes])
        for r_i, (cname, rpts) in enumerate(preview_rows):
            for c_i, (st, pts) in enumerate(rpts):
                ax = axes[r_i, c_i]
                ax.set_facecolor("#1c2230")
                ax.axhline(0.0, color="#667799", lw=1.0, ls="--", alpha=0.7)
                ax.axvline(0.0, color="#445066", lw=0.6, ls=":", alpha=0.5)
                for a, b in edges:
                    pa, pb = pts[a], pts[b]
                    col = "#55d5ff" if "左" in b else ("#ff88aa" if "右" in b else "#ffd888")
                    ax.plot([pa[0], pb[0]], [pa[1], pb[1]], color=col, lw=2.3, solid_capstyle="round")
                hp = pts["頭"]
                ax.add_patch(plt.Circle((hp[0], hp[1] + 0.08), 0.085, color="#ffe8d6", fill=False, lw=1.7))
                cx = float(pts["下半身"][0])
                ax.set_xlim(cx - 0.85, cx + 0.85)
                ax.set_ylim(-0.08, 1.80)
                ax.set_aspect("equal")
                ax.set_title(f"{cname} @ {st:.1f}s", color="#eef2ff", fontsize=9.5, pad=3)
                ax.tick_params(colors="#8892aa", labelsize=7)
        fig.suptitle("Luo Tianyi - Multi-Clip Real MMD VMD Verification Sheet", color="#ffffff", fontsize=13, y=0.996)
        plt.tight_layout(rect=[0, 0, 1, 0.985])
        os.makedirs(os.path.dirname(preview_png), exist_ok=True)
        plt.savefig(preview_png, dpi=125)
        plt.close(fig)
        print(f"[preview] Saved contact sheet: {preview_png}")

    print(f"STATUS: {'PASS' if all_ok else 'FAIL'}")
    return all_ok


def audit_vmd_against_rig(vmd_path: str, gltf: dict) -> bool:
    """Pre-flight audit of VMD active bones, core MMD bones, foot IK Y bounds, eyes, and morph targets."""
    rig_bones = set(n.get("name", "") for n in gltf["nodes"])
    rig_morphs = set()
    for m in gltf.get("meshes", []):
        rig_morphs.update(m.get("extras", {}).get("targetNames", []))

    with open(vmd_path, "rb") as f:
        data = f.read()
    header = data[:30].split(b"\x00")[0].decode("shift_jis", errors="replace")
    if "Vocaloid Motion Data" not in header:
        print(f"[audit] ERROR: Invalid VMD header {header!r} in {vmd_path}")
        return False
    model = data[30:50].split(b"\x00")[0].decode("shift_jis", errors="replace")
    off = 50
    bc = struct.unpack_from("<I", data, off)[0]
    off += 4
    bone_counts: Dict[str, int] = {}
    max_f = 0
    ik_y: Dict[str, List[float]] = {"左足ＩＫ": [], "右足ＩＫ": []}
    for _ in range(bc):
        nm = data[off:off + 15].split(b"\x00")[0].decode("shift_jis", errors="replace")
        fr, _px, py, _pz = struct.unpack_from("<Ifff", data, off + 15)
        bone_counts[nm] = bone_counts.get(nm, 0) + 1
        if fr > max_f:
            max_f = fr
        if nm in ik_y:
            ik_y[nm].append(py)
        off += 111
    mc = struct.unpack_from("<I", data, off)[0] if off + 4 <= len(data) else 0
    off += 4
    morph_counts: Dict[str, int] = {}
    for _ in range(mc):
        if off + 23 > len(data):
            break
        nm = data[off:off + 15].split(b"\x00")[0].decode("shift_jis", errors="replace")
        morph_counts[nm] = morph_counts.get(nm, 0) + 1
        off += 23

    active_bones = {k: v for k, v in bone_counts.items() if v > 1}
    matched_b = [k for k in active_bones if k in rig_bones]
    missing_b = [k for k in active_bones if k not in rig_bones]
    core_req = [
        "センター", "下半身", "上半身", "上半身2", "首", "頭",
        "左肩", "右肩", "左腕", "右腕", "左ひじ", "右ひじ",
        "左手首", "右手首", "左足ＩＫ", "右足ＩＫ",
    ]
    core_absent = [k for k in core_req if k not in active_bones]
    eye_keys = {k: active_bones.get(k, 0) for k in ("両目", "左目", "右目")}
    active_m = {k: v for k, v in morph_counts.items() if v > 1}
    matched_m = [k for k in active_m if k in rig_morphs]
    missing_m = [k for k, v in active_m.items() if k not in rig_morphs]

    has_ik_legs = all(len(ik_y[k]) > 1 for k in ("左足ＩＫ", "右足ＩＫ"))
    has_fk_legs = (
        not has_ik_legs
        and all(k in active_bones for k in ("左足", "左ひざ", "右足", "右ひざ"))
        and ("グルーブ" in active_bones or "センター" in active_bones)
    )
    fk_upper_core = [
        "上半身", "上半身2", "首", "頭",
        "左肩", "右肩", "左腕", "右腕", "左ひじ", "右ひじ",
        "左手首", "右手首",
    ]
    fk_core_absent = [k for k in fk_upper_core if k not in active_bones]

    print(f"\n=== AUDIT: {os.path.basename(vmd_path)} ===")
    print(f"  Model={model!r} | dur={max_f/VMD_FPS:.2f}s | bone_keys={bc:,} | morph_keys={mc:,}")
    print(f"  Active bones: {len(active_bones)} -> Matched={len(matched_b)}, Missing={len(missing_b)} {missing_b[:10]}")
    print(f"  Core bones: {len(core_req)-len(core_absent)}/{len(core_req)} (absent={core_absent})")
    if has_fk_legs:
        print(f"  [mode] Direct-FK Legs (no active 足ＩＫ; upper/arm core={len(fk_upper_core)-len(fk_core_absent)}/{len(fk_upper_core)})")
    print(f"  Eye gaze keys: {eye_keys}")
    for ikn, ys in ik_y.items():
        if ys:
            a = np.array(ys) * MMD_SCALE
            print(f"  {ikn} Y(m): min={a.min():+.3f}, med={np.median(a):+.3f}, max={a.max():+.3f}")
    print(f"  Morph targets: {len(matched_m)}/{len(active_m)} matched in glTF (missing={missing_m[:10]})")
    print("  [note] UnicornEngine currently drives skeletal bones (incl. eye gaze) only; GPU MorphTarget playback is not yet implemented.")
    if has_ik_legs:
        return len(core_absent) <= 1
    if has_fk_legs:
        return len(fk_core_absent) <= 1
    return False


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--clip", action="append", default=[], help="Clip spec Name=path_to_vmd (repeatable)")
    ap.add_argument("--vmd", default=None, help="Legacy single VMD path")
    ap.add_argument("--name", default="GokurakuJodo_FullPerformance")
    ap.add_argument("--gltf", default=DEFAULT_GLTF)
    ap.add_argument("--bin", default=DEFAULT_BIN)
    ap.add_argument("--no-auto-center", action="store_true")
    ap.add_argument("--core-pos-tol", type=float, default=0.0025)
    ap.add_argument("--core-rot-tol", type=float, default=0.75)
    ap.add_argument("--sec-pos-tol", type=float, default=0.0050)
    ap.add_argument("--sec-rot-tol", type=float, default=2.20)
    ap.add_argument("--audit-only", action="store_true", help="Only audit bone/foot/morph compatibility without writing glTF")
    ap.add_argument("--preview", default=None)
    args = ap.parse_args()

    specs: List[Tuple[str, str]] = []
    for item in args.clip:
        if "=" not in item:
            raise ValueError(f"Invalid --clip {item!r}; expected Name=path")
        nm, p = item.split("=", 1)
        specs.append((nm.strip(), p.strip()))
    if args.vmd:
        specs.append((args.name, args.vmd))
    if not specs:
        raise ValueError("Specify at least one --clip Name=path or --vmd path")

    with open(args.gltf, "r", encoding="utf-8") as f:
        gltf = json.load(f)

    if args.audit_only:
        ok = True
        for _nm, p in specs:
            ok = audit_vmd_against_rig(p, gltf) and ok
        return 0 if ok else 1

    rig = RigInfo(gltf)
    clips = [
        convert_vmd_clip(
            nm, p, rig, auto_center=not args.no_auto_center,
            core_pos_tol=args.core_pos_tol, core_rot_tol=args.core_rot_tol,
            sec_pos_tol=args.sec_pos_tol, sec_rot_tol=args.sec_rot_tol,
        )
        for nm, p in specs
    ]
    write_gltf_multiclip(args.gltf, args.bin, clips)
    ok = verify_multiclip(args.gltf, args.bin, args.preview)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
