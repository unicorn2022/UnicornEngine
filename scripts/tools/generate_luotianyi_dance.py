#!/usr/bin/env python3
"""Generate rich, musical, biomechanically clean choreography for Luo Tianyi - 《风之子》.

Replaces animations[0] (`WindChild_FullPerformance`) in
Content/Scenes/LuoTianyiDate/Assets/LuoTianyi.gltf + LuoTianyi.bin without
modifying any mesh, material, skin, or node rest transform.

Features:
- Beat-locked to BGM_FengZhiZi.mp3 (73.530 BPM / 147.060 double-time, phase 0.0232s)
- 12 distinct musical sections with storytelling gestures, contractions, body waves,
  chassés, kick-ball-change, rond de jambe, passé pirouettes, relevé reaches,
  back-facing reveal, bridge stillness, final chorus bloom, and seamless loop outro
- Exact world-space 2-bone analytic IK for both legs (with ground contact + heel roll)
  and both arms (with clavicle lift, elbow pole hints, wrist lag)
- Strict forearm/upper-arm anti-twist decomposition (`腕捩1..3`, `手捩` + `手捩1..3`),
  keeping `左手首` / `右手首` local-Y rotation strictly 0.0°
- 8 expressive idol finger mudras smoothly blended per phrase
- Head spotting during pirouettes + subtle eye gaze saccades
- 2nd-order damped spring dynamics for hair (`V4.LoopSwing.*`, `TouFa_*`), skirt,
  8 `V4.Hem.*` panels (with thigh-lift outward push), ribbons, and bows
- Built-in full-FK verification & 3D multi-pose contact sheet renderer
"""

from __future__ import annotations

import argparse
import json
import math
import os
import subprocess
import sys
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple

import numpy as np

# ---------------------------------------------------------------------------
# Constants
# ---------------------------------------------------------------------------
FPS = 30.0
DURATION = 194.25
N_FRAMES = int(round(DURATION * FPS)) + 1  # 5828 frames: 0.0 .. 194.2333
TIMES = np.linspace(0.0, (N_FRAMES - 1) / FPS, N_FRAMES, dtype=np.float32)

BPM = 73.530
BEAT_PERIOD = 60.0 / BPM       # 0.815993 s
HALF_BEAT = BEAT_PERIOD * 0.5  # 0.407997 s (147.06 BPM double-time)
BAR_PERIOD = BEAT_PERIOD * 4.0 # 3.263974 s
PHASE_OFFSET = 0.0232

ROOT_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DEFAULT_GLTF = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets", "LuoTianyi.gltf")
DEFAULT_BIN = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets", "LuoTianyi.bin")
DEFAULT_BGM = os.path.join(ROOT_DIR, "Content", "Scenes", "LuoTianyiDate", "Assets", "BGM_FengZhiZi.mp3")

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


def q_from_axis_angle(axis: np.ndarray, angle: float | np.ndarray) -> np.ndarray:
    axis = np.asarray(axis, dtype=np.float64)
    n = np.linalg.norm(axis, axis=-1, keepdims=True)
    a = np.where(n > 1e-12, axis / np.maximum(n, 1e-12), np.array([0.0, 1.0, 0.0]))
    half = 0.5 * np.asarray(angle, dtype=np.float64)
    s = np.sin(half)
    c = np.cos(half)
    if np.ndim(s) < np.ndim(a):
        s = s[..., None]
        c = c[..., None]
    return q_norm(np.concatenate([a * s, c], axis=-1))


def q_from_euler_xyz(rx_deg: float, ry_deg: float, rz_deg: float) -> np.ndarray:
    qx = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(rx_deg))
    qy = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), math.radians(ry_deg))
    qz = q_from_axis_angle(np.array([0.0, 0.0, 1.0]), math.radians(rz_deg))
    return q_norm(q_mul(q_mul(qy, qx), qz))


def q_from_two_vecs(u: np.ndarray, v: np.ndarray) -> np.ndarray:
    """Shortest-arc quaternion rotating unit vector u to unit vector v."""
    u = normalize(u)
    v = normalize(v)
    d = float(np.clip(np.dot(u, v), -1.0, 1.0))
    if d < -0.999999:
        ortho = np.array([1.0, 0.0, 0.0]) if abs(u[0]) < 0.9 else np.array([0.0, 0.0, 1.0])
        axis = normalize(np.cross(u, ortho))
        return np.array([axis[0], axis[1], axis[2], 0.0], dtype=np.float64)
    c = np.cross(u, v)
    return q_norm(np.array([c[0], c[1], c[2], 1.0 + d], dtype=np.float64))


def q_to_rotmat(q: np.ndarray) -> np.ndarray:
    x, y, z, w = q[0], q[1], q[2], q[3]
    return np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w)],
        [2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)],
    ], dtype=np.float64)


def q_from_rotmat(R: np.ndarray) -> np.ndarray:
    t = np.trace(R)
    if t > 0.0:
        s = math.sqrt(t + 1.0) * 2.0
        return q_norm(np.array([(R[2, 1] - R[1, 2]) / s, (R[0, 2] - R[2, 0]) / s, (R[1, 0] - R[0, 1]) / s, 0.25 * s]))
    elif R[0, 0] > R[1, 1] and R[0, 0] > R[2, 2]:
        s = math.sqrt(1.0 + R[0, 0] - R[1, 1] - R[2, 2]) * 2.0
        return q_norm(np.array([0.25 * s, (R[0, 1] + R[1, 0]) / s, (R[0, 2] + R[2, 0]) / s, (R[2, 1] - R[1, 2]) / s]))
    elif R[1, 1] > R[2, 2]:
        s = math.sqrt(1.0 + R[1, 1] - R[0, 0] - R[2, 2]) * 2.0
        return q_norm(np.array([(R[0, 1] + R[1, 0]) / s, 0.25 * s, (R[1, 2] + R[2, 1]) / s, (R[0, 2] - R[2, 0]) / s]))
    else:
        s = math.sqrt(1.0 + R[2, 2] - R[0, 0] - R[1, 1]) * 2.0
        return q_norm(np.array([(R[0, 2] + R[2, 0]) / s, (R[1, 2] + R[2, 1]) / s, 0.25 * s, (R[1, 0] - R[0, 1]) / s]))


def q_slerp(q0: np.ndarray, q1: np.ndarray, t: float) -> np.ndarray:
    t = float(np.clip(t, 0.0, 1.0))
    d = float(np.dot(q0, q1))
    if d < 0.0:
        q1 = -q1
        d = -d
    if d > 0.9995:
        return q_norm(q0 + t * (q1 - q0))
    theta0 = math.acos(min(1.0, d))
    theta = theta0 * t
    s0 = math.cos(theta) - d * math.sin(theta) / math.sin(theta0)
    s1 = math.sin(theta) / math.sin(theta0)
    return q_norm(s0 * q0 + s1 * q1)


def q_to_rotvec_deg(q: np.ndarray) -> np.ndarray:
    q = q_norm(q)
    if q[3] < 0.0:
        q = -q
    v = q[:3]
    n = float(np.linalg.norm(v))
    if n < 1e-8:
        return np.zeros(3, dtype=np.float64)
    ang = 2.0 * math.atan2(n, float(np.clip(q[3], -1.0, 1.0)))
    return np.degrees(v / n * ang)


def swing_twist_y(q: np.ndarray) -> Tuple[np.ndarray, float]:
    """Decompose local quaternion q into swing * twist_y, returning (swing, twist_angle_rad)."""
    q = q_norm(q)
    if q[3] < 0.0:
        q = -q
    proj = np.array([0.0, q[1], 0.0, q[3]], dtype=np.float64)
    pn = float(np.linalg.norm(proj))
    if pn < 1e-8:
        twist = np.array([0.0, 0.0, 0.0, 1.0], dtype=np.float64)
        ang = 0.0
    else:
        twist = proj / pn
        ang = 2.0 * math.atan2(twist[1], twist[3])
    swing = q_norm(q_mul(q, q_conj(twist)))
    return swing, ang


def q_continuity(qs: np.ndarray) -> np.ndarray:
    """Enforce quaternion hemisphere continuity dot(q[i], q[i-1]) >= 0."""
    out = qs.copy()
    for i in range(1, len(out)):
        if float(np.dot(out[i], out[i - 1])) < 0.0:
            out[i] = -out[i]
    return out


def normalize(v: np.ndarray) -> np.ndarray:
    v = np.asarray(v, dtype=np.float64)
    n = float(np.linalg.norm(v))
    if n < 1e-9:
        return np.array([0.0, 1.0, 0.0], dtype=np.float64)
    return v / n


def vec3(x: float, y: float, z: float) -> np.ndarray:
    return np.array([x, y, z], dtype=np.float64)


# ---------------------------------------------------------------------------
# Easing Functions (for expressive dance dynamics)
# ---------------------------------------------------------------------------

def ease_lyric(u: float) -> float:
    """Smooth sinusoidal-cubic blend for lyrical phrasing."""
    u = max(0.0, min(1.0, u))
    return u * u * u * (u * (u * 6.0 - 15.0) + 10.0)


def ease_snappy(u: float) -> float:
    """Fast attack with crisp settle/hold (for jazz accents & hits)."""
    u = max(0.0, min(1.0, u))
    return 1.0 - (1.0 - u) ** 3.2


def ease_whip(u: float) -> float:
    """Slow anticipation into fast snap-through (for turns & drops)."""
    u = max(0.0, min(1.0, u))
    if u < 0.5:
        return 4.0 * u * u * u
    return 1.0 - ((-2.0 * u + 2.0) ** 3) * 0.5


def ease_bounce(u: float) -> float:
    """Light overshoot elastic settle for buoyant idol phrasing."""
    u = max(0.0, min(1.0, u))
    s = ease_lyric(u)
    return s + 0.08 * math.sin(u * math.pi) * (1.0 - u)


EASE_FUNCS = {
    "lyric": ease_lyric,
    "snappy": ease_snappy,
    "whip": ease_whip,
    "bounce": ease_bounce,
    "linear": lambda u: max(0.0, min(1.0, u)),
}


# ---------------------------------------------------------------------------
# Audio Envelope Loader (real BGM beats & energy!)
# ---------------------------------------------------------------------------

def load_audio_envelopes(bgm_path: str, times: np.ndarray) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """Decode BGM MP3 via ffmpeg and return (rms_norm, bass_norm, onset_impulse) at `times`."""
    n = len(times)
    if not os.path.exists(bgm_path):
        print(f"[warn] BGM not found at {bgm_path}; using synthetic energy envelope.")
        synth = np.clip(0.35 + 0.55 * np.sin(np.pi * times / DURATION) ** 0.7, 0.0, 1.0)
        return synth.astype(np.float64), synth.astype(np.float64), np.zeros(n, dtype=np.float64)

    try:
        cmd = ["ffmpeg", "-v", "error", "-i", bgm_path, "-f", "f32le", "-ac", "1", "-ar", "22050", "-"]
        raw = subprocess.check_output(cmd)
        y = np.frombuffer(raw, dtype=np.float32)
        sr = 22050
        step = int(round(sr / FPS))
        win = 1024
        pad = np.pad(y, (win // 2, win // 2))
        rms = np.zeros(n, dtype=np.float64)
        bass = np.zeros(n, dtype=np.float64)
        flux = np.zeros(n, dtype=np.float64)
        hann = np.hanning(win)
        freqs = np.fft.rfftfreq(win, 1.0 / sr)
        bass_mask = freqs < 250.0
        prev_log_spec = None
        for i in range(n):
            center = min(i * step, len(y) - 1)
            seg = pad[center:center + win]
            if len(seg) < win:
                seg = np.pad(seg, (0, win - len(seg)))
            rms[i] = float(np.sqrt(np.mean(seg * seg)))
            sp = np.abs(np.fft.rfft(seg * hann))
            bass[i] = float(np.sqrt(np.mean(sp[bass_mask] ** 2)))
            lsp = np.log1p(sp * 20.0)
            if prev_log_spec is not None:
                flux[i] = float(np.sum(np.maximum(0.0, lsp - prev_log_spec)))
            prev_log_spec = lsp

        def smooth(arr: np.ndarray, alpha: float) -> np.ndarray:
            out = np.zeros_like(arr)
            v = float(arr[0])
            for i in range(len(arr)):
                v = v + alpha * (arr[i] - v)
                out[i] = v
            return out

        rms_n = np.clip(smooth(rms / (np.percentile(rms, 95) + 1e-8), 0.14), 0.0, 1.2)
        bass_n = np.clip(smooth(bass / (np.percentile(bass, 95) + 1e-8), 0.18), 0.0, 1.2)
        flux_n = np.clip(flux / (np.percentile(flux, 98) + 1e-8), 0.0, 1.2)
        onset = np.zeros_like(flux_n)
        for i in range(1, len(flux_n)):
            val = max(0.0, flux_n[i] - 0.55 * flux_n[i - 1])
            onset[i] = max(val, onset[i - 1] * 0.80)
        return rms_n, bass_n, onset
    except Exception as exc:
        print(f"[warn] ffmpeg decode failed ({exc}); using synthetic energy envelope.")
        synth = np.clip(0.35 + 0.55 * np.sin(np.pi * times / DURATION) ** 0.7, 0.0, 1.0)
        return synth.astype(np.float64), synth.astype(np.float64), np.zeros(n, dtype=np.float64)


# ---------------------------------------------------------------------------
# Finger Mudras (8 expressive idol hand shapes)
# ---------------------------------------------------------------------------
# Each mudra maps finger -> (curl1_deg, curl2_deg, curl3_deg, spread_deg)
# Sign convention: positive curl bends fingers naturally toward palm.
MUDRAS: Dict[str, Dict[str, Tuple[float, float, float, float]]] = {
    "open_grace": {  # Soft lyrical open dancer hand (classic idol beauty)
        "thumb":  (8.0, 10.0, 0.0, -6.0),
        "index":  (10.0, 14.0, 8.0, 6.0),
        "middle": (16.0, 22.0, 12.0, 0.0),
        "ring":   (24.0, 30.0, 16.0, -5.0),
        "pinky":  (32.0, 36.0, 18.0, -10.0),
    },
    "sky_reach": {   # Radiant stretched fingers reaching toward wind/sun
        "thumb":  (-4.0, 2.0, 0.0, -14.0),
        "index":  (4.0, 4.0, 2.0, 12.0),
        "middle": (2.0, 4.0, 2.0, 2.0),
        "ring":   (8.0, 10.0, 4.0, -6.0),
        "pinky":  (12.0, 14.0, 6.0, -14.0),
    },
    "heart_cup": {   # Gentle cupped palm over heart
        "thumb":  (14.0, 12.0, 0.0, 4.0),
        "index":  (26.0, 24.0, 14.0, -4.0),
        "middle": (30.0, 28.0, 16.0, -2.0),
        "ring":   (34.0, 32.0, 18.0, 0.0),
        "pinky":  (38.0, 34.0, 18.0, 2.0),
    },
    "finger_point": { # Playful storytelling index point
        "thumb":  (24.0, 30.0, 0.0, 8.0),
        "index":  (2.0, 4.0, 2.0, 4.0),
        "middle": (62.0, 74.0, 38.0, -2.0),
        "ring":   (68.0, 78.0, 42.0, -4.0),
        "pinky":  (72.0, 80.0, 44.0, -6.0),
    },
    "ribbon_pinch": { # Delicate thumb-index touch (butterfly/petal gesture)
        "thumb":  (22.0, 26.0, 0.0, 12.0),
        "index":  (36.0, 44.0, 22.0, -4.0),
        "middle": (12.0, 14.0, 8.0, 4.0),
        "ring":   (18.0, 22.0, 10.0, -3.0),
        "pinky":  (24.0, 28.0, 12.0, -8.0),
    },
    "cheek_frame": { # Cute idol cheek/eye framing hand
        "thumb":  (10.0, 8.0, 0.0, -8.0),
        "index":  (14.0, 16.0, 10.0, 6.0),
        "middle": (18.0, 20.0, 12.0, 1.0),
        "ring":   (24.0, 28.0, 14.0, -4.0),
        "pinky":  (30.0, 32.0, 16.0, -8.0),
    },
    "fist_bloom": {  # Soft determined fist before exploding open
        "thumb":  (34.0, 38.0, 0.0, 16.0),
        "index":  (72.0, 84.0, 48.0, -2.0),
        "middle": (76.0, 86.0, 50.0, 0.0),
        "ring":   (78.0, 88.0, 50.0, 2.0),
        "pinky":  (80.0, 88.0, 52.0, 4.0),
    },
    "wind_trail": {  # Trailing delicate wrist & fanned fingers
        "thumb":  (6.0, 8.0, 0.0, -10.0),
        "index":  (18.0, 16.0, 8.0, 10.0),
        "middle": (12.0, 10.0, 6.0, 2.0),
        "ring":   (16.0, 16.0, 8.0, -5.0),
        "pinky":  (22.0, 22.0, 10.0, -11.0),
    },
}

# ---------------------------------------------------------------------------
# Choreographic Pose Keyframe Structure
# ---------------------------------------------------------------------------

@dataclass
class PoseKey:
    t: float
    ease: str = "lyric"
    # Pelvis world position (glTF meters, Y-up). Character faces +Z, Left is +X.
    pelvis_x: float = 0.0
    pelvis_y: float = 0.720  # センター Y (rest = 0.7272, straight legs ~ 0.728)
    pelvis_z: float = 0.0
    # Body yaw (world Y rotation on グルーブ, deg). 0 = faces camera (+Z), 180 = back to camera.
    yaw: float = 0.0
    # Pelvis tilt/twist (下半身 delta deg: pitch=X, twist=Y, tilt=Z)
    hip_pitch: float = 0.0
    hip_twist: float = 0.0
    hip_tilt: float = 0.0
    # Spine (上半身 + 上半身2 split delta deg)
    waist_pitch: float = 0.0
    waist_twist: float = 0.0
    waist_tilt: float = 0.0
    chest_pitch: float = 0.0
    chest_twist: float = 0.0
    chest_tilt: float = 0.0
    # Head (首 + 頭 split delta deg; relative to torso)
    head_pitch: float = 0.0
    head_yaw: float = 0.0
    head_tilt: float = 0.0
    spot_cam: float = 0.0  # 0..1 head gaze lock toward camera (+Z) / spotting on turns
    # Foot targets in character-local ground frame (relative to (pelvis_x, 0, pelvis_z) rotated by yaw)
    # (dx, y_lift, dz, pitch_deg, yaw_deg, toe_flex_deg)
    # y_lift = 0 means sole flush on ground (ankle Y = 0.1807m).
    l_foot: Tuple[float, float, float, float, float, float] = (0.095, 0.0, 0.0, 0.0, 8.0, 0.0)
    r_foot: Tuple[float, float, float, float, float, float] = (-0.095, 0.0, 0.0, 0.0, -8.0, 0.0)
    # Hand targets in torso-local frame relative to chest center (character Left +X, Up +Y, Fwd +Z)
    # Safe arm reach from shoulder (±0.092, +0.130 from chest) is ~0.41m!
    l_hand: Tuple[float, float, float] = (0.28, -0.06, 0.18)
    r_hand: Tuple[float, float, float] = (-0.28, -0.06, 0.18)
    # Elbow pole directions (in torso-local frame, pointing outward/back/down naturally)
    l_elbow_pole: Tuple[float, float, float] = (0.85, -0.35, -0.40)
    r_elbow_pole: Tuple[float, float, float] = (-0.85, -0.35, -0.40)
    # Wrist pitch/yaw (flexion/deviation; twist ALWAYS goes to 手捩!) and forearm pronation/supination
    l_fore_roll: float = 0.0   # deg around forearm axis (applied to 手捩 + 手捩1..3)
    r_fore_roll: float = 0.0
    l_wrist_flex: float = 0.0  # deg (positive = gentle palmar cup)
    l_wrist_dev: float = 0.0   # deg
    r_wrist_flex: float = 0.0
    r_wrist_dev: float = 0.0
    # Finger mudras
    l_mudra: str = "open_grace"
    r_mudra: str = "open_grace"
    # Live groove modifiers (amplitude modulated by BGM beat & section style)
    groove_amp: float = 0.55       # vertical knee bounce + figure-8 hip sway
    wave_mode: float = 0.0         # +1 = forward body wave, -1 = reverse body wave
    wave_phase_off: float = 0.0
    iris_look_x: float = 0.0       # eye glance deg
    iris_look_y: float = 0.0
    tag: str = ""


def feet_world_to_local(
    pelvis_x: float, pelvis_z: float, yaw_deg: float,
    l_wx: float, l_wy: float, l_wz: float,
    r_wx: float, r_wy: float, r_wz: float,
) -> Tuple[Tuple[float, float, float], Tuple[float, float, float]]:
    """Helper to place feet at explicit world XZ coordinates (for real planted steps!)."""
    yr = math.radians(-yaw_deg)
    cy, sy = math.cos(yr), math.sin(yr)
    def to_loc(wx, wy, wz):
        dx = wx - pelvis_x
        dz = wz - pelvis_z
        return (dx * cy + dz * sy, wy, -dx * sy + dz * cy)
    return to_loc(l_wx, l_wy, l_wz), to_loc(r_wx, r_wy, r_wz)


# ---------------------------------------------------------------------------
# Full 12-Section Choreography Builder (0.0s -> 194.25s)
# ---------------------------------------------------------------------------

def build_choreography() -> List[PoseKey]:
    """Build expressive, beat-locked, non-repetitive 12-section choreography for 《风之子》."""
    keys: List[PoseKey] = []

    def K(t: float, **kw) -> PoseKey:
        p = PoseKey(t=float(t), **kw)
        keys.append(p)
        return p

    def beat_t(b: float) -> float:
        return PHASE_OFFSET + b * BEAT_PERIOD

    # Helper to copy/mirror a pose lightly for asymmetric responses
    def make_foot(dx, lift, dz, pitch=0.0, yaw=0.0, toe=0.0):
        return (dx, lift, dz, pitch, yaw, toe)

    # =========================================================================
    # S01 (0.0 – 6.5s) PRELUDE · 听风苏醒 (Sculptural 3/4 still → breath → unfurl)
    # =========================================================================
    prelude_pose = dict(
        pelvis_x=-0.04, pelvis_y=0.716, pelvis_z=-0.04,
        yaw=-22.0,
        hip_pitch=3.0, hip_twist=-6.0, hip_tilt=-6.0,
        waist_pitch=-3.0, waist_twist=8.0, waist_tilt=4.0,
        chest_pitch=-5.0, chest_twist=10.0, chest_tilt=4.0,
        head_pitch=10.0, head_yaw=14.0, head_tilt=-7.0, spot_cam=0.3,
        l_foot=make_foot(0.08, 0.0, -0.09, 0.0, 10.0, 0.0),
        r_foot=make_foot(-0.10, 0.028, 0.14, 24.0, -14.0, -16.0),  # graceful pointed toe
        l_hand=(0.24, -0.14, 0.06),
        r_hand=(-0.03, 0.08, 0.22),  # right hand gently over heart
        l_elbow_pole=(0.78, -0.42, -0.45),
        r_elbow_pole=(-0.92, -0.25, 0.20),
        l_fore_roll=-20.0, r_fore_roll=35.0,
        l_wrist_flex=10.0, r_wrist_flex=16.0,
        l_mudra="wind_trail", r_mudra="heart_cup",
        groove_amp=0.10,
        tag="S01_PreludeStart",
    )
    K(0.0, ease="lyric", **prelude_pose)
    K(2.2, ease="lyric", **{**prelude_pose, "chest_pitch": -9.0, "pelvis_y": 0.722, "head_pitch": 4.0, "r_hand": (-0.02, 0.10, 0.23), "groove_amp": 0.14})
    K(4.2, ease="lyric",
      pelvis_x=-0.02, pelvis_y=0.718, pelvis_z=-0.01, yaw=-12.0,
      hip_pitch=2.0, hip_twist=-3.0, hip_tilt=-4.0,
      waist_pitch=-6.0, waist_twist=6.0, waist_tilt=3.0,
      chest_pitch=-10.0, chest_twist=8.0, chest_tilt=4.0,
      head_pitch=-8.0, head_yaw=6.0, head_tilt=-5.0, spot_cam=0.6,
      l_foot=make_foot(0.09, 0.0, -0.05, 0.0, 10.0, 0.0),
      r_foot=make_foot(-0.10, 0.0, 0.10, 0.0, -10.0, 0.0),
      l_hand=(0.30, -0.04, 0.16), r_hand=(-0.26, 0.22, 0.26),
      l_elbow_pole=(0.82, -0.32, -0.45), r_elbow_pole=(-0.86, -0.15, -0.25),
      l_fore_roll=-25.0, r_fore_roll=18.0, l_wrist_flex=8.0, r_wrist_flex=-12.0,
      l_mudra="open_grace", r_mudra="sky_reach", groove_amp=0.18, tag="S01_Unfurl")
    K(6.5, ease="lyric",
      pelvis_x=0.04, pelvis_y=0.706, pelvis_z=0.02, yaw=12.0,
      hip_pitch=4.0, hip_twist=8.0, hip_tilt=8.0,
      waist_pitch=2.0, waist_twist=-6.0, waist_tilt=-4.0,
      chest_pitch=-4.0, chest_twist=-8.0, chest_tilt=-5.0,
      head_pitch=-2.0, head_yaw=-10.0, head_tilt=7.0, spot_cam=0.75,
      l_foot=make_foot(0.11, 0.0, 0.05, 0.0, 12.0, 0.0),
      r_foot=make_foot(-0.10, 0.0, -0.06, 8.0, -8.0, -6.0),
      l_hand=(0.38, 0.14, 0.24), r_hand=(-0.22, -0.04, 0.18),
      l_elbow_pole=(0.86, -0.22, -0.38), r_elbow_pole=(-0.80, -0.38, -0.42),
      l_fore_roll=-18.0, r_fore_roll=28.0, l_wrist_flex=-14.0, r_wrist_flex=12.0,
      l_mudra="sky_reach", r_mudra="wind_trail", groove_amp=0.28, tag="S02_IntroIn")

    # =========================================================================
    # S02 (6.5 – 18.0s) INTRO · 轻风初起 (Figure-8 sway, port de bras, half-turn)
    # =========================================================================
    intro_beats = [
        (8.2,  "lyric",  0.14, 0.692,  0.04,  18, (0, 12, 14), (4, -10, -7), (-6, -12, -6), (-4, -14, 9),
         make_foot(0.13, 0.0, 0.03, 0, 14, 0), make_foot(-0.12, 0.015, -0.07, 16, -10, -10),
         (0.36, 0.26, 0.20), (-0.12, 0.10, 0.22), (0.8, -0.1, -0.3), (-0.9, -0.2, 0.2),
         -22, 30, -12, 18, "ribbon_pinch", "cheek_frame", 0.36, "S02_CheekFrame"),
        (10.0, "lyric", -0.10, 0.698,  0.08, -16, (3, -10, -12), (2, 8, 6), (-5, 12, 6), (-2, 12, -8),
         make_foot(0.10, 0.018, -0.05, 18, 12, -12), make_foot(-0.13, 0.0, 0.06, 0, -12, 0),
         (0.08, 0.14, 0.22), (-0.38, 0.24, 0.18), (0.9, -0.2, 0.2), (-0.8, -0.15, -0.35),
         32, -15, 16, -12, "heart_cup", "open_grace", 0.40, "S02_SwayR"),
        (11.8, "bounce", -0.20, 0.680, 0.02, -32, (6, -14, -15), (6, 10, 8), (-2, 14, 7), (2, 18, -6),
         make_foot(0.16, 0.0, 0.08, 0, 16, 0), make_foot(-0.14, 0.0, -0.10, 12, -12, -8),
         (0.34, 0.08, 0.28), (-0.32, -0.08, 0.14), (0.85, -0.2, -0.3), (-0.85, -0.35, -0.45),
         -18, 22, 8, 14, "wind_trail", "ribbon_pinch", 0.45, "S02_ArcL"),
        (13.6, "whip",   0.02, 0.728, -0.02, 165, (2, 0, 0), (-4, 8, 0), (-8, 10, -4), (-4, -38, -6),
         make_foot(0.06, 0.0, 0.02, 22, 8, -16), make_foot(-0.07, 0.08, 0.08, 36, -12, -20),
         (0.28, 0.16, 0.18), (-0.18, 0.22, 0.20), (0.85, -0.2, -0.35), (-0.85, -0.15, -0.3),
         -10, 15, 12, -10, "open_grace", "open_grace", 0.35, "S02_HalfTurn"),
        (15.6, "whip",   0.12, 0.700,  0.06, 352, (4, 10, 10), (0, -8, -5), (-7, -12, -6), (-4, 16, 10),
         make_foot(0.11, 0.0, 0.06, 0, 12, 0), make_foot(-0.12, 0.0, -0.08, 10, -10, -6),
         (0.36, 0.28, 0.22), (-0.28, -0.04, 0.22), (0.85, -0.1, -0.3), (-0.82, -0.3, -0.35),
         -20, 20, -12, 10, "sky_reach", "open_grace", 0.50, "S02_Reveal"),
        (17.8, "snappy", 0.00, 0.692,  0.04, 360, (5, -8, -8), (4, 6, 4), (0, 8, 4), (2, -4, -6),
         make_foot(0.10, 0.0, 0.04, 0, 10, 0), make_foot(-0.10, 0.0, -0.04, 0, -10, 0),
         (0.12, 0.08, 0.26), (-0.12, 0.08, 0.26), (0.85, -0.3, 0.1), (-0.85, -0.3, 0.1),
         22, -22, 14, 14, "heart_cup", "heart_cup", 0.52, "S02_Gather"),
    ]
    for row in intro_beats:
        t, ez, px, py, pz, yaw, hip, wst, chs, hd, lf, rf, lh, rh, le, re, lfr, rfr, lwf, rwf, lm, rm, gr, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=yaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2],
          spot_cam=0.85 if "Turn" in tag else 0.65,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_elbow_pole=le, r_elbow_pole=re,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, tag=tag)

    # =========================================================================
    # S03 (18.0 – 33.0s) VERSE 1A · 「天生就是风的孩子，用奔跑记下世界的样子」
    # =========================================================================
    v1_yaw = 360.0
    v1_seq = [
        # (t, ease, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wave, tag)
        (19.2, "bounce",  0.18, 0.684,  0.10,  14, (4, 14, 12), (2, -10, -5), (-5, -14, -6), (-2, -12, 8),
         make_foot(0.14, 0.0, 0.12, 0, 14, 0), make_foot(-0.10, 0.02, -0.08, 22, -10, -14),
         (0.06, 0.12, 0.24), (-0.36, 0.18, 0.18), 32, -18, 16, -10, "heart_cup", "sky_reach", 0.62, 0.0, "S03_BornWind"),
        (20.8, "bounce",  0.26, 0.706,  0.16,  22, (2, 16, 10), (-4, -12, -6), (-8, -16, -7), (-6, -16, -6),
         make_foot(0.12, 0.0, 0.08, 0, 16, 0), make_foot(-0.14, 0.08, -0.14, 34, -14, -18),
         (0.38, 0.30, 0.22), (-0.28, -0.06, 0.16), -26, 20, -14, 10, "sky_reach", "open_grace", 0.65, 0.0, "S03_PointSky"),
        (22.5, "snappy",  0.04, 0.678,  0.12,  -6, (6, -8, -10), (5, 8, 5), (2, 10, 6), (0, 8, 6),
         make_foot(0.12, 0.0, 0.04, 0, 10, 0), make_foot(-0.12, 0.0, -0.02, 0, -12, 0),
         (0.28, 0.04, 0.26), (-0.08, 0.16, 0.24), -16, 36, 10, -6, "wind_trail", "finger_point", 0.68, 0.0, "S03_RunPhrase"),
        (24.2, "bounce", -0.22, 0.692,  0.18, -24, (5, -16, -14), (2, 12, 7), (-6, 14, 8), (-4, 18, -8),
         make_foot(0.12, 0.05, -0.10, 28, 12, -16), make_foot(-0.15, 0.0, 0.14, 0, -16, 0),
         (0.26, -0.08, 0.08), (-0.38, 0.24, 0.26), 20, -22, 12, -12, "open_grace", "sky_reach", 0.72, 0.0, "S03_ChasseL"),
        (25.8, "bounce", -0.34, 0.710,  0.08, -34, (3, -14, -12), (-3, 14, 6), (-9, 16, 6), (-5, 22, -6),
         make_foot(0.16, 0.02, -0.06, 18, 14, -10), make_foot(-0.12, 0.0, 0.08, 0, -16, 0),
         (0.34, 0.26, 0.18), (-0.34, 0.14, 0.24), -22, -16, -12, 12, "sky_reach", "ribbon_pinch", 0.70, 0.0, "S03_NoteWorld"),
        (27.5, "lyric",  -0.14, 0.680, -0.02,  -8, (8, 8, 10), (8, -6, -4), (6, -8, -4), (4, -6, 9),
         make_foot(0.11, 0.0, 0.06, 0, 12, 0), make_foot(-0.11, 0.0, -0.06, 10, -10, -8),
         (0.08, 0.10, 0.25), (-0.18, 0.02, 0.22), 34, -12, 16, 12, "heart_cup", "open_grace", 0.58, 0.6, "S03_SmallHeart"),
        (29.2, "lyric",   0.08, 0.696,  0.06,  12, (2, 12, 12), (-4, -8, -6), (-7, -12, -5), (-3, -10, -8),
         make_foot(0.12, 0.0, 0.02, 0, 12, 0), make_foot(-0.12, 0.02, -0.06, 18, -12, -12),
         (0.24, 0.18, 0.26), (-0.32, 0.22, 0.20), -18, 18, -8, 14, "cheek_frame", "open_grace", 0.56, 0.0, "S03_MyWay1"),
        (31.0, "snappy",  0.18, 0.686,  0.12,  18, (6, 16, 14), (2, -12, -6), (-4, -14, -7), (-2, -14, 10),
         make_foot(0.13, 0.0, 0.10, 0, 14, 0), make_foot(-0.11, 0.0, -0.08, 12, -10, -8),
         (0.36, 0.16, 0.26), (-0.14, 0.14, 0.24), -24, 30, -10, 12, "finger_point", "cheek_frame", 0.64, 0.0, "S03_MyWay2"),
        (32.8, "lyric",   0.00, 0.700,  0.04,   0, (2, 0, 0), (-2, 4, 0), (-4, 6, 3), (0, -4, -6),
         make_foot(0.10, 0.0, 0.04, 0, 10, 0), make_foot(-0.10, 0.0, -0.04, 0, -10, 0),
         (0.20, 0.06, 0.28), (-0.20, 0.06, 0.28), 24, -24, 10, 10, "ribbon_pinch", "ribbon_pinch", 0.50, 0.0, "S03_Out"),
    ]
    for row in v1_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=v1_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=0.70,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S04 (33.0 – 45.0s) VERSE 1B & PRE-CHORUS 1 · 「交换戒指…到此为止」
    # Theatrical contractions, crisp stop-and-hold hit, reverse body wave build
    # =========================================================================
    p1_seq = [
        (34.6, "lyric",  -0.16, 0.692,  0.14, -18, (4, -12, -10), (4, 10, 6), (-4, 14, 5), (2, 16, -6),
         make_foot(0.10, 0.0, -0.06, 12, 10, -8), make_foot(-0.12, 0.0, 0.12, 0, -14, 0),
         (0.10, 0.08, 0.34), (-0.02, 0.12, 0.28), 38, -24, 12, 14, "ribbon_pinch", "open_grace", 0.45, 0.0, "S04_RingGesture"),
        (36.4, "lyric",  -0.24, 0.684,  0.10, -24, (6, -10, -12), (8, 12, 8), (6, 14, 6), (8, 18, 6),
         make_foot(0.12, 0.0, -0.08, 14, 10, -8), make_foot(-0.12, 0.0, 0.10, 0, -12, 0),
         (0.22, 0.12, 0.30), (-0.18, 0.14, 0.26), 28, -20, 18, 18, "open_grace", "ribbon_pinch", 0.40, 0.0, "S04_KissHand"),
        (38.0, "snappy", -0.08, 0.668, -0.04,  18, (10, 16, 12), (12, -14, -6), (12, -16, -8), (-4, -18, -8),
         make_foot(0.16, 0.0, 0.12, 0, 16, 0), make_foot(-0.16, 0.0, -0.14, 16, -14, -10),
         (0.32, 0.06, 0.22), (-0.34, -0.06, 0.12), -30, 32, -14, -12, "fist_bloom", "fist_bloom", 0.35, 0.0, "S04_ContractionHit"),
        (39.4, "snappy", -0.08, 0.672, -0.04,  18, (10, 16, 12), (12, -14, -6), (12, -16, -8), (-2, -16, -6),
         make_foot(0.16, 0.0, 0.12, 0, 16, 0), make_foot(-0.16, 0.0, -0.14, 16, -14, -10),
         (0.32, 0.06, 0.22), (-0.34, -0.06, 0.12), -30, 32, -14, -12, "fist_bloom", "fist_bloom", 0.18, 0.0, "S04_HoldHit"),
        (41.2, "lyric",   0.14, 0.658, -0.10,  26, (14, 12, 10), (14, -10, -8), (8, -12, -6), (10, -10, 8),
         make_foot(0.18, 0.0, 0.16, 0, 16, 0), make_foot(-0.14, 0.0, -0.22, 22, -12, -14),
         (0.18, -0.08, 0.26), (-0.18, -0.08, 0.26), 24, -24, 16, 16, "heart_cup", "heart_cup", 0.55, -1.0, "S04_RevWaveDown"),
        (43.2, "whip",    0.04, 0.720,  0.04,   6, (-2, -8, -8), (-8, 6, 4), (-14, 10, 5), (-10, 6, -6),
         make_foot(0.11, 0.0, 0.04, 0, 10, 0), make_foot(-0.11, 0.0, -0.06, 18, -10, -12),
         (0.38, 0.30, 0.18), (-0.38, 0.30, 0.18), -32, 32, -16, -16, "sky_reach", "sky_reach", 0.78, -0.8, "S04_RevWaveUp"),
        (44.8, "snappy", -0.04, 0.664,  0.00, -14, (10, -14, -12), (8, 12, 6), (4, 14, 6), (-2, 10, -8),
         make_foot(0.16, 0.0, -0.08, 12, 12, -8), make_foot(-0.15, 0.0, 0.10, 0, -14, 0),
         (0.30, -0.02, 0.18), (-0.28, -0.02, 0.26), 22, -22, 12, 12, "fist_bloom", "fist_bloom", 0.85, 0.0, "S04_ChorusLaunch"),
    ]
    for row in p1_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=v1_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=0.72,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S05 (45.0 – 68.0s) CHORUS 1A · 「任我飞奔吧迎着烈日和飞沙」
    # Sweeping chassé travel, attitude rear-leg lift, 360° Passé Pirouette!
    # =========================================================================
    c1_yaw = 360.0
    c1_seq = [
        # Sweeping chassé to stage-left (+X)
        (46.2, "bounce",  0.26, 0.724,  0.14,  24, (-4, 16, 14), (-8, -12, -8), (-14, -18, -8), (-8, -18, 9),
         make_foot(0.14, 0.0, 0.14, 0, 16, 0), make_foot(-0.14, 0.15, -0.22, 42, -16, -24),
         (0.40, 0.34, 0.24), (-0.36, -0.02, -0.08), -28, 22, -16, 14, "sky_reach", "wind_trail", 0.88, 0.0, "S05_FlyRunL"),
        (48.0, "bounce",  0.38, 0.680,  0.24,  34, (6, 18, 16), (2, -14, -8), (-6, -16, -9), (-2, -24, 10),
         make_foot(0.16, 0.0, 0.12, 0, 18, 0), make_foot(-0.14, 0.02, -0.10, 20, -14, -12),
         (0.36, 0.26, 0.28), (-0.28, 0.14, 0.22), -20, 26, -10, 12, "open_grace", "sky_reach", 0.92, 0.0, "S05_WideOpenL"),
        # Sweep back across stage toward stage-right (-X)
        (49.8, "bounce",  0.04, 0.674,  0.12,  -4, (8, -12, -12), (6, 10, 6), (-2, 12, 6), (2, 8, -8),
         make_foot(0.14, 0.0, 0.04, 0, 14, 0), make_foot(-0.14, 0.0, 0.04, 0, -14, 0),
         (0.16, 0.04, 0.32), (-0.36, 0.20, 0.16), 24, -22, 14, -10, "wind_trail", "sky_reach", 0.95, 0.0, "S05_CrossCenter"),
        (51.6, "bounce", -0.32, 0.722,  0.18, -28, (-4, -18, -15), (-8, 14, 8), (-15, 18, 9), (-8, 20, -10),
         make_foot(0.14, 0.16, -0.22, 42, 16, -24), make_foot(-0.14, 0.0, 0.14, 0, -16, 0),
         (0.36, -0.02, -0.08), (-0.40, 0.34, 0.24), -22, 28, 14, -16, "wind_trail", "sky_reach", 0.92, 0.0, "S05_FlyRunR"),
        (53.4, "snappy", -0.38, 0.668,  0.06, -34, (10, -16, -14), (8, 12, 7), (4, 14, 8), (-2, 24, 8),
         make_foot(0.16, 0.0, -0.10, 16, 14, -10), make_foot(-0.16, 0.0, 0.12, 0, -16, 0),
         (0.30, 0.10, 0.24), (-0.34, 0.22, 0.28), 20, -26, 10, -10, "cheek_frame", "finger_point", 0.90, 0.0, "S05_SassyR"),
        # Pirouette prep -> 360° Passé Pirouette!
        (54.8, "snappy", -0.10, 0.654, -0.02,   0, (8, -14, -8), (6, 14, 4), (2, 16, 4), (0, 8, -4),
         make_foot(0.13, 0.0, 0.14, 0, 14, 0), make_foot(-0.11, 0.0, -0.16, 18, -14, -12),
         (0.28, -0.06, 0.26), (-0.18, 0.04, 0.30), 26, -26, 14, 14, "open_grace", "open_grace", 0.30, 0.0, "S05_PirPrep"),
        (56.0, "whip",    0.04, 0.744,  0.02, 180, (-2, 4, 0), (-6, 0, 0), (-10, 0, 0), (-2, 0, 0),
         make_foot(0.06, 0.01, 0.0, 26, 10, -20), make_foot(-0.08, 0.32, 0.10, 54, -18, -28),
         (0.18, 0.10, 0.28), (-0.18, 0.10, 0.28), 32, -32, 12, 12, "ribbon_pinch", "ribbon_pinch", 0.08, 0.0, "S05_PirouetteMid"),
        (57.2, "whip",    0.10, 0.740,  0.04, 360, (-2, 6, 0), (-6, -4, 0), (-12, -6, 0), (-4, 0, 0),
         make_foot(0.06, 0.01, 0.0, 26, 10, -20), make_foot(-0.08, 0.30, 0.12, 52, -16, -26),
         (0.22, 0.24, 0.26), (-0.22, 0.24, 0.26), -18, 18, -8, -8, "sky_reach", "sky_reach", 0.10, 0.0, "S05_PirouetteEnd"),
        # Melt out of turn into low-to-sky sweeping arc
        (59.0, "lyric",   0.22, 0.658, -0.06,  20, (12, 14, 14), (12, -12, -8), (8, -14, -8), (6, -12, 8),
         make_foot(0.16, 0.0, 0.10, 0, 16, 0), make_foot(-0.14, 0.0, -0.14, 18, -12, -12),
         (0.24, -0.16, 0.28), (-0.36, -0.10, 0.16), 28, -20, 16, 16, "wind_trail", "wind_trail", 0.78, 0.0, "S05_LandLow"),
        (61.0, "bounce",  0.06, 0.718,  0.14,  -6, (-4, -10, -10), (-8, 10, 6), (-14, 14, 7), (-10, 10, -8),
         make_foot(0.12, 0.0, 0.06, 0, 14, 0), make_foot(-0.12, 0.04, -0.10, 24, -12, -14),
         (0.38, 0.34, 0.20), (-0.32, 0.26, 0.24), -28, 28, -16, -12, "sky_reach", "sky_reach", 0.85, 0.0, "S05_SoarUp"),
        # Pass through crowd / world wave
        (63.0, "bounce", -0.18, 0.684,  0.22, -20, (6, -16, -14), (2, 12, 8), (-5, 16, 8), (-2, 16, -9),
         make_foot(0.12, 0.02, -0.06, 18, 12, -12), make_foot(-0.14, 0.0, 0.14, 0, -16, 0),
         (0.30, 0.18, 0.28), (-0.38, 0.10, 0.22), -16, 22, -8, 14, "open_grace", "finger_point", 0.90, 0.8, "S05_WaveOut"),
        (65.4, "lyric",   0.04, 0.698,  0.12,   8, (4, 12, 12), (-2, -8, -6), (-8, -10, -6), (-4, -8, 8),
         make_foot(0.12, 0.0, 0.06, 0, 12, 0), make_foot(-0.12, 0.0, -0.04, 8, -10, -6),
         (0.38, 0.24, 0.22), (-0.12, 0.10, 0.24), -24, 34, -12, 16, "sky_reach", "heart_cup", 0.86, 0.0, "S05_ReachHeart"),
        (67.8, "snappy", -0.06, 0.670,  0.04, -12, (8, -10, -10), (4, 8, 5), (-2, 10, 5), (0, 8, -6),
         make_foot(0.14, 0.0, 0.06, 0, 14, 0), make_foot(-0.14, 0.0, -0.04, 10, -12, -6),
         (0.28, 0.04, 0.26), (-0.28, 0.04, 0.26), 22, -22, 12, 12, "open_grace", "open_grace", 0.88, 0.0, "S05_ToC1B"),
    ]
    for row in c1_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=c1_yaw + dyaw + (360.0 if t >= 59.0 else 0.0),
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2],
          spot_cam=1.0 if (55.2 <= t <= 57.5) else 0.72,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S06 (68.0 – 84.0s) CHORUS 1B · 「天大地大任我出发随风去啊」
    # Joyful idol hop, grapevine cross-steps, wide horizon arch, 80–84s climax
    # =========================================================================
    c1b_yaw = 720.0
    c1b_seq = [
        # Joyful hop accent!
        (69.2, "bounce",  0.14, 0.772,  0.14,  18, (-6, 12, 10), (-10, -10, -6), (-16, -12, -8), (-10, -14, 10),
         make_foot(0.11, 0.14, 0.08, 42, 16, -24), make_foot(-0.14, 0.10, -0.14, 38, -16, -20),
         (0.40, 0.36, 0.20), (-0.36, 0.28, 0.22), -26, 26, -16, -14, "sky_reach", "sky_reach", 0.90, 0.0, "S06_JoyHop"),
        (70.4, "snappy",  0.22, 0.662,  0.18,  22, (8, 16, 14), (6, -12, -7), (0, -14, -7), (-2, -16, 8),
         make_foot(0.16, 0.0, 0.10, 0, 16, 0), make_foot(-0.16, 0.0, -0.06, 0, -14, 0),
         (0.36, 0.18, 0.28), (-0.32, -0.02, 0.24), -18, 22, 10, 12, "open_grace", "wind_trail", 0.92, 0.0, "S06_HopLand"),
        # Grapevine cross-step to stage-right (-X)
        (72.0, "bounce",  0.02, 0.692,  0.08, -10, (4, -14, -10), (2, 12, 5), (-4, 14, 5), (0, 12, -7),
         make_foot(0.10, 0.0, 0.06, 0, 12, 0), make_foot(0.06, 0.02, -0.14, 16, 10, -10),  # cross behind!
         (0.30, 0.24, 0.24), (-0.38, 0.12, 0.20), -20, 20, -10, 12, "ribbon_pinch", "open_grace", 0.88, 0.0, "S06_GrapeCross"),
        (73.8, "bounce", -0.28, 0.680,  0.16, -26, (6, -18, -16), (2, 14, 8), (-6, 18, 8), (-4, 22, -10),
         make_foot(0.15, 0.03, -0.08, 22, 14, -14), make_foot(-0.15, 0.0, 0.12, 0, -18, 0),
         (0.28, -0.04, 0.22), (-0.40, 0.30, 0.24), 24, -26, 14, -14, "wind_trail", "sky_reach", 0.92, 0.0, "S06_GrapeOutR"),
        # Wide figure-8 wind arm sweeps
        (75.6, "lyric",  -0.12, 0.708,  0.22,  -6, (-2, 8, 12), (-8, -8, -8), (-14, -12, -8), (-8, -8, 10),
         make_foot(0.12, 0.0, 0.08, 0, 12, 0), make_foot(-0.12, 0.0, -0.06, 10, -10, -6),
         (0.38, 0.30, 0.26), (-0.24, 0.28, 0.30), -28, 20, -14, -12, "sky_reach", "open_grace", 0.86, 0.5, "S06_WindSweep1"),
        (77.4, "lyric",   0.18, 0.692,  0.24,  18, (4, 14, 14), (2, -12, -7), (-6, -14, -8), (-4, -14, -9),
         make_foot(0.14, 0.0, 0.12, 0, 14, 0), make_foot(-0.12, 0.02, -0.10, 20, -12, -12),
         (0.34, 0.08, 0.32), (-0.38, 0.26, 0.18), -16, -20, 10, -14, "wind_trail", "sky_reach", 0.90, 0.0, "S06_WindSweep2"),
        # Climax 80-84s: sustained relevé radiant reach!
        (79.6, "whip",    0.04, 0.660,  0.04,   0, (10, -10, -8), (8, 8, 4), (4, 10, 4), (4, 4, -4),
         make_foot(0.12, 0.0, 0.08, 0, 12, 0), make_foot(-0.12, 0.0, -0.08, 12, -12, -8),
         (0.14, 0.02, 0.28), (-0.14, 0.02, 0.28), 28, -28, 16, 16, "fist_bloom", "fist_bloom", 0.55, 0.0, "S06_PeakDip"),
        (81.6, "snappy",  0.00, 0.742,  0.14,  10, (-6, 10, 8), (-10, -10, -6), (-18, -12, -7), (-12, -8, 9),
         make_foot(0.08, 0.01, 0.04, 24, 12, -18), make_foot(-0.09, 0.02, -0.04, 24, -12, -18),
         (0.34, 0.38, 0.20), (-0.38, 0.28, 0.26), -30, 30, -18, -12, "sky_reach", "sky_reach", 0.45, 0.0, "S06_PeakReleve"),
        (83.6, "lyric",   0.00, 0.696,  0.06,  -8, (4, -10, -10), (0, 8, 6), (-6, 10, 6), (-2, 10, -8),
         make_foot(0.12, 0.0, 0.04, 0, 12, 0), make_foot(-0.12, 0.0, -0.04, 0, -12, 0),
         (0.34, 0.14, 0.26), (-0.28, 0.06, 0.24), -20, 22, 10, 12, "open_grace", "open_grace", 0.76, 0.0, "S06_PeakOut"),
    ]
    for row in c1b_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=c1b_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=0.78,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S07 (84.0 – 98.0s) DANCE BREAK · 自由律动间奏
    # Kick-Ball-Change, Rond de Jambe, 4-beat Isolation Pop, Forward Body Wave
    # =========================================================================
    db_yaw = 720.0
    db_seq = [
        # Kick-Ball-Change (Left kick forward-diagonal!)
        (85.0, "snappy", -0.10, 0.708, -0.02, -16, (-4, -14, -12), (-6, 12, 6), (-8, 16, 6), (-2, 16, -8),
         make_foot(0.16, 0.24, 0.34, -22, 16, 12), make_foot(-0.10, 0.0, -0.04, 0, -14, 0),
         (0.32, 0.16, 0.24), (-0.36, 0.04, 0.12), -24, 24, -10, 12, "finger_point", "wind_trail", 0.70, 0.0, "S07_KickL"),
        (85.8, "snappy",  0.04, 0.684,  0.06,  10, (6, 12, 10), (4, -10, -5), (-2, -12, -5), (0, -8, 6),
         make_foot(0.12, 0.01, -0.06, 20, 12, -12), make_foot(-0.13, 0.0, 0.10, 0, -12, 0),
         (0.28, -0.04, 0.20), (-0.28, 0.18, 0.26), 20, -22, 12, -10, "open_grace", "open_grace", 0.80, 0.0, "S07_BallChange"),
        # Rond de Jambe floor sweep (Right leg sweeps forward -> side -> back!)
        (87.0, "lyric",   0.18, 0.696,  0.08,  18, (2, 14, 14), (-2, -12, -6), (-6, -14, -7), (-4, -14, 9),
         make_foot(0.10, 0.0, 0.04, 0, 12, 0), make_foot(-0.14, 0.02, 0.28, 30, -16, -18),
         (0.36, 0.24, 0.22), (-0.26, 0.04, 0.28), -20, 26, -12, 14, "sky_reach", "ribbon_pinch", 0.60, 0.0, "S07_RondFwd"),
        (88.2, "lyric",   0.22, 0.700,  0.02,  24, (2, 18, 12), (-4, -14, -8), (-8, -16, -8), (-2, -20, -8),
         make_foot(0.10, 0.0, 0.04, 0, 14, 0), make_foot(-0.34, 0.04, 0.02, 34, -28, -20),
         (0.38, 0.26, 0.16), (-0.38, 0.12, 0.10), -24, 24, -12, -12, "open_grace", "wind_trail", 0.55, 0.0, "S07_RondSide"),
        (89.4, "lyric",   0.16, 0.688, -0.04,  14, (6, 10, 8), (0, -8, -4), (-10, -10, -5), (-6, -12, 8),
         make_foot(0.10, 0.0, 0.04, 0, 12, 0), make_foot(-0.16, 0.06, -0.24, 38, -18, -22),
         (0.34, 0.30, 0.24), (-0.28, -0.08, -0.06), -22, 22, -12, 14, "sky_reach", "wind_trail", 0.55, 0.0, "S07_RondBack"),
        # 4-Beat Sharp Isolation Sequence (Head -> Shoulder -> Chest -> Hip!)
        (90.6, "snappy",  0.00, 0.692,  0.02,   0, (2, 0, 0), (0, 0, 0), (0, 0, 0), (-6, 22, -14),
         make_foot(0.13, 0.0, 0.04, 0, 12, 0), make_foot(-0.13, 0.0, -0.04, 0, -12, 0),
         (0.28, 0.04, 0.24), (-0.28, 0.04, 0.24), 20, -20, 10, 10, "cheek_frame", "open_grace", 0.25, 0.0, "S07_IsoHead"),
        (91.4, "snappy",  0.00, 0.688,  0.02,   0, (2, -4, -4), (0, 8, 6), (-2, 16, 12), (2, -14, 8),
         make_foot(0.13, 0.0, 0.04, 0, 12, 0), make_foot(-0.13, 0.0, -0.04, 0, -12, 0),
         (0.34, 0.20, 0.26), (-0.24, -0.06, 0.22), -24, 24, -12, 12, "finger_point", "fist_bloom", 0.25, 0.0, "S07_IsoChest"),
        (92.2, "snappy", -0.10, 0.680,  0.04, -10, (6, -20, -18), (-4, 18, 12), (-4, 14, 10), (0, 12, -8),
         make_foot(0.14, 0.0, 0.06, 0, 14, 0), make_foot(-0.12, 0.0, -0.04, 0, -12, 0),
         (0.24, -0.06, 0.22), (-0.36, 0.16, 0.26), 24, -22, 12, -12, "open_grace", "finger_point", 0.30, 0.0, "S07_IsoHipL"),
        (93.0, "snappy",  0.10, 0.680,  0.04,  10, (6, 20, 18), (-4, -18, -12), (-4, -14, -10), (0, -12, 8),
         make_foot(0.12, 0.0, -0.04, 0, 12, 0), make_foot(-0.14, 0.0, 0.06, 0, -14, 0),
         (0.36, 0.16, 0.26), (-0.24, -0.06, 0.22), -22, 24, -12, 12, "finger_point", "open_grace", 0.30, 0.0, "S07_IsoHipR"),
        # Fluid forward body wave down into lunge -> spring turn back to center!
        (94.8, "lyric",  -0.16, 0.646,  0.12, -14, (14, -10, -8), (14, 8, 6), (12, 10, 6), (10, 12, -6),
         make_foot(0.16, 0.0, 0.18, 0, 16, 0), make_foot(-0.15, 0.0, -0.18, 22, -14, -14),
         (0.20, -0.16, 0.28), (-0.20, -0.12, 0.26), 26, -26, 16, 16, "wind_trail", "wind_trail", 0.55, 1.0, "S07_FwdWaveLow"),
        (96.4, "whip",    0.00, 0.738,  0.04, 180, (-2, 0, 0), (-6, 0, 0), (-12, 0, 0), (-4, 0, 0),
         make_foot(0.06, 0.01, 0.0, 24, 10, -18), make_foot(-0.08, 0.26, 0.10, 48, -16, -24),
         (0.22, 0.22, 0.24), (-0.22, 0.22, 0.24), -18, 18, -10, -10, "ribbon_pinch", "ribbon_pinch", 0.12, 0.0, "S07_SpringTurn"),
        (97.8, "whip",   -0.06, 0.696,  0.02, 360, (4, -8, -8), (0, 6, 4), (-6, 8, 4), (-2, 6, -6),
         make_foot(0.12, 0.0, 0.04, 0, 12, 0), make_foot(-0.12, 0.0, -0.04, 0, -12, 0),
         (0.32, 0.12, 0.26), (-0.26, 0.02, 0.24), -20, 22, -10, 10, "open_grace", "open_grace", 0.60, 0.0, "S07_Out"),
    ]
    for row in db_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=db_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2],
          spot_cam=1.0 if "Spring" in tag else 0.72,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S08 (98.0 – 122.0s) VERSE 2 & PRE-CHORUS 2 · 「背对命运…转身对峙 / 孤注一掷」
    # Dramatic 180° turn away, over-shoulder glance, whip back, sharp jazz slashes
    # =========================================================================
    v2_yaw = 1080.0
    v2_seq = [
        # Turn 180° AWAY from camera!
        (100.0, "whip",  -0.18, 0.692, -0.06, 172, (4, -12, -10), (-2, 16, 6), (-8, 22, 8), (-4, 52, -8),
         make_foot(0.11, 0.0, 0.08, 0, 12, 0), make_foot(-0.12, 0.02, -0.08, 18, -10, -12),
         (0.28, -0.04, 0.14), (-0.34, 0.18, 0.24), 24, -22, 12, -10, "wind_trail", "open_grace", 0.35, 0.0, "S08_BackToFate"),
        (102.6, "lyric", -0.22, 0.696, -0.08, 186, (3, -8, -12), (-3, 18, 8), (-8, 26, 8), (-6, 58, -10),
         make_foot(0.12, 0.0, 0.06, 0, 12, 0), make_foot(-0.12, 0.025, -0.10, 20, -12, -12),
         (0.10, 0.12, 0.22), (-0.32, 0.22, 0.22), 34, -20, 16, -12, "heart_cup", "ribbon_pinch", 0.28, 0.0, "S08_OverShoulder"),
        # Whip 180° back to front to CONFRONT fate!
        (104.8, "whip",   0.04, 0.674,  0.14, 360, (8, 14, 10), (4, -12, -6), (-6, -14, -6), (-4, -8, 6),
         make_foot(0.16, 0.0, 0.14, 0, 16, 0), make_foot(-0.16, 0.0, -0.12, 14, -14, -10),
         (0.36, 0.20, 0.28), (-0.32, 0.04, 0.26), -26, 26, -12, 12, "finger_point", "fist_bloom", 0.55, 0.0, "S08_ConfrontFront"),
        (106.8, "snappy", 0.04, 0.678,  0.14, 368, (8, 14, 12), (4, -12, -6), (-4, -14, -6), (-2, -12, 8),
         make_foot(0.16, 0.0, 0.14, 0, 16, 0), make_foot(-0.16, 0.0, -0.12, 14, -14, -10),
         (0.36, 0.20, 0.28), (-0.32, 0.04, 0.26), -26, 26, -12, 12, "finger_point", "fist_bloom", 0.22, 0.0, "S08_HoldConfront"),
        # Sharp asymmetric jazz slashes ("理智 固执 赤子 疯子")
        (109.0, "snappy", 0.22, 0.684,  0.10, 382, (6, 18, 14), (2, -14, -7), (-6, -18, -8), (-4, -20, -8),
         make_foot(0.15, 0.0, 0.12, 0, 16, 0), make_foot(-0.12, 0.0, -0.08, 10, -12, -6),
         (0.38, 0.30, 0.22), (-0.20, -0.04, 0.24), -28, 30, -14, 14, "sky_reach", "fist_bloom", 0.72, 0.0, "S08_Slash1"),
        (111.0, "snappy", -0.16, 0.680, 0.14, 340, (6, -18, -14), (4, 14, 7), (-4, 18, 8), (-2, 22, 8),
         make_foot(0.12, 0.0, -0.08, 10, 12, -6), make_foot(-0.15, 0.0, 0.12, 0, -16, 0),
         (0.20, -0.04, 0.24), (-0.38, 0.30, 0.22), 30, -28, 14, -14, "fist_bloom", "sky_reach", 0.76, 0.0, "S08_Slash2"),
        # Syncopated heel-toe taps & rising energy
        (113.2, "bounce", 0.12, 0.674,  0.04, 372, (8, 14, 14), (6, -10, -6), (0, -12, -6), (2, -12, 8),
         make_foot(0.14, 0.0, 0.04, 0, 14, 0), make_foot(-0.16, 0.02, 0.16, -16, -14, 10),  # heel tap!
         (0.28, 0.08, 0.28), (-0.34, 0.22, 0.24), 22, -24, 12, -12, "open_grace", "finger_point", 0.80, 0.0, "S08_HeelTapL"),
        (115.6, "bounce", -0.12, 0.674, 0.08, 346, (8, -14, -14), (6, 10, 6), (0, 12, 6), (2, 12, -8),
         make_foot(0.16, 0.02, 0.16, -16, 14, 10), make_foot(-0.14, 0.0, 0.04, 0, -14, 0),
         (0.34, 0.22, 0.24), (-0.28, 0.08, 0.28), -24, 22, -12, 12, "finger_point", "open_grace", 0.84, 0.0, "S08_HeelTapR"),
        # "孤注一掷" build into 120-122s climax drop
        (118.0, "whip",   0.00, 0.654, -0.04, 360, (12, -8, -8), (12, 8, 4), (10, 8, 4), (8, 4, -6),
         make_foot(0.16, 0.0, 0.10, 0, 16, 0), make_foot(-0.16, 0.0, -0.10, 14, -14, -10),
         (0.12, -0.06, 0.26), (-0.12, -0.06, 0.26), 34, -34, 18, 18, "fist_bloom", "fist_bloom", 0.85, -1.0, "S08_AllInDip"),
        (120.4, "snappy", 0.00, 0.738,  0.14, 360, (-6, 8, 8), (-10, -8, -6), (-18, -10, -7), (-10, -6, 8),
         make_foot(0.10, 0.01, 0.06, 22, 12, -16), make_foot(-0.10, 0.02, -0.06, 22, -12, -16),
         (0.38, 0.36, 0.22), (-0.38, 0.36, 0.22), -32, 32, -18, -18, "sky_reach", "sky_reach", 0.70, 0.0, "S08_AllInPeak"),
        (122.0, "lyric",  0.00, 0.700,  0.06, 352, (4, -4, -6), (2, 4, 4), (-2, 6, 4), (4, 6, -7),
         make_foot(0.10, 0.0, 0.02, 0, 10, 0), make_foot(-0.10, 0.0, -0.04, 0, -10, 0),
         (0.16, 0.08, 0.24), (-0.26, 0.02, 0.20), 28, -20, 14, 12, "heart_cup", "wind_trail", 0.22, 0.0, "S08_DropIntoBridge"),
    ]
    for row in v2_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        spot = 0.0 if (100.0 <= t <= 103.5) else 0.78
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=v2_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=spot,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S09 (122.0 – 136.0s) BRIDGE · 静谧独白与积蓄
    # Mirrors sharp energy drop at 122s -> tender heart sway -> rising relevé swell
    # =========================================================================
    br_yaw = 1440.0
    br_seq = [
        (124.2, "lyric", -0.10, 0.706, -0.02, -16, (3, -6, -9), (2, 6, 5), (-4, 10, 6), (6, 12, -9),
         make_foot(0.09, 0.0, -0.04, 0, 10, 0), make_foot(-0.11, 0.02, 0.10, 20, -12, -12),
         (0.04, 0.10, 0.22), (-0.28, -0.08, 0.14), 38, -22, 16, 12, "heart_cup", "wind_trail", 0.14, 0.0, "S09_BridgeStill"),
        (126.8, "lyric",  0.08, 0.708,  0.02,  14, (2, 8, 10), (-2, -8, -5), (-7, -10, -6), (-2, -10, 10),
         make_foot(0.11, 0.015, 0.08, 16, 12, -10), make_foot(-0.09, 0.0, -0.04, 0, -10, 0),
         (0.10, 0.16, 0.22), (-0.34, 0.18, 0.20), 34, -20, 18, -10, "cheek_frame", "open_grace", 0.18, 0.0, "S09_FingerTrace"),
        (129.6, "lyric",  0.02, 0.678, -0.04,   0, (10, 0, 6), (10, -4, -4), (4, -6, -4), (6, 0, -6),
         make_foot(0.12, 0.0, 0.06, 0, 12, 0), make_foot(-0.12, 0.0, -0.08, 12, -10, -8),
         (0.24, -0.04, 0.26), (-0.24, -0.04, 0.26), 24, -24, 14, 14, "ribbon_pinch", "ribbon_pinch", 0.26, -0.8, "S09_LiquidRoll"),
        (132.4, "lyric", -0.08, 0.718,  0.06, -12, (-2, -8, -8), (-6, 8, 4), (-12, 10, 5), (-8, 8, -6),
         make_foot(0.10, 0.0, 0.02, 0, 10, 0), make_foot(-0.12, 0.02, -0.08, 18, -12, -12),
         (0.36, 0.24, 0.22), (-0.36, 0.24, 0.22), -24, 24, -12, -12, "open_grace", "open_grace", 0.38, 0.0, "S09_SwellExpand"),
        (134.8, "whip",   0.00, 0.736,  0.10,   0, (-4, 0, 0), (-10, 0, 0), (-16, 0, 0), (-12, 0, 0),
         make_foot(0.08, 0.01, 0.02, 22, 10, -16), make_foot(-0.08, 0.01, -0.02, 22, -10, -16),
         (0.38, 0.34, 0.20), (-0.38, 0.34, 0.20), -30, 30, -16, -16, "sky_reach", "sky_reach", 0.50, -0.6, "S09_RiseReleve"),
    ]
    for row in br_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=br_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=0.68,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S10 (136.0 – 162.0s) FINAL CHORUS · 「高山上的花…野蛮生长 / 随风去啊」
    # Blooming flower spiral, leap/hop, double turn combo, 158-160s dip -> 160-162s climax!
    # =========================================================================
    fc_yaw = 1440.0
    fc_seq = [
        # Low crouch-to-sky blooming flower spiral!
        (136.8, "snappy", 0.00, 0.626, -0.02, -18, (18, -14, -10), (18, 12, 6), (14, 16, 6), (12, 14, -6),
         make_foot(0.16, 0.0, 0.14, 0, 16, 0), make_foot(-0.16, 0.0, -0.14, 22, -14, -14),
         (0.14, -0.12, 0.28), (-0.14, -0.12, 0.28), 32, -32, 18, 18, "ribbon_pinch", "ribbon_pinch", 0.40, 0.0, "S10_FlowerSeed"),
        (138.8, "whip",   0.18, 0.736,  0.14,  18, (-4, 16, 12), (-10, -14, -8), (-16, -16, -8), (-10, -14, 10),
         make_foot(0.12, 0.01, 0.06, 22, 14, -16), make_foot(-0.14, 0.08, -0.14, 34, -14, -18),
         (0.38, 0.36, 0.22), (-0.36, 0.30, 0.20), -32, 32, -18, -16, "sky_reach", "sky_reach", 0.90, -0.8, "S10_FlowerBloom"),
        # Joyful diagonal chassé + leap!
        (140.8, "bounce", -0.28, 0.684, 0.20, -24, (6, -18, -16), (2, 14, 8), (-6, 16, 9), (-2, 20, -9),
         make_foot(0.12, 0.02, -0.08, 20, 14, -12), make_foot(-0.15, 0.0, 0.14, 0, -16, 0),
         (0.30, 0.10, 0.24), (-0.40, 0.26, 0.24), 22, -26, 12, -14, "wind_trail", "sky_reach", 0.96, 0.0, "S10_WildRunR"),
        (142.4, "bounce", 0.04, 0.782,  0.12,  12, (-6, 10, 8), (-10, -8, -6), (-16, -10, -6), (-10, -8, 8),
         make_foot(0.14, 0.18, 0.18, 44, 16, -24), make_foot(-0.14, 0.14, -0.20, 42, -16, -22),
         (0.40, 0.36, 0.22), (-0.40, 0.28, 0.18), -28, 28, -16, -12, "sky_reach", "open_grace", 0.95, 0.0, "S10_GrandLeap"),
        (143.6, "snappy", 0.22, 0.660,  0.18,  26, (10, 18, 16), (6, -14, -8), (0, -16, -8), (-2, -18, 8),
         make_foot(0.16, 0.0, 0.12, 0, 16, 0), make_foot(-0.16, 0.0, -0.10, 12, -14, -8),
         (0.36, 0.18, 0.28), (-0.34, -0.02, 0.22), -20, 24, 10, 12, "open_grace", "wind_trail", 0.95, 0.0, "S10_LeapLand"),
        # Double-beat energetic pirouette combo!
        (145.0, "snappy", 0.04, 0.654,  0.00,   0, (8, -12, -8), (6, 12, 4), (2, 14, 4), (0, 6, -4),
         make_foot(0.13, 0.0, 0.12, 0, 14, 0), make_foot(-0.11, 0.0, -0.14, 16, -14, -10),
         (0.28, -0.04, 0.26), (-0.18, 0.04, 0.28), 26, -26, 14, 14, "open_grace", "open_grace", 0.25, 0.0, "S10_PirPrep"),
        (146.1, "whip",   0.00, 0.744,  0.02, 180, (-2, 4, 0), (-6, 0, 0), (-12, 0, 0), (-2, 0, 0),
         make_foot(0.06, 0.01, 0.0, 26, 10, -20), make_foot(-0.08, 0.32, 0.10, 54, -18, -28),
         (0.18, 0.12, 0.28), (-0.18, 0.12, 0.28), 32, -32, 12, 12, "ribbon_pinch", "ribbon_pinch", 0.08, 0.0, "S10_Pir1Mid"),
        (147.2, "whip",   0.00, 0.744,  0.04, 360, (-2, 4, 0), (-6, 0, 0), (-12, 0, 0), (-4, 0, 0),
         make_foot(0.06, 0.01, 0.0, 26, 10, -20), make_foot(-0.08, 0.30, 0.12, 52, -16, -26),
         (0.22, 0.24, 0.26), (-0.22, 0.24, 0.26), -18, 18, -10, -10, "sky_reach", "sky_reach", 0.08, 0.0, "S10_Pir1End"),
        (148.6, "whip",  -0.14, 0.740,  0.08, 720, (-2, -4, 0), (-6, 4, 0), (-12, 6, 0), (-4, 0, 0),
         make_foot(0.06, 0.01, 0.0, 24, 10, -18), make_foot(-0.08, 0.26, 0.12, 48, -16, -24),
         (0.36, 0.32, 0.20), (-0.36, 0.24, 0.24), -26, 26, -14, -12, "sky_reach", "open_grace", 0.15, 0.0, "S10_Pir2End"),
        # Energetic asymmetric star waves!
        (150.6, "bounce", -0.32, 0.680, 0.22, 696, (6, -18, -16), (2, 14, 8), (-6, 18, 9), (-4, 22, -10),
         make_foot(0.14, 0.02, -0.08, 20, 14, -12), make_foot(-0.15, 0.0, 0.14, 0, -16, 0),
         (0.34, 0.24, 0.26), (-0.38, 0.34, 0.22), -20, -28, -10, -16, "open_grace", "sky_reach", 0.98, 0.0, "S10_StarWaveL"),
        (152.6, "bounce",  0.30, 0.682, 0.22, 744, (6, 18, 16), (2, -14, -8), (-6, -18, -9), (-4, -22, 10),
         make_foot(0.15, 0.0, 0.14, 0, 16, 0), make_foot(-0.14, 0.02, -0.08, 20, -14, -12),
         (0.38, 0.34, 0.22), (-0.34, 0.24, 0.26), -28, -20, -16, -10, "sky_reach", "open_grace", 0.98, 0.0, "S10_StarWaveR"),
        (154.8, "bounce",  0.04, 0.692, 0.16, 728, (4, 14, 14), (-2, -10, -6), (-8, -14, -7), (-4, -10, 8),
         make_foot(0.13, 0.0, 0.08, 0, 14, 0), make_foot(-0.13, 0.03, -0.08, 22, -12, -14),
         (0.36, 0.28, 0.24), (-0.12, 0.12, 0.24), -24, 34, -14, 16, "sky_reach", "heart_cup", 0.94, 0.7, "S10_HeartSky"),
        (156.8, "snappy", -0.06, 0.670, 0.06, 710, (8, -12, -10), (4, 10, 6), (-2, 12, 6), (0, 8, -6),
         make_foot(0.14, 0.0, 0.08, 0, 14, 0), make_foot(-0.14, 0.0, -0.08, 12, -12, -8),
         (0.26, 0.06, 0.26), (-0.26, 0.06, 0.26), 24, -24, 12, 12, "open_grace", "open_grace", 0.88, 0.0, "S10_PreDip"),
        # 158-160s dramatic suspended breath-hold dip -> 160-162s climax pirouette into star-reach!
        (158.6, "lyric",  -0.02, 0.688, 0.04, 720, (4, -6, -8), (6, 6, 4), (4, 6, 4), (6, 6, -8),
         make_foot(0.10, 0.0, 0.06, 0, 12, 0), make_foot(-0.10, 0.0, -0.08, 14, -10, -8),
         (0.06, 0.10, 0.24), (-0.06, 0.10, 0.24), 34, -34, 18, 18, "heart_cup", "heart_cup", 0.10, 0.0, "S10_BreathHold"),
        (160.2, "whip",    0.00, 0.744, 0.06, 900, (-2, 4, 0), (-6, 0, 0), (-12, 0, 0), (-2, 0, 0),
         make_foot(0.06, 0.01, 0.0, 26, 10, -20), make_foot(-0.08, 0.30, 0.10, 52, -16, -26),
         (0.20, 0.18, 0.26), (-0.20, 0.18, 0.26), -18, 18, -10, -10, "ribbon_pinch", "ribbon_pinch", 0.10, 0.0, "S10_ClimaxSpinMid"),
        (161.6, "snappy",  0.00, 0.742, 0.16, 1080, (-6, 10, 10), (-10, -10, -6), (-18, -12, -8), (-10, -8, 10),
         make_foot(0.09, 0.01, 0.04, 24, 12, -18), make_foot(-0.10, 0.02, -0.06, 24, -12, -18),
         (0.38, 0.38, 0.22), (-0.38, 0.30, 0.24), -32, 32, -18, -14, "sky_reach", "sky_reach", 0.50, 0.0, "S10_ClimaxStar"),
    ]
    for row in fc_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        spot = 1.0 if ("Pir" in tag or "Spin" in tag) else 0.78
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=fc_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=spot,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S11 (162.0 – 184.0s) POST-CHORUS & CODA · 余韵随风
    # Light step-touches, idol cheek-frame & heart-send fan-service, slow promenade
    # =========================================================================
    co_yaw = 2520.0
    co_seq = [
        (164.2, "lyric",   0.18, 0.692,  0.14,  18, (4, 12, 12), (0, -10, -6), (-6, -12, -6), (-2, -14, 10),
         make_foot(0.12, 0.0, 0.06, 0, 12, 0), make_foot(-0.12, 0.02, -0.06, 18, -12, -12),
         (0.32, 0.16, 0.28), (-0.10, 0.14, 0.24), -18, 32, -8, 16, "open_grace", "cheek_frame", 0.58, 0.0, "S11_CheekCute"),
        (167.2, "lyric",  -0.16, 0.694,  0.12, -16, (4, -12, -12), (0, 10, 6), (-6, 12, 6), (-2, 14, -10),
         make_foot(0.12, 0.02, -0.06, 18, 12, -12), make_foot(-0.12, 0.0, 0.06, 0, -12, 0),
         (0.10, 0.14, 0.24), (-0.32, 0.16, 0.28), 32, -18, 16, -8, "cheek_frame", "open_grace", 0.55, 0.0, "S11_CheekCuteL"),
        (170.2, "lyric",   0.00, 0.702,  0.18,   0, (2, 4, 6), (-4, -4, -3), (-8, -6, -4), (-2, 0, 8),
         make_foot(0.10, 0.0, 0.06, 0, 10, 0), make_foot(-0.10, 0.01, -0.04, 12, -10, -8),
         (0.08, 0.10, 0.30), (-0.08, 0.10, 0.30), 28, -28, 14, 14, "heart_cup", "heart_cup", 0.44, 0.0, "S11_HeartSend"),
        # Slow scenic 360° promenade turn (4 keyframes)
        (173.6, "lyric",   0.18, 0.706,  0.06,  90, (2, 8, 8), (-3, -6, -4), (-7, -8, -4), (-4, -22, 6),
         make_foot(0.10, 0.0, 0.04, 0, 12, 0), make_foot(-0.11, 0.02, -0.08, 18, -12, -12),
         (0.36, 0.24, 0.22), (-0.30, 0.08, 0.20), -20, 20, -12, 12, "sky_reach", "wind_trail", 0.40, 0.0, "S11_Promenade90"),
        (176.8, "lyric",   0.00, 0.708, -0.10, 180, (2, 0, 6), (-3, 0, -4), (-8, 6, -4), (-4, 34, -8),
         make_foot(0.10, 0.0, 0.04, 0, 10, 0), make_foot(-0.10, 0.02, -0.08, 18, -10, -12),
         (0.34, 0.18, 0.18), (-0.34, 0.22, 0.22), -20, 20, -12, 12, "wind_trail", "open_grace", 0.36, 0.0, "S11_Promenade180"),
        (180.0, "lyric",  -0.16, 0.704,  0.02, 270, (2, -8, -8), (-3, 6, 4), (-7, 8, 4), (-4, 22, 6),
         make_foot(0.11, 0.02, -0.08, 18, 12, -12), make_foot(-0.10, 0.0, 0.04, 0, -12, 0),
         (0.30, 0.08, 0.20), (-0.36, 0.24, 0.22), -20, 20, -12, 12, "wind_trail", "sky_reach", 0.34, 0.0, "S11_Promenade270"),
        (183.6, "lyric",   0.00, 0.704,  0.04, 360, (2, 6, 6), (-2, -6, -4), (-6, -6, -4), (-2, -8, 8),
         make_foot(0.10, 0.0, 0.04, 0, 10, 0), make_foot(-0.10, 0.0, -0.04, 0, -10, 0),
         (0.32, 0.14, 0.24), (-0.28, 0.06, 0.22), -20, 20, -10, 10, "open_grace", "open_grace", 0.30, 0.0, "S11_PromenadeEnd"),
    ]
    for row in co_seq:
        t, ez, px, py, pz, dyaw, hip, wst, chs, hd, lf, rf, lh, rh, lfr, rfr, lwf, rwf, lm, rm, gr, wv, tag = row
        spot = 0.0 if (175.0 <= t <= 178.5) else 0.72
        K(t, ease=ez, pelvis_x=px, pelvis_y=py, pelvis_z=pz, yaw=co_yaw + dyaw,
          hip_pitch=hip[0], hip_twist=hip[1], hip_tilt=hip[2],
          waist_pitch=wst[0], waist_twist=wst[1], waist_tilt=wst[2],
          chest_pitch=chs[0], chest_twist=chs[1], chest_tilt=chs[2],
          head_pitch=hd[0], head_yaw=hd[1], head_tilt=hd[2], spot_cam=spot,
          l_foot=lf, r_foot=rf, l_hand=lh, r_hand=rh,
          l_fore_roll=lfr, r_fore_roll=rfr, l_wrist_flex=lwf, r_wrist_flex=rwf,
          l_mudra=lm, r_mudra=rm, groove_amp=gr, wave_mode=wv, tag=tag)

    # =========================================================================
    # S12 (184.0 – 194.25s) OUTRO · 晚风定格 (Gratitude bow -> seamless loop to frame 0!)
    # =========================================================================
    out_yaw = 2880.0
    K(186.8, ease="lyric",
      pelvis_x=0.06, pelvis_y=0.706, pelvis_z=0.02, yaw=out_yaw - 10.0,
      hip_pitch=3.0, hip_twist=4.0, hip_tilt=6.0,
      waist_pitch=4.0, waist_twist=-6.0, waist_tilt=-3.0,
      chest_pitch=2.0, chest_twist=-6.0, chest_tilt=-3.0,
      head_pitch=8.0, head_yaw=-6.0, head_tilt=8.0, spot_cam=0.80,
      l_foot=make_foot(0.09, 0.0, 0.04, 0.0, 10.0, 0.0),
      r_foot=make_foot(-0.10, 0.02, -0.06, 18.0, -12.0, -12.0),
      l_hand=(0.24, -0.08, 0.14), r_hand=(-0.03, 0.10, 0.22),
      l_fore_roll=-18.0, r_fore_roll=36.0, l_wrist_flex=10.0, r_wrist_flex=16.0,
      l_mudra="wind_trail", r_mudra="heart_cup", groove_amp=0.18, tag="S12_GratitudeBow")

    K(190.2, ease="lyric",
      pelvis_x=-0.02, pelvis_y=0.714, pelvis_z=-0.02, yaw=out_yaw - 18.0,
      hip_pitch=3.0, hip_twist=-4.0, hip_tilt=-5.0,
      waist_pitch=-1.0, waist_twist=6.0, waist_tilt=3.0,
      chest_pitch=-4.0, chest_twist=8.0, chest_tilt=4.0,
      head_pitch=8.0, head_yaw=10.0, head_tilt=-7.0, spot_cam=0.50,
      l_foot=make_foot(0.085, 0.0, -0.06, 0.0, 10.0, 0.0),
      r_foot=make_foot(-0.10, 0.025, 0.10, 22.0, -12.0, -14.0),
      l_hand=(0.24, -0.12, 0.08), r_hand=(-0.03, 0.08, 0.22),
      l_fore_roll=-20.0, r_fore_roll=35.0, l_wrist_flex=10.0, r_wrist_flex=16.0,
      l_mudra="wind_trail", r_mudra="heart_cup", groove_amp=0.12, tag="S12_SunsetSettle")

    # End frame matches frame-0 prelude pose modulo 360° yaw (2880° - 22° ≡ -22°)!
    K(DURATION, ease="lyric", **{**prelude_pose, "yaw": out_yaw + prelude_pose["yaw"], "tag": "S12_LoopEnd"})

    keys.sort(key=lambda p: p.t)
    return keys


# ---------------------------------------------------------------------------
# Pose Interpolation
# ---------------------------------------------------------------------------

def lerp(a: float, b: float, u: float) -> float:
    return a + (b - a) * u


def lerp_tuple(a: tuple, b: tuple, u: float) -> tuple:
    return tuple(lerp(x, y, u) for x, y in zip(a, b))


def sample_choreo(keys: List[PoseKey], t: float) -> PoseKey:
    if t <= keys[0].t:
        return keys[0]
    if t >= keys[-1].t:
        return keys[-1]
    lo, hi = 0, len(keys) - 1
    while lo + 1 < hi:
        mid = (lo + hi) // 2
        if keys[mid].t <= t:
            lo = mid
        else:
            hi = mid
    a, b = keys[lo], keys[hi]
    dt = max(1e-6, b.t - a.t)
    u_lin = (t - a.t) / dt
    u = EASE_FUNCS.get(b.ease, ease_lyric)(u_lin)
    return PoseKey(
        t=t,
        ease=b.ease,
        pelvis_x=lerp(a.pelvis_x, b.pelvis_x, u),
        pelvis_y=lerp(a.pelvis_y, b.pelvis_y, u),
        pelvis_z=lerp(a.pelvis_z, b.pelvis_z, u),
        yaw=lerp(a.yaw, b.yaw, u),
        hip_pitch=lerp(a.hip_pitch, b.hip_pitch, u),
        hip_twist=lerp(a.hip_twist, b.hip_twist, u),
        hip_tilt=lerp(a.hip_tilt, b.hip_tilt, u),
        waist_pitch=lerp(a.waist_pitch, b.waist_pitch, u),
        waist_twist=lerp(a.waist_twist, b.waist_twist, u),
        waist_tilt=lerp(a.waist_tilt, b.waist_tilt, u),
        chest_pitch=lerp(a.chest_pitch, b.chest_pitch, u),
        chest_twist=lerp(a.chest_twist, b.chest_twist, u),
        chest_tilt=lerp(a.chest_tilt, b.chest_tilt, u),
        head_pitch=lerp(a.head_pitch, b.head_pitch, u),
        head_yaw=lerp(a.head_yaw, b.head_yaw, u),
        head_tilt=lerp(a.head_tilt, b.head_tilt, u),
        spot_cam=lerp(a.spot_cam, b.spot_cam, u),
        l_foot=lerp_tuple(a.l_foot, b.l_foot, u),
        r_foot=lerp_tuple(a.r_foot, b.r_foot, u),
        l_hand=lerp_tuple(a.l_hand, b.l_hand, u),
        r_hand=lerp_tuple(a.r_hand, b.r_hand, u),
        l_elbow_pole=lerp_tuple(a.l_elbow_pole, b.l_elbow_pole, u),
        r_elbow_pole=lerp_tuple(a.r_elbow_pole, b.r_elbow_pole, u),
        l_fore_roll=lerp(a.l_fore_roll, b.l_fore_roll, u),
        r_fore_roll=lerp(a.r_fore_roll, b.r_fore_roll, u),
        l_wrist_flex=lerp(a.l_wrist_flex, b.l_wrist_flex, u),
        l_wrist_dev=lerp(a.l_wrist_dev, b.l_wrist_dev, u),
        r_wrist_flex=lerp(a.r_wrist_flex, b.r_wrist_flex, u),
        r_wrist_dev=lerp(a.r_wrist_dev, b.r_wrist_dev, u),
        l_mudra=b.l_mudra if u >= 0.5 else a.l_mudra,
        r_mudra=b.r_mudra if u >= 0.5 else a.r_mudra,
        groove_amp=lerp(a.groove_amp, b.groove_amp, u),
        wave_mode=lerp(a.wave_mode, b.wave_mode, u),
    )


# ---------------------------------------------------------------------------
# Rig Helper
# ---------------------------------------------------------------------------

class RigInfo:
    def __init__(self, gltf: dict):
        self.gltf = gltf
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
            self._compute_rest_world(i)

    def _compute_rest_world(self, i: int) -> None:
        if i in self.rest_wp:
            return
        p = self.parent.get(i)
        if p is None:
            self.rest_wp[i] = self.rest_t[i].copy()
            self.rest_wr[i] = self.rest_r[i].copy()
        else:
            self._compute_rest_world(p)
            self.rest_wp[i] = self.rest_wp[p] + q_rot(self.rest_wr[p], self.rest_t[i])
            self.rest_wr[i] = q_norm(q_mul(self.rest_wr[p], self.rest_r[i]))

    def idx(self, name: str) -> int:
        return self.n2i[name]

    def has(self, name: str) -> bool:
        return name in self.n2i

    def world_delta_to_local(self, bone_idx: int, q_world_delta: np.ndarray) -> np.ndarray:
        """Convert a world-space delta rotation (applied around bone origin at rest)
        into a local bone rotation `q_local` such that `R_parent_rest * q_local = q_world_delta * R_bone_rest`."""
        rw = self.rest_wr[bone_idx]
        dq_local = q_mul(q_conj(rw), q_mul(q_world_delta, rw))
        return q_norm(q_mul(self.rest_r[bone_idx], dq_local))

    def aim_bone_world(
        self, bone_idx: int, parent_world_q: np.ndarray,
        rest_dir_world: np.ndarray, target_dir_world: np.ndarray,
        twist_world_q: Optional[np.ndarray] = None,
    ) -> Tuple[np.ndarray, np.ndarray]:
        """Compute local & world quaternion so `rest_dir_world` rotates to `target_dir_world`.
        Returns (q_local, q_world)."""
        q_swing = q_from_two_vecs(rest_dir_world, target_dir_world)
        if twist_world_q is not None:
            q_world = q_norm(q_mul(twist_world_q, q_mul(q_swing, self.rest_wr[bone_idx])))
        else:
            q_world = q_norm(q_mul(q_swing, self.rest_wr[bone_idx]))
        q_local = q_norm(q_mul(q_conj(parent_world_q), q_world))
        return q_local, q_world


# ---------------------------------------------------------------------------
# Analytic 2-Bone IK Solver (world space)
# ---------------------------------------------------------------------------

def solve_two_bone_ik(
    root_pos: np.ndarray, target_pos: np.ndarray,
    len_a: float, len_b: float, pole_dir: np.ndarray,
    min_bend_deg: float = 4.0, max_bend_deg: float = 138.0,
) -> Tuple[np.ndarray, np.ndarray]:
    """Return (mid_joint_pos, clamped_end_pos) using exact Law of Cosines."""
    vec = target_pos - root_pos
    dist = float(np.linalg.norm(vec))
    max_reach = math.sqrt(len_a * len_a + len_b * len_b + 2 * len_a * len_b * math.cos(math.radians(min_bend_deg)))
    min_reach = math.sqrt(max(1e-6, len_a * len_a + len_b * len_b + 2 * len_a * len_b * math.cos(math.radians(max_bend_deg))))
    dist_c = max(min_reach, min(max_reach, dist))
    fwd = normalize(vec) if dist > 1e-6 else np.array([0.0, -1.0, 0.0])
    # Orthonormalize pole hint perpendicular to fwd
    pole_perp = pole_dir - float(np.dot(pole_dir, fwd)) * fwd
    if float(np.linalg.norm(pole_perp)) < 1e-6:
        fallback = np.array([0.0, 0.0, 1.0]) if abs(fwd[2]) < 0.9 else np.array([1.0, 0.0, 0.0])
        pole_perp = fallback - float(np.dot(fallback, fwd)) * fwd
    pole_u = normalize(pole_perp)

    cos_alpha = (len_a * len_a + dist_c * dist_c - len_b * len_b) / (2.0 * len_a * dist_c)
    cos_alpha = max(-1.0, min(1.0, cos_alpha))
    sin_alpha = math.sqrt(max(0.0, 1.0 - cos_alpha * cos_alpha))

    mid_pos = root_pos + len_a * (cos_alpha * fwd + sin_alpha * pole_u)
    end_pos = root_pos + dist_c * fwd
    return mid_pos, end_pos


# ---------------------------------------------------------------------------
# Second-order Damped Spring Helper
# ---------------------------------------------------------------------------

class SpringVec3:
    def __init__(self, omega: float, zeta: float, max_mag: float):
        self.omega = omega
        self.zeta = zeta
        self.max_mag = max_mag
        self.x = np.zeros(3, dtype=np.float64)
        self.v = np.zeros(3, dtype=np.float64)

    def step(self, target: np.ndarray, dt: float) -> np.ndarray:
        # Sub-step for unconditional stability
        sub = 2
        h = dt / sub
        w2 = self.omega * self.omega
        c = 2.0 * self.zeta * self.omega
        for _ in range(sub):
            acc = w2 * (target - self.x) - c * self.v
            self.v += acc * h
            self.x += self.v * h
        n = float(np.linalg.norm(self.x))
        if n > self.max_mag:
            self.x *= self.max_mag / n
            self.v *= 0.65
        return self.x.copy()


# ---------------------------------------------------------------------------
# Full Animation Synthesis
# ---------------------------------------------------------------------------

def synthesize_animation(rig: RigInfo, keys: List[PoseKey], bgm_path: str):
    rms_env, bass_env, onset_env = load_audio_envelopes(bgm_path, TIMES)
    dt = 1.0 / FPS

    # Storage: node_idx -> (N_FRAMES, 4) rotations, or (N_FRAMES, 3) translations
    rot_tracks: Dict[int, np.ndarray] = {}
    trans_tracks: Dict[int, np.ndarray] = {}

    def ensure_rot(ni: int) -> np.ndarray:
        if ni not in rot_tracks:
            rot_tracks[ni] = np.tile(rig.rest_r[ni], (N_FRAMES, 1))
        return rot_tracks[ni]

    def ensure_trans(ni: int) -> np.ndarray:
        if ni not in trans_tracks:
            trans_tracks[ni] = np.tile(rig.rest_t[ni], (N_FRAMES, 1))
        return trans_tracks[ni]

    # Key bone indices
    i_center = rig.idx("センター")
    i_groove = rig.idx("グルーブ")
    i_waist_root = rig.idx("腰")
    i_lower = rig.idx("下半身")
    i_upper1 = rig.idx("上半身")
    i_upper2 = rig.idx("上半身2")
    i_neck = rig.idx("首")
    i_head = rig.idx("頭")
    i_eye_l = rig.idx("左目")
    i_eye_r = rig.idx("右目")

    # Legs (skinned D + mirror non-weighted)
    leg_bones = {}
    for side in ("左", "右"):
        hip_d = rig.idx(f"{side}足D")
        knee_d = rig.idx(f"{side}ひざD")
        ank_d = rig.idx(f"{side}足首D")
        toe_ex = rig.idx(f"{side}足先EX")
        hip_m = rig.idx(f"{side}足")
        knee_m = rig.idx(f"{side}ひざ")
        ank_m = rig.idx(f"{side}足首")
        rest_hip = rig.rest_wp[hip_d]
        rest_knee = rig.rest_wp[knee_d]
        rest_ank = rig.rest_wp[ank_d]
        rest_toe = rig.rest_wp[toe_ex]
        leg_bones[side] = {
            "hip_d": hip_d, "knee_d": knee_d, "ank_d": ank_d, "toe": toe_ex,
            "hip_m": hip_m, "knee_m": knee_m, "ank_m": ank_m,
            "thigh_len": float(np.linalg.norm(rest_knee - rest_hip)),
            "shin_len": float(np.linalg.norm(rest_ank - rest_knee)),
            "thigh_rest_dir": normalize(rest_knee - rest_hip),
            "shin_rest_dir": normalize(rest_ank - rest_knee),
            "foot_rest_dir": normalize(rest_toe - rest_ank),
            "ankle_ground_y": float(rest_ank[1]),  # 0.1807 m
            "local_hip_off": rest_hip - rig.rest_wp[i_lower],
        }

    # Arms + Clavicle + Deltoid + Twist + Wrist + Fingers
    arm_bones = {}
    for side, tag in (("左", "L"), ("右", "R")):
        clav = rig.idx(f"{side}肩")
        delt = rig.idx(f"V4.Deltoid.{tag}")
        sh = rig.idx(f"{side}腕")
        ua_tw = rig.idx(f"{side}腕捩")
        ua_tw123 = [rig.idx(f"{side}腕捩{k}") for k in (1, 2, 3)]
        el = rig.idx(f"{side}ひじ")
        fa_tw = rig.idx(f"{side}手捩")
        fa_tw123 = [rig.idx(f"{side}手捩{k}") for k in (1, 2, 3)]
        wr = rig.idx(f"{side}手首")
        rest_sh = rig.rest_wp[sh]
        rest_el = rig.rest_wp[el]
        rest_wr = rig.rest_wp[wr]
        fingers = {
            "thumb":  [rig.idx(f"{side}親指{k}") for k in ("０", "１", "２")],
            "index":  [rig.idx(f"{side}人指{k}") for k in ("１", "２", "３")],
            "middle": [rig.idx(f"{side}中指{k}") for k in ("１", "２", "３")],
            "ring":   [rig.idx(f"{side}薬指{k}") for k in ("１", "２", "３")],
            "pinky":  [rig.idx(f"{side}小指{k}") for k in ("１", "２", "３")],
        }
        arm_bones[side] = {
            "clav": clav, "delt": delt, "sh": sh,
            "ua_tw": ua_tw, "ua_tw123": ua_tw123,
            "el": el, "fa_tw": fa_tw, "fa_tw123": fa_tw123,
            "wr": wr, "fingers": fingers,
            "upper_len": float(np.linalg.norm(rest_el - rest_sh)),
            "fore_len": float(np.linalg.norm(rest_wr - rest_el)),
            "upper_rest_dir": normalize(rest_el - rest_sh),
            "fore_rest_dir": normalize(rest_wr - rest_el),
            "local_sh_off_from_upper2": rest_sh - rig.rest_wp[i_upper2],
        }

    # Secondary chains: Skirt, Hem, Satin, Stave, Curls, Lyre, Stream, Bows, Scores, Hair
    hem_names = [
        "V4.Hem.Front", "V4.Hem.Front.L", "V4.Hem.Side.L", "V4.Hem.Back.L",
        "V4.Hem.Back", "V4.Hem.Back.R", "V4.Hem.Side.R", "V4.Hem.Front.R",
    ]
    hem_angles = [0.0, math.pi * 0.25, math.pi * 0.5, math.pi * 0.75,
                  math.pi, -math.pi * 0.75, -math.pi * 0.5, -math.pi * 0.25]
    hem_idxs = [rig.idx(nm) for nm in hem_names]

    hair_loop_l = rig.idx("V4.LoopSwing.L")
    hair_loop_r = rig.idx("V4.LoopSwing.R")
    # Pick primary back/side hair root + mid joints under 頭 (443)
    toufa_chains: List[Tuple[int, Optional[int], float]] = []
    for c in rig.nodes[i_head].get("children", []):
        nm = rig.nodes[c].get("name", "")
        if nm.startswith("TouFa_"):
            mid_c = rig.nodes[c].get("children", [None])[0] if rig.nodes[c].get("children") else None
            # Keep back/side hair livelier than inner locks near neck
            amp = 0.65 if "In_" in nm else 1.0
            toufa_chains.append((c, mid_c, amp))

    sec_rot_springs: Dict[str, Tuple[int, SpringVec3, float]] = {}
    sec_defs = [
        ("V4.Cage", 8.5, 0.58, 0.22, 0.55),
        ("V4.Skirt", 7.2, 0.45, 0.36, 1.00),
        ("V4.Satin.L", 6.5, 0.38, 0.42, 1.00),
        ("V4.Satin.R", 6.5, 0.38, 0.42, 1.00),
        ("V4.Stave.L", 6.2, 0.42, 0.35, 0.90),
        ("V4.Stave.R", 6.2, 0.42, 0.35, 0.90),
        ("V4.Curl.L", 6.8, 0.35, 0.34, 0.85),
        ("V4.CurlBend.L", 6.0, 0.32, 0.36, 0.95),
        ("V4.CurlTip.L", 5.4, 0.28, 0.38, 1.00),
        ("V4.CurlFan.L", 5.0, 0.28, 0.34, 0.90),
        ("V4.CurlEnd.L", 4.6, 0.26, 0.40, 1.05),
        ("V4.Curl.R", 6.8, 0.35, 0.34, 0.85),
        ("V4.CurlBend.R", 6.0, 0.32, 0.36, 0.95),
        ("V4.CurlTip.R", 5.4, 0.28, 0.38, 1.00),
        ("V4.CurlFan.R", 5.0, 0.28, 0.34, 0.90),
        ("V4.CurlEnd.R", 4.6, 0.26, 0.40, 1.05),
        ("V4.LyreDrop.L", 7.0, 0.40, 0.30, 0.80),
        ("V4.LyreDrop.R", 7.0, 0.40, 0.30, 0.80),
        ("V4.LyreLift", 7.5, 0.45, 0.25, 0.70),
        ("V4.Stream", 7.2, 0.38, 0.36, 0.90),
        ("V4.StreamMid", 6.4, 0.34, 0.38, 1.00),
        ("V4.StreamLow", 5.6, 0.30, 0.40, 1.05),
        ("V4.StreamTip", 5.0, 0.26, 0.44, 1.15),
        ("V4.BowLoop0.L", 9.0, 0.42, 0.28, 0.75),
        ("V4.BowLoop1.L", 8.5, 0.40, 0.30, 0.80),
        ("V4.BowTail0.L", 8.0, 0.36, 0.34, 0.88),
        ("V4.BowTail1.L", 7.5, 0.34, 0.36, 0.95),
        ("V4.BowLoop0.R", 9.0, 0.42, 0.28, 0.75),
        ("V4.BowLoop1.R", 8.5, 0.40, 0.30, 0.80),
        ("V4.BowTail0.R", 8.0, 0.36, 0.34, 0.88),
        ("V4.BowTail1.R", 7.5, 0.34, 0.36, 0.95),
        ("V4.R32Score", 7.5, 0.46, 0.20, 0.60),
        ("V4.Sway.Score.R", 7.2, 0.40, 0.24, 0.65),
    ]
    for nm, om, zt, mx, gain in sec_defs:
        if rig.has(nm):
            sec_rot_springs[nm] = (rig.idx(nm), SpringVec3(om, zt, mx), gain)

    hair_spring_l = SpringVec3(6.8, 0.36, 0.30)
    hair_spring_r = SpringVec3(6.8, 0.36, 0.30)
    hair_spring_back = SpringVec3(5.6, 0.38, 0.24)
    skirt_flare_spring = SpringVec3(7.0, 0.50, 0.14)

    # Pre-sample raw pelvis & yaw for finite-difference velocity/acceleration
    raw_poses = [sample_choreo(keys, float(t)) for t in TIMES]
    pelvis_hist = np.zeros((N_FRAMES, 3), dtype=np.float64)
    yaw_hist = np.zeros(N_FRAMES, dtype=np.float64)
    # Wrist lag buffer (~0.06s = 2 frames behind arm motion for organic follow-through!)
    l_hand_raw = np.array([p.l_hand for p in raw_poses], dtype=np.float64)
    r_hand_raw = np.array([p.r_hand for p in raw_poses], dtype=np.float64)

    # Smooth finger mudra blending state (initialize to frame-0 mudras for seamless loop!)
    mudra_state = {"左": {}, "右": {}}
    init_mudras = {"左": keys[0].l_mudra, "右": keys[0].r_mudra}
    for side in ("左", "右"):
        m0 = MUDRAS.get(init_mudras[side], MUDRAS["open_grace"])
        for f in ("thumb", "index", "middle", "ring", "pinky"):
            mudra_state[side][f] = np.array(m0[f], dtype=np.float64)

    # Head spotting state (for authentic pirouette spotting!)
    prev_head_world_yaw = keys[0].head_yaw
    prev_thigh_pitch = {"左": 0.0, "右": 0.0}

    # Allocate main tracks
    c_trans = ensure_trans(i_center)
    g_rot = ensure_rot(i_groove)
    low_rot = ensure_rot(i_lower)
    u1_rot = ensure_rot(i_upper1)
    u2_rot = ensure_rot(i_upper2)
    nk_rot = ensure_rot(i_neck)
    hd_rot = ensure_rot(i_head)
    eyel_rot = ensure_rot(i_eye_l)
    eyer_rot = ensure_rot(i_eye_r)

    for side in ("左", "右"):
        lb = leg_bones[side]
        for k in ("hip_d", "knee_d", "ank_d", "toe", "hip_m", "knee_m", "ank_m"):
            ensure_rot(lb[k])
        ab = arm_bones[side]
        for k in ("clav", "delt", "sh", "ua_tw", "el", "fa_tw", "wr"):
            ensure_rot(ab[k])
        for twi in ab["ua_tw123"] + ab["fa_tw123"]:
            ensure_rot(twi)
        for flist in ab["fingers"].values():
            for fi in flist:
                ensure_rot(fi)

    for hi in hem_idxs:
        ensure_trans(hi)
    ensure_rot(hair_loop_l)
    ensure_rot(hair_loop_r)
    for r_idx, m_idx, _ in toufa_chains:
        ensure_rot(r_idx)
        if m_idx is not None:
            ensure_rot(m_idx)
    for nm, (ni, _, _) in sec_rot_springs.items():
        ensure_rot(ni)

    # ------------------------------------------------------------------
    # First pass: Body + IK + Hands + Head + Secondary Physics
    # ------------------------------------------------------------------
    # Envelope for smooth loop blending at very end (last 1.2s already targeted to frame 0)
    for i in range(N_FRAMES):
        t = float(TIMES[i])
        p = raw_poses[i]
        rms = float(rms_env[i])
        bass = float(bass_env[i])
        onset = float(onset_env[i])

        # Beat phase (locked to real song BPM!)
        beat_ph = (t - PHASE_OFFSET) / BEAT_PERIOD
        beat_sin = math.sin(beat_ph * 2.0 * math.pi)
        half_beat_sin = math.sin(beat_ph * 4.0 * math.pi)
        bar_sin = math.sin(beat_ph * 0.5 * math.pi)
        bar_cos = math.cos(beat_ph * 0.5 * math.pi)
        # Groovy down-beat dip (abs sine: drops cleanly on every beat 1, 2, 3, 4)
        beat_dip = (0.5 - 0.5 * math.cos(beat_ph * 2.0 * math.pi)) ** 1.35
        # Suppress loop-boundary jump using fade-in/out on additive groove
        loop_fade = min(1.0, t / 1.5, (DURATION - t) / 1.5)
        g_amp = p.groove_amp * (0.65 + 0.55 * rms) * loop_fade

        # Figure-8 hip sway + organic bounce
        fig8_x = 0.022 * g_amp * bar_sin
        fig8_z = 0.012 * g_amp * math.sin(beat_ph * math.pi)
        bounce_y = -0.024 * g_amp * beat_dip + 0.008 * onset * g_amp * math.sin(beat_ph * 2.0 * math.pi)
        # Slight horizontal sway for natural weight transfer
        pelvis_world = np.array([
            p.pelvis_x + fig8_x,
            p.pelvis_y + bounce_y,
            p.pelvis_z + fig8_z,
        ], dtype=np.float64)
        pelvis_world[0] = np.clip(pelvis_world[0], -0.46, 0.46)
        pelvis_world[2] = np.clip(pelvis_world[2], -0.38, 0.38)
        pelvis_world[1] = np.clip(pelvis_world[1], 0.59, 0.80)

        # Compute world velocity & acceleration for secondary physics
        pelvis_hist[i] = pelvis_world
        yaw_deg = p.yaw
        yaw_hist[i] = yaw_deg
        if i >= 2:
            vel = (pelvis_hist[i] - pelvis_hist[i - 1]) / dt
            vel_prev = (pelvis_hist[i - 1] - pelvis_hist[i - 2]) / dt
            acc = np.clip((vel - vel_prev) / dt, -14.0, 14.0)
            yaw_vel = math.radians(yaw_hist[i] - yaw_hist[i - 1]) / dt
        else:
            vel = np.zeros(3)
            acc = np.zeros(3)
            yaw_vel = 0.0

        # Set センター translation
        c_trans[i] = pelvis_world

        # Set グルーブ world yaw rotation
        q_groove_world_delta = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), math.radians(yaw_deg))
        g_rot[i] = rig.world_delta_to_local(i_groove, q_groove_world_delta)
        q_root_world = q_groove_world_delta  # world facing frame of character

        # Body Wave phase-delayed undulation (forward +1, reverse -1)
        wv_dir = p.wave_mode
        wv_mag = abs(wv_dir) * loop_fade
        wv_freq = 2.0 * math.pi / (BEAT_PERIOD * 2.0)
        wv_ph0 = t * wv_freq
        if wv_dir >= 0.0:
            # Top-down wave: head -> chest -> waist -> hip
            w_hip = 9.0 * wv_mag * math.sin(wv_ph0 - 1.8)
            w_wst = 10.0 * wv_mag * math.sin(wv_ph0 - 1.1)
            w_chs = 11.0 * wv_mag * math.sin(wv_ph0 - 0.5)
            w_hd  = 9.0 * wv_mag * math.sin(wv_ph0)
        else:
            # Bottom-up reverse wave: hip -> waist -> chest -> head
            w_hip = 10.0 * wv_mag * math.sin(wv_ph0)
            w_wst = 11.0 * wv_mag * math.sin(wv_ph0 - 0.6)
            w_chs = 12.0 * wv_mag * math.sin(wv_ph0 - 1.2)
            w_hd  = 9.0 * wv_mag * math.sin(wv_ph0 - 1.8)

        # Breathing (always alive even in stillness!)
        breath = math.sin(t * 1.9) * (1.0 + 0.5 * rms) * loop_fade

        # Pelvis (下半身) with lively figure-8 twist & tilt
        hip_pitch = p.hip_pitch + 4.5 * g_amp * beat_sin + w_hip
        hip_twist = p.hip_twist + 9.0 * g_amp * bar_sin
        hip_tilt  = p.hip_tilt  + 8.5 * g_amp * bar_cos + 3.0 * g_amp * half_beat_sin
        q_hip_delta = q_from_euler_xyz(hip_pitch, hip_twist, hip_tilt)
        low_rot[i] = rig.world_delta_to_local(i_lower, q_hip_delta)
        q_hip_world = q_norm(q_mul(q_root_world, q_hip_delta))

        # Spine 1 (上半身) & Spine 2 (上半身2) with contrapposto counter-twist & rib isolation!
        u1_pitch = p.waist_pitch + 3.5 * g_amp * beat_sin + w_wst + 1.2 * breath
        u1_twist = p.waist_twist - 5.0 * g_amp * bar_sin
        u1_tilt  = p.waist_tilt  - 4.5 * g_amp * bar_cos
        q_u1_delta = q_from_euler_xyz(u1_pitch, u1_twist, u1_tilt)
        u1_rot[i] = rig.world_delta_to_local(i_upper1, q_u1_delta)
        q_u1_world = q_norm(q_mul(q_root_world, q_u1_delta))

        u2_pitch = p.chest_pitch + 4.0 * g_amp * beat_sin + w_chs - 2.2 * breath
        u2_twist = p.chest_twist - 6.0 * g_amp * bar_sin
        u2_tilt  = p.chest_tilt  - 5.0 * g_amp * bar_cos
        q_u2_delta = q_from_euler_xyz(u2_pitch, u2_twist, u2_tilt)
        u2_rot[i] = rig.world_delta_to_local(i_upper2, q_u2_delta)
        q_u2_world = q_norm(q_mul(q_u1_world, q_u2_delta))

        # Actual world positions of 腰, 下半身, 上半身, 上半身2
        # NOTE: センター has a 180-deg X rest rotation, so ALWAYS use world rest deltas (rest_wp[child] - rest_wp[parent]),
        # NOT raw local translation (rest_t[i_groove] is [0,-0.08,0] in flipped local space, which is [0,+0.08,0] in world!).
        p_center = pelvis_world
        p_groove = p_center + q_rot(q_root_world, rig.rest_wp[i_groove] - rig.rest_wp[i_center])
        p_waist  = p_groove + q_rot(q_root_world, rig.rest_wp[i_waist_root] - rig.rest_wp[i_groove])
        p_lower  = p_waist  + q_rot(q_hip_world,  rig.rest_wp[i_lower] - rig.rest_wp[i_waist_root])
        p_upper1 = p_waist  + q_rot(q_u1_world,   rig.rest_wp[i_upper1] - rig.rest_wp[i_waist_root])
        p_upper2 = p_upper1 + q_rot(q_u1_world,   rig.rest_wp[i_upper2] - rig.rest_wp[i_upper1])

        # --------------------------------------------------------------
        # Legs: Exact World-Space 2-Bone Analytic IK + Ground Contact
        # --------------------------------------------------------------
        for side, foot_tgt, sgn in (("左", p.l_foot, 1.0), ("右", p.r_foot, -1.0)):
            lb = leg_bones[side]
            dx, y_lift, dz, f_pitch_deg, f_yaw_deg, toe_flex_deg = foot_tgt
            hip_pos = p_lower + q_rot(q_hip_world, lb["local_hip_off"])

            # Target foot world position (planted when y_lift ~ 0 -> ankle Y = 0.1807m)
            foot_local_xz = np.array([dx, 0.0, dz], dtype=np.float64)
            foot_world_xz = np.array([pelvis_world[0], 0.0, pelvis_world[2]], dtype=np.float64) + q_rot(q_root_world, foot_local_xz)
            # When foot pitches onto toe (relevé/push-off), ankle naturally rises slightly so toe stays flush!
            pitch_rad = math.radians(max(0.0, f_pitch_deg))
            heel_lift_comp = 0.070 * math.sin(pitch_rad) if y_lift < 0.025 else 0.0
            ankle_y = lb["ankle_ground_y"] + max(0.0, y_lift) + heel_lift_comp
            target_ankle = np.array([foot_world_xz[0], ankle_y, foot_world_xz[2]], dtype=np.float64)

            # Pole vector: forward + natural slight turnout so knees never knock awkwardly!
            pole_local = np.array([sgn * 0.22, 0.05, 1.0], dtype=np.float64)
            pole_world = q_rot(q_from_axis_angle(np.array([0.0, 1.0, 0.0]), math.radians(yaw_deg + f_yaw_deg * 0.45)), pole_local)

            knee_pos, ankle_pos = solve_two_bone_ik(
                hip_pos, target_ankle, lb["thigh_len"], lb["shin_len"], pole_world,
                min_bend_deg=4.0, max_bend_deg=134.0,
            )

            thigh_dir = normalize(knee_pos - hip_pos)
            shin_dir  = normalize(ankle_pos - knee_pos)

            # Thigh orientation relative to pelvis (下半身) world frame
            q_parent_leg = q_hip_world
            q_thigh_swing = q_from_two_vecs(q_rot(q_root_world, lb["thigh_rest_dir"]), thigh_dir)
            q_thigh_world = q_norm(q_mul(q_thigh_swing, q_mul(q_root_world, rig.rest_wr[lb["hip_d"]])))
            q_hip_local = q_norm(q_mul(q_conj(q_parent_leg), q_thigh_world))

            # Shin orientation relative to thigh world frame
            rest_shin_world_after_thigh = q_rot(q_thigh_world, q_rot(q_conj(rig.rest_wr[lb["hip_d"]]), lb["shin_rest_dir"]))
            q_knee_swing = q_from_two_vecs(rest_shin_world_after_thigh, shin_dir)
            q_shin_world = q_norm(q_mul(q_knee_swing, q_mul(q_thigh_world, q_mul(q_conj(rig.rest_wr[lb["hip_d"]]), rig.rest_wr[lb["knee_d"]]))))
            q_knee_local = q_norm(q_mul(q_conj(q_thigh_world), q_shin_world))

            # Ankle orientation: keep planted sole flat at Y=0 (+ heel pitch & yaw)
            foot_yaw_world = math.radians(yaw_deg + f_yaw_deg)
            q_foot_target_world_delta = q_mul(
                q_from_axis_angle(np.array([0.0, 1.0, 0.0]), foot_yaw_world),
                q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(f_pitch_deg)),
            )
            q_ank_world = q_norm(q_mul(q_foot_target_world_delta, rig.rest_wr[lb["ank_d"]]))
            q_ank_local = q_norm(q_mul(q_conj(q_shin_world), q_ank_world))

            # Toe counter-flex (keeps toes planted flat during relevé/walk roll-off)
            q_toe_delta = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(toe_flex_deg))
            q_toe_local = rig.world_delta_to_local(lb["toe"], q_toe_delta)

            # Write BOTH skinned D bones and parallel non-weighted bones identically
            rot_tracks[lb["hip_d"]][i] = q_hip_local
            rot_tracks[lb["knee_d"]][i] = q_knee_local
            rot_tracks[lb["ank_d"]][i] = q_ank_local
            rot_tracks[lb["toe"]][i] = q_toe_local
            rot_tracks[lb["hip_m"]][i] = q_hip_local
            rot_tracks[lb["knee_m"]][i] = q_knee_local
            rot_tracks[lb["ank_m"]][i] = q_ank_local

            # Track thigh lift angle for skirt hem push-out (prevents knee clipping!)
            prev_thigh_pitch[side] = max(0.0, float(np.dot(thigh_dir, q_rot(q_root_world, np.array([0.0, 0.0, 1.0])))))

        # --------------------------------------------------------------
        # Arms: Clavicle Lift + 2-Bone IK + Anti-Twist Decomposition + Fingers
        # --------------------------------------------------------------
        lag_idx = max(0, i - 2)  # ~66ms organic wrist/finger follow-through lag!
        for side, h_tgt, h_tgt_lag, pole_loc, fore_roll_deg, w_flex_deg, w_dev_deg, mudra_name, sgn in (
            ("左", p.l_hand, tuple(l_hand_raw[lag_idx]), p.l_elbow_pole, p.l_fore_roll, p.l_wrist_flex, p.l_wrist_dev, p.l_mudra, 1.0),
            ("右", p.r_hand, tuple(r_hand_raw[lag_idx]), p.r_elbow_pole, p.r_fore_roll, p.r_wrist_flex, p.r_wrist_dev, p.r_mudra, -1.0),
        ):
            ab = arm_bones[side]
            # Subtle graceful breathing & musical sway on hands
            h_sway = np.array([
                sgn * 0.012 * g_amp * bar_sin,
                0.018 * g_amp * half_beat_sin + 0.008 * breath,
                0.010 * g_amp * beat_sin,
            ], dtype=np.float64)
            hand_local = np.array(h_tgt, dtype=np.float64) + h_sway
            hand_world = p_upper2 + q_rot(q_u2_world, hand_local)

            # Automatic clavicle lift & slight forward protraction when hand rises/reaches
            sh_base_world = p_upper2 + q_rot(q_u2_world, ab["local_sh_off_from_upper2"])
            rel_h = hand_local - ab["local_sh_off_from_upper2"]
            clav_elev_deg = max(-6.0, min(22.0, (rel_h[1] - 0.02) * 52.0))
            clav_prot_deg = max(-10.0, min(14.0, (rel_h[2] - 0.14) * 38.0))
            # World delta around chest local Z (lift) and Y (protract)
            q_clav_delta_u2 = q_mul(
                q_from_axis_angle(np.array([0.0, 1.0, 0.0]), math.radians(-sgn * clav_prot_deg)),
                q_from_axis_angle(np.array([0.0, 0.0, 1.0]), math.radians(sgn * clav_elev_deg)),
            )
            q_clav_world_delta = q_norm(q_mul(q_u2_world, q_mul(q_clav_delta_u2, q_conj(q_u2_world))))
            rot_tracks[ab["clav"]][i] = rig.world_delta_to_local(ab["clav"], q_clav_world_delta)
            rot_tracks[ab["delt"]][i] = rig.world_delta_to_local(ab["delt"], q_clav_world_delta)

            # Actual shoulder joint position shifted by clavicle rotation
            sh_offset_from_clav = q_rot(q_clav_world_delta, np.array([sgn * 0.050, 0.0, 0.0]))
            clav_origin = p_upper2 + q_rot(q_u2_world, ab["local_sh_off_from_upper2"] - np.array([sgn * 0.050, 0.0, 0.0]))
            sh_pos = clav_origin + sh_offset_from_clav
            q_clav_world = q_norm(q_mul(q_clav_world_delta, q_u2_world))

            pole_world = q_rot(q_u2_world, np.array(pole_loc, dtype=np.float64))
            el_pos, wr_pos = solve_two_bone_ik(
                sh_pos, hand_world, ab["upper_len"], ab["fore_len"], pole_world,
                min_bend_deg=8.0, max_bend_deg=136.0,
            )

            upper_dir = normalize(el_pos - sh_pos)
            fore_dir  = normalize(wr_pos - el_pos)

            # Upper arm rotation relative to clavicle
            rest_ua_world = q_rot(q_clav_world, ab["upper_rest_dir"])
            q_ua_swing = q_from_two_vecs(rest_ua_world, upper_dir)
            q_ua_world = q_norm(q_mul(q_ua_swing, q_mul(q_clav_world, rig.rest_wr[ab["sh"]])))
            q_ua_local = q_norm(q_mul(q_conj(q_clav_world), q_ua_world))
            # Distribute upper-arm axial roll smoothly across 腕捩1..3!
            dq_ua = q_mul(q_conj(rig.rest_r[ab["sh"]]), q_ua_local)
            _, ua_twist_rad = swing_twist_y(dq_ua)
            rot_tracks[ab["sh"]][i] = q_ua_local
            rot_tracks[ab["ua_tw"]][i] = rig.rest_r[ab["ua_tw"]]
            for k, frac in enumerate((0.25, 0.50, 0.75)):
                qt = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), ua_twist_rad * frac * 0.65)
                rot_tracks[ab["ua_tw123"][k]][i] = q_norm(q_mul(rig.rest_r[ab["ua_tw123"][k]], qt))

            # Elbow rotation relative to upper arm
            rest_fa_after_ua = q_rot(q_ua_world, q_rot(q_conj(rig.rest_wr[ab["sh"]]), ab["fore_rest_dir"]))
            q_el_swing = q_from_two_vecs(rest_fa_after_ua, fore_dir)
            q_el_world = q_norm(q_mul(q_el_swing, q_mul(q_ua_world, q_mul(q_conj(rig.rest_wr[ab["sh"]]), rig.rest_wr[ab["el"]]))))
            q_el_local = q_norm(q_mul(q_conj(q_ua_world), q_el_world))
            # Keep elbow strictly hinge-clean by stripping spurious axial twist
            el_swing, _ = swing_twist_y(q_mul(q_conj(rig.rest_r[ab["el"]]), q_el_local))
            rot_tracks[ab["el"]][i] = q_norm(q_mul(rig.rest_r[ab["el"]], el_swing))

            # CRITICAL ANTI-TWIST: put ALL forearm axial roll on 手捩 + distribute 0.25/0.50/0.75 to 手捩1..3!
            # Add graceful wrist-roll lag oscillation (腕花)
            lag_vel_y = float(h_tgt[1] - h_tgt_lag[1])
            roll_rad = math.radians(max(-65.0, min(65.0, fore_roll_deg + sgn * 14.0 * g_amp * bar_sin)))
            q_ftw = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), roll_rad)
            rot_tracks[ab["fa_tw"]][i] = q_norm(q_mul(rig.rest_r[ab["fa_tw"]], q_ftw))
            for k, frac in enumerate((0.25, 0.50, 0.75)):
                q_ftwk = q_from_axis_angle(np.array([0.0, 1.0, 0.0]), roll_rad * frac)
                rot_tracks[ab["fa_tw123"][k]][i] = q_norm(q_mul(rig.rest_r[ab["fa_tw123"][k]], q_ftwk))

            # WRIST: STRICTLY local-Y == 0.0°! Only smooth flexion (X) & gentle deviation (Z)
            w_flex = math.radians(max(-38.0, min(42.0, w_flex_deg - lag_vel_y * 120.0 + 7.0 * g_amp * beat_sin)))
            w_dev  = math.radians(max(-20.0, min(20.0, w_dev_deg + sgn * 4.0 * g_amp * bar_cos)))
            q_wr_raw = q_mul(
                q_from_axis_angle(np.array([1.0, 0.0, 0.0]), w_flex),
                q_from_axis_angle(np.array([0.0, 0.0, 1.0]), w_dev),
            )
            q_wr_delta, _ = swing_twist_y(q_wr_raw)  # strip tiny X*Z cross-term Y component
            rot_tracks[ab["wr"]][i] = q_norm(q_mul(rig.rest_r[ab["wr"]], q_wr_delta))

            # Fingers: smoothly blend toward active mudra
            tgt_m = MUDRAS.get(mudra_name, MUDRAS["open_grace"])
            for f_idx, fname in enumerate(("thumb", "index", "middle", "ring", "pinky")):
                target_f = np.array(tgt_m[fname], dtype=np.float64)
                mudra_state[side][fname] += 0.16 * (target_f - mudra_state[side][fname])
                c1, c2, c3, spr = mudra_state[side][fname]
                # Subtle living ripple across fingertips
                ripple = 4.0 * g_amp * math.sin(t * 3.8 + f_idx * 0.55)
                if fname == "thumb":
                    q0 = q_mul(q_from_axis_angle(np.array([0.0, 0.0, 1.0]), math.radians(sgn * spr)),
                               q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(-(c1 + ripple * 0.5))))
                    q1 = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(-c2))
                    rot_tracks[ab["fingers"]["thumb"][0]][i] = q_norm(q_mul(rig.rest_r[ab["fingers"]["thumb"][0]], q0))
                    rot_tracks[ab["fingers"]["thumb"][1]][i] = q_norm(q_mul(rig.rest_r[ab["fingers"]["thumb"][1]], q1))
                    rot_tracks[ab["fingers"]["thumb"][2]][i] = rig.rest_r[ab["fingers"]["thumb"][2]]
                else:
                    q0 = q_mul(q_from_axis_angle(np.array([0.0, 0.0, 1.0]), math.radians(sgn * spr)),
                               q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(-(c1 + ripple))))
                    q1 = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(-(c2 + ripple * 0.8)))
                    q2 = q_from_axis_angle(np.array([1.0, 0.0, 0.0]), math.radians(-(c3 + ripple * 0.5)))
                    rot_tracks[ab["fingers"][fname][0]][i] = q_norm(q_mul(rig.rest_r[ab["fingers"][fname][0]], q0))
                    rot_tracks[ab["fingers"][fname][1]][i] = q_norm(q_mul(rig.rest_r[ab["fingers"][fname][1]], q1))
                    rot_tracks[ab["fingers"][fname][2]][i] = q_norm(q_mul(rig.rest_r[ab["fingers"][fname][2]], q2))

        # --------------------------------------------------------------
        # Head Spotting & Expressive Tilt + Subtle Eye Gaze
        # --------------------------------------------------------------
        torso_yaw_deg = yaw_deg + u1_twist + u2_twist
        # Shortest angle toward camera (0 deg mod 360)
        cam_rel_yaw = ((0.0 - torso_yaw_deg + 180.0) % 360.0) - 180.0
        # Authentic pirouette head spotting: hold near camera up to ±68°, then snap across!
        spot_yaw = max(-68.0, min(68.0, cam_rel_yaw))
        if abs(yaw_vel) > 1.8 and p.spot_cam > 0.5:
            # Smoothly blend spotted gaze
            desired_hy = spot_yaw * p.spot_cam
            target_hy = prev_head_world_yaw + 0.35 * (desired_hy - prev_head_world_yaw)
            prev_head_world_yaw = target_hy
        else:
            desired_hy = p.head_yaw * (1.0 - p.spot_cam * 0.5) + spot_yaw * (p.spot_cam * 0.5)
            prev_head_world_yaw = prev_head_world_yaw + 0.25 * (desired_hy - prev_head_world_yaw)
            target_hy = prev_head_world_yaw

        h_pitch = p.head_pitch + 3.0 * g_amp * beat_sin + w_hd - 1.5 * breath
        h_yaw   = max(-65.0, min(65.0, target_hy))
        h_tilt  = p.head_tilt + 5.5 * g_amp * bar_sin
        q_nk = q_from_euler_xyz(h_pitch * 0.45, h_yaw * 0.45, h_tilt * 0.45)
        q_hd = q_from_euler_xyz(h_pitch * 0.55, h_yaw * 0.55, h_tilt * 0.55)
        nk_rot[i] = rig.world_delta_to_local(i_neck, q_nk)
        hd_rot[i] = rig.world_delta_to_local(i_head, q_hd)

        # Subtle natural eye gaze (track slight saccades)
        eye_x = 3.0 * math.sin(t * 0.7) * loop_fade
        eye_y = 2.0 * math.sin(t * 1.1) * loop_fade
        q_eye = q_from_euler_xyz(eye_y, eye_x, 0.0)
        eyel_rot[i] = rig.world_delta_to_local(i_eye_l, q_eye)
        eyer_rot[i] = rig.world_delta_to_local(i_eye_r, q_eye)

        # --------------------------------------------------------------
        # 2nd-Order Spring Secondary Physics (Hair, Skirt, Hems, Ribbons!)
        # --------------------------------------------------------------
        # Gentle dusk breeze + inertia + spin centrifugal flare!
        wind_w = np.array([
            0.09 * math.sin(t * 1.3) + 0.05 * math.sin(t * 3.1),
            0.0,
            0.07 * math.cos(t * 0.9) + 0.04 * bass,
        ], dtype=np.float64)
        # Convert horizontal acceleration into character-local frame
        acc_local = q_rot(q_conj(q_root_world), acc)
        wind_local = q_rot(q_conj(q_root_world), wind_w)
        spin_flare = min(1.0, abs(yaw_vel) * 0.28)

        # Base sway target vector (pitch X, yaw Y, roll Z in radians)
        base_sway = np.array([
            np.clip(acc_local[2] * 0.030 - wind_local[2] * 0.85, -0.30, 0.30),
            np.clip(-yaw_vel * 0.055, -0.28, 0.28),
            np.clip(-acc_local[0] * 0.030 + wind_local[0] * 0.85, -0.30, 0.30),
        ], dtype=np.float64)

        # Skirt & Ribbon springs
        for nm, (ni, sp, gain) in sec_rot_springs.items():
            tgt = base_sway * gain
            if "Skirt" in nm or "Cage" in nm:
                # Lift skirt forward/out slightly on thigh raise + centrifugal flare on spin
                tgt[0] -= 0.16 * max(prev_thigh_pitch["左"], prev_thigh_pitch["右"]) + 0.14 * spin_flare
            svec = sp.step(tgt, dt)
            qd = q_from_euler_xyz(math.degrees(svec[0]), math.degrees(svec[1]), math.degrees(svec[2]))
            rot_tracks[ni][i] = rig.world_delta_to_local(ni, qd)

        # 8 Skirt Hem panels: radial push-out on thigh lift & spin flare (prevents leg poking through!)
        flare_amt = skirt_flare_spring.step(np.array([spin_flare * 0.065 + 0.015 * beat_dip, 0.0, 0.0]), dt)[0]
        for hi, ang in zip(hem_idxs, hem_angles):
            rest_p = rig.rest_t[hi]
            front_w = max(0.0, math.cos(ang))
            left_w = max(0.0, math.sin(ang))
            right_w = max(0.0, -math.sin(ang))
            knee_push = front_w * (left_w * prev_thigh_pitch["左"] + right_w * prev_thigh_pitch["右"] + 0.45 * max(prev_thigh_pitch["左"], prev_thigh_pitch["右"])) * 0.055
            r_push = flare_amt + knee_push
            # Push outward radially in XZ
            trans_tracks[hi][i] = rest_p + np.array([math.sin(ang) * r_push, 0.012 * r_push, -math.cos(ang) * r_push])

        # Hair LoopSwing L/R & primary TouFa chains (tastefully clamped to avoid face clipping!)
        hl = hair_spring_l.step(base_sway * 0.90 + np.array([-0.10 * spin_flare, 0.0, 0.12 * spin_flare]), dt)
        hr = hair_spring_r.step(base_sway * 0.90 + np.array([-0.10 * spin_flare, 0.0, -0.12 * spin_flare]), dt)
        rot_tracks[hair_loop_l][i] = rig.world_delta_to_local(hair_loop_l, q_from_euler_xyz(math.degrees(hl[0]), math.degrees(hl[1]), math.degrees(hl[2])))
        rot_tracks[hair_loop_r][i] = rig.world_delta_to_local(hair_loop_r, q_from_euler_xyz(math.degrees(hr[0]), math.degrees(hr[1]), math.degrees(hr[2])))

        hb = hair_spring_back.step(base_sway * 0.72 + np.array([0.08 * spin_flare, 0.0, 0.0]), dt)
        for r_idx, m_idx, amp in toufa_chains:
            # Clamp cleanly: root <= 14 deg, mid <= 9 deg
            rx = max(-14.0, min(14.0, math.degrees(hb[0]) * amp))
            ry = max(-10.0, min(10.0, math.degrees(hb[1]) * amp * 0.6))
            rz = max(-14.0, min(14.0, math.degrees(hb[2]) * amp))
            rot_tracks[r_idx][i] = rig.world_delta_to_local(r_idx, q_from_euler_xyz(rx, ry, rz))
            if m_idx is not None:
                rot_tracks[m_idx][i] = rig.world_delta_to_local(m_idx, q_from_euler_xyz(rx * 0.62, ry * 0.5, rz * 0.62))

    # Enforce strict quaternion normalization & hemisphere continuity on every track
    for ni in list(rot_tracks.keys()):
        arr = rot_tracks[ni].astype(np.float64)
        arr = q_norm(arr)
        arr = q_continuity(arr)
        rot_tracks[ni] = arr.astype(np.float32)
    for ni in list(trans_tracks.keys()):
        trans_tracks[ni] = trans_tracks[ni].astype(np.float32)

    return rot_tracks, trans_tracks


# ---------------------------------------------------------------------------
# Clean glTF + .bin Writer
# ---------------------------------------------------------------------------

def write_gltf_animation(
    gltf_path: str, bin_path: str,
    rot_tracks: Dict[int, np.ndarray],
    trans_tracks: Dict[int, np.ndarray],
    anim_name: str = "WindChild_FullPerformance",
) -> None:
    with open(gltf_path, "r", encoding="utf-8") as f:
        gltf = json.load(f)
    with open(bin_path, "rb") as f:
        raw_bin = f.read()

    # Dynamically locate non-animation bufferViews so mesh/skin/texture data stays untouched
    old_anim_accs = set()
    for anim in gltf.get("animations", []):
        for s in anim.get("samplers", []):
            old_anim_accs.add(s["input"])
            old_anim_accs.add(s["output"])
    old_anim_bvs = set(gltf["accessors"][a]["bufferView"] for a in old_anim_accs)

    # Ensure no non-animation accessor references any old_anim_bv
    shared_bvs = set()
    for ai, acc in enumerate(gltf["accessors"]):
        if ai not in old_anim_accs and "bufferView" in acc:
            shared_bvs.add(acc["bufferView"])
    strip_bvs = old_anim_bvs - shared_bvs

    non_anim_end = 0
    for bvi, bv in enumerate(gltf["bufferViews"]):
        if bvi not in strip_bvs:
            end = bv.get("byteOffset", 0) + bv["byteLength"]
            if end > non_anim_end:
                non_anim_end = end

    # Align to 4 bytes
    base_bin = bytearray(raw_bin[:non_anim_end])
    while len(base_bin) % 4 != 0:
        base_bin.append(0)

    # Keep only non-animation bufferViews & accessors (no remapping needed if they precede animation ones)
    max_non_anim_bv = max(i for i in range(len(gltf["bufferViews"])) if i not in strip_bvs)
    max_non_anim_acc = max(i for i in range(len(gltf["accessors"])) if i not in old_anim_accs)
    assert max_non_anim_bv + 1 == len(gltf["bufferViews"]) - len(strip_bvs), "Animation bufferViews are not cleanly at tail!"
    assert max_non_anim_acc + 1 == len(gltf["accessors"]) - len(old_anim_accs), "Animation accessors are not cleanly at tail!"

    buffer_views = gltf["bufferViews"][:max_non_anim_bv + 1]
    accessors = gltf["accessors"][:max_non_anim_acc + 1]

    def append_accessor(data: np.ndarray, acc_type: str) -> int:
        nonlocal base_bin
        arr = np.ascontiguousarray(data, dtype=np.float32)
        while len(base_bin) % 4 != 0:
            base_bin.append(0)
        byte_off = len(base_bin)
        blob = arr.tobytes()
        base_bin.extend(blob)
        bv_idx = len(buffer_views)
        buffer_views.append({
            "buffer": 0,
            "byteOffset": byte_off,
            "byteLength": len(blob),
        })
        acc_idx = len(accessors)
        if acc_type == "SCALAR":
            mn = [float(arr.min())]
            mx = [float(arr.max())]
        else:
            mn = [float(x) for x in arr.min(axis=0)]
            mx = [float(x) for x in arr.max(axis=0)]
        accessors.append({
            "bufferView": bv_idx,
            "componentType": 5126,  # FLOAT
            "count": int(arr.shape[0]),
            "type": acc_type,
            "min": mn,
            "max": mx,
        })
        return acc_idx

    # Shared 30 fps time accessor
    time_acc_idx = append_accessor(TIMES, "SCALAR")

    samplers = []
    channels = []
    for ni in sorted(trans_tracks.keys()):
        out_idx = append_accessor(trans_tracks[ni], "VEC3")
        s_idx = len(samplers)
        samplers.append({"input": time_acc_idx, "interpolation": "LINEAR", "output": out_idx})
        channels.append({"sampler": s_idx, "target": {"node": int(ni), "path": "translation"}})

    for ni in sorted(rot_tracks.keys()):
        out_idx = append_accessor(rot_tracks[ni], "VEC4")
        s_idx = len(samplers)
        samplers.append({"input": time_acc_idx, "interpolation": "LINEAR", "output": out_idx})
        channels.append({"sampler": s_idx, "target": {"node": int(ni), "path": "rotation"}})

    gltf["bufferViews"] = buffer_views
    gltf["accessors"] = accessors
    gltf["buffers"][0]["byteLength"] = len(base_bin)
    gltf["animations"] = [{
        "name": anim_name,
        "samplers": samplers,
        "channels": channels,
    }]

    # Write atomically
    tmp_bin = bin_path + ".tmp"
    with open(tmp_bin, "wb") as f:
        f.write(base_bin)
    os.replace(tmp_bin, bin_path)

    tmp_gltf = gltf_path + ".tmp"
    with open(tmp_gltf, "w", encoding="utf-8") as f:
        json.dump(gltf, f, ensure_ascii=False, separators=(",", ":"))
    os.replace(tmp_gltf, gltf_path)

    print(f"[write] Saved {len(channels)} animated channels ({N_FRAMES} frames @ {FPS:.0f}fps, {DURATION:.2f}s)")
    print(f"[write] bin size: {len(base_bin):,} bytes (non-anim base: {non_anim_end:,} bytes)")


# ---------------------------------------------------------------------------
# Full-FK Quantitative Verification & Contact Sheet Renderer
# ---------------------------------------------------------------------------

def verify_and_preview(gltf_path: str, bin_path: str, preview_png: Optional[str] = None) -> bool:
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

    anim = g["animations"][0]
    rot_map: Dict[int, np.ndarray] = {}
    tr_map: Dict[int, np.ndarray] = {}
    nan_count = 0
    norm_err = 0.0
    flip_count = 0

    for ch in anim["channels"]:
        ni = ch["target"]["node"]
        path = ch["target"]["path"]
        data = read_acc(anim["samplers"][ch["sampler"]]["output"])
        if not np.all(np.isfinite(data)):
            nan_count += 1
        if path == "rotation":
            norms = np.linalg.norm(data, axis=-1)
            norm_err = max(norm_err, float(np.max(np.abs(norms - 1.0))))
            dots = np.sum(data[1:] * data[:-1], axis=-1)
            flip_count += int(np.sum(dots < -0.01))
            rot_map[ni] = data
        elif path == "translation":
            tr_map[ni] = data

    n_frames = len(next(iter(rot_map.values())))
    print("\n=== VERIFICATION REPORT ===")
    print(f"Frames: {n_frames} | Channels: {len(anim['channels'])} | NaN/Inf: {nan_count} | MaxQuatNormErr: {norm_err:.2e} | SignFlips: {flip_count}")

    # Check wrist local-Y twist strictly == 0!
    max_wrist_y = 0.0
    for nm in ("左手首", "右手首"):
        ni = n2i[nm]
        rest = np.array(nodes[ni].get("rotation", [0, 0, 0, 1]), dtype=np.float64)
        for q in rot_map[ni]:
            dq = q_mul(q_conj(rest), q)
            _, ty = swing_twist_y(dq)
            max_wrist_y = max(max_wrist_y, abs(math.degrees(ty)))
    print(f"Wrist local-Y twist max: {max_wrist_y:.4f} deg (limit < 0.5 deg)")

    # Check loop closure (frame 0 vs frame N-1)
    max_loop_diff = 0.0
    worst_loop_bone = ""
    for ni, qs in rot_map.items():
        d = abs(float(np.dot(qs[0], qs[-1])))
        ang = math.degrees(2.0 * math.acos(min(1.0, d)))
        if ang > max_loop_diff:
            max_loop_diff = ang
            worst_loop_bone = nodes[ni].get("name", str(ni))
    print(f"Loop closure max diff: {max_loop_diff:.2f} deg (bone: {worst_loop_bone})")

    # Check ROM & velocity richness stats
    print("\n--- Motion Richness (Anti-Calisthenics Check) ---")
    def stats_for(name):
        ni = n2i[name]
        rest = np.array(nodes[ni].get("rotation", [0, 0, 0, 1]), dtype=np.float64)
        qs = rot_map[ni]
        rvs = np.array([q_to_rotvec_deg(q_mul(q_conj(rest), q)) for q in qs])
        vel = np.linalg.norm(np.diff(rvs, axis=0), axis=-1) * FPS
        print(f"  {name:6s} | X[{rvs[:,0].min():+6.1f},{rvs[:,0].max():+6.1f}] Y[{rvs[:,1].min():+6.1f},{rvs[:,1].max():+6.1f}] Z[{rvs[:,2].min():+6.1f},{rvs[:,2].max():+6.1f}] | med_vel={np.median(vel):5.1f} p95={np.percentile(vel,95):5.1f} deg/s")
        return rvs

    stats_for("上半身")
    stats_for("上半身2")
    stats_for("首")
    stats_for("頭")
    rl = stats_for("左腕")
    rr = stats_for("右腕")
    stats_for("左ひじ")
    stats_for("右ひじ")
    stats_for("下半身")
    stats_for("左足D")
    stats_for("右足D")
    stats_for("左ひざD")
    stats_for("右ひざD")
    corr_x = float(np.corrcoef(rl[:, 0], rr[:, 0])[0, 1])
    print(f"  L/R upper arm X corr: {corr_x:+.3f} (was +0.711)")

    # Center travel range
    ct = tr_map[n2i["センター"]]
    print(f"  Center travel: X[{ct[:,0].min():+.3f},{ct[:,0].max():+.3f}] Y[{ct[:,1].min():+.3f},{ct[:,1].max():+.3f}] Z[{ct[:,2].min():+.3f},{ct[:,2].max():+.3f}]")

    # Full FK foot-height check across all frames (sampled every 2 frames for speed)
    def fk_world(frame_i: int, target_names: List[str]) -> Dict[str, np.ndarray]:
        wp = {}
        wr = {}
        def eval_n(ni):
            if ni in wp:
                return
            t = tr_map[ni][frame_i] if ni in tr_map else np.array(nodes[ni].get("translation", [0, 0, 0]), dtype=np.float64)
            r = rot_map[ni][frame_i] if ni in rot_map else np.array(nodes[ni].get("rotation", [0, 0, 0, 1]), dtype=np.float64)
            p = parent.get(ni)
            if p is None:
                wp[ni] = t.astype(np.float64)
                wr[ni] = q_norm(r.astype(np.float64))
            else:
                eval_n(p)
                wp[ni] = wp[p] + q_rot(wr[p], t.astype(np.float64))
                wr[ni] = q_norm(q_mul(wr[p], r.astype(np.float64)))
        out = {}
        for nm in target_names:
            ni = n2i[nm]
            eval_n(ni)
            out[nm] = wp[ni]
        return out

    key_plot_bones = [
        "下半身", "上半身", "上半身2", "首", "頭",
        "左腕", "左ひじ", "左手首", "右腕", "右ひじ", "右手首",
        "左足D", "左ひざD", "左足首D", "左足先EX",
        "右足D", "右ひざD", "右足首D", "右足先EX",
    ]
    min_ankle_y = 1e9
    max_ankle_y = -1e9
    min_toe_y = 1e9
    for fi in range(0, n_frames, 2):
        pts = fk_world(fi, ["左足首D", "右足首D", "左足先EX", "右足先EX"])
        min_ankle_y = min(min_ankle_y, float(min(pts["左足首D"][1], pts["右足首D"][1])))
        max_ankle_y = max(max_ankle_y, float(max(pts["左足首D"][1], pts["右足首D"][1])))
        min_toe_y = min(min_toe_y, float(min(pts["左足先EX"][1], pts["右足先EX"][1])))
    print(f"  FK foot bounds: min_ankle_Y={min_ankle_y:.4f}m (flat=0.1807), max_ankle_Y={max_ankle_y:.4f}m, min_toe_Y={min_toe_y:.4f}m")

    # Optional multi-pose contact sheet preview!
    if preview_png:
        try:
            import matplotlib
            matplotlib.use("Agg")
            import matplotlib.pyplot as plt

            sample_times = [
                (0.0,   "0.0s Prelude"),
                (8.2,   "8.2s CheekFrame"),
                (15.6,  "15.6s HalfTurn"),
                (20.8,  "20.8s PointSky"),
                (38.0,  "38.0s ContractHit"),
                (46.2,  "46.2s FlyRunL"),
                (56.0,  "56.0s Pirouette"),
                (69.2,  "69.2s JoyHop"),
                (81.6,  "81.6s PeakReleve"),
                (85.0,  "85.0s KickL"),
                (88.2,  "88.2s RondSide"),
                (102.6, "102.6s BackGlance"),
                (124.2, "124.2s Bridge"),
                (136.8, "136.8s FlowerSeed"),
                (142.4, "142.4s GrandLeap"),
                (161.6, "161.6s ClimaxStar"),
            ]
            edges = [
                ("下半身", "上半身"), ("上半身", "上半身2"), ("上半身2", "首"), ("首", "頭"),
                ("上半身2", "左腕"), ("左腕", "左ひじ"), ("左ひじ", "左手首"),
                ("上半身2", "右腕"), ("右腕", "右ひじ"), ("右ひじ", "右手首"),
                ("下半身", "左足D"), ("左足D", "左ひざD"), ("左ひざD", "左足首D"), ("左足首D", "左足先EX"),
                ("下半身", "右足D"), ("右足D", "右ひざD"), ("右ひざD", "右足首D"), ("右足首D", "右足先EX"),
            ]
            fig, axes = plt.subplots(4, 4, figsize=(15, 14), facecolor="#151922")
            for ax, (st, label) in zip(axes.flat, sample_times):
                fi = min(n_frames - 1, int(round(st * FPS)))
                pts = fk_world(fi, key_plot_bones)
                ax.set_facecolor("#1c2230")
                ax.axhline(0.0, color="#667799", lw=1.0, ls="--", alpha=0.7)
                ax.axvline(0.0, color="#445066", lw=0.6, ls=":", alpha=0.5)
                for a, b in edges:
                    pa, pb = pts[a], pts[b]
                    col = "#55d5ff" if "左" in b else ("#ff88aa" if "右" in b else "#ffd888")
                    ax.plot([pa[0], pb[0]], [pa[1], pb[1]], color=col, lw=2.4, solid_capstyle="round")
                # Draw head circle
                hp = pts["頭"]
                circ = plt.Circle((hp[0], hp[1] + 0.08), 0.085, color="#ffe8d6", fill=False, lw=1.8)
                ax.add_patch(circ)
                ax.set_xlim(-0.85, 0.85)
                ax.set_ylim(-0.08, 1.80)
                ax.set_aspect("equal")
                ax.set_title(label, color="#eef2ff", fontsize=10, pad=4)
                ax.tick_params(colors="#8892aa", labelsize=7)
            fig.suptitle("Luo Tianyi - FengZhiZi Re-Choreographed Multi-Pose Sheet (Front View, Y=0 Floor)", color="#ffffff", fontsize=14, y=0.995)
            plt.tight_layout(rect=[0, 0, 1, 0.98])
            os.makedirs(os.path.dirname(preview_png), exist_ok=True)
            plt.savefig(preview_png, dpi=130)
            plt.close(fig)
            print(f"[preview] Saved contact sheet: {preview_png}")
        except Exception as exc:
            print(f"[warn] Contact sheet render failed: {exc}")

    ok = (nan_count == 0 and norm_err < 1e-4 and flip_count == 0 and max_wrist_y < 0.5 and max_loop_diff < 5.0 and min_toe_y >= -0.04)
    print(f"STATUS: {'PASS' if ok else 'WARN/CHECK'}")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--gltf", default=DEFAULT_GLTF)
    ap.add_argument("--bin", default=DEFAULT_BIN)
    ap.add_argument("--bgm", default=DEFAULT_BGM)
    ap.add_argument("--preview", default=None, help="Output PNG path for multi-pose contact sheet")
    ap.add_argument("--verify-only", action="store_true")
    args = ap.parse_args()

    if not args.verify_only:
        with open(args.gltf, "r", encoding="utf-8") as f:
            gltf = json.load(f)
        rig = RigInfo(gltf)
        keys = build_choreography()
        print(f"[choreo] Built {len(keys)} key poses across 12 sections (0.0s -> {keys[-1].t:.2f}s)")
        rot_tracks, trans_tracks = synthesize_animation(rig, keys, args.bgm)
        write_gltf_animation(args.gltf, args.bin, rot_tracks, trans_tracks)

    ok = verify_and_preview(args.gltf, args.bin, args.preview)
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
