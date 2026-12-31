#!/usr/bin/env python3
"""
UnicornEngine automated visual regression suite (M9).
Renders deterministic camera presets via UnicornGame.exe, verifies zero
Vulkan Validation Errors (including Synchronization Validation when enabled),
computes SSIM / PSNR against golden references, and writes a Markdown report
plus amplified diff heatmaps on failure.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import time
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from PIL import Image


@dataclass
class RegressionCase:
    name: str
    preset: int
    scene: str
    extra_args: list[str]
    compare_golden: bool = True
    frames: int = 24
    width: int = 1280
    height: int = 720
    max_seam_1px: float = 2.0
    max_seam_2px: float = 3.0


@dataclass
class ImageHealth:
    invalid_pixels: int
    mean_luma: float
    clipped_pct: float
    seam_1px: float
    seam_2px: float
    passed: bool
    reasons: list[str]


def evaluate_image_health(
    png_path: Path,
    min_mean_luma: float = 5.0,
    max_clipped_pct: float = 35.0,
    max_seam_1px: float = 2.0,
    max_seam_2px: float = 3.0,
) -> ImageHealth:
    rgba = np.asarray(Image.open(png_path).convert("RGBA"))
    finite_ok = bool(np.isfinite(rgba).all())
    # ToneMappingACES marks HDR NaN/Inf pixels with alpha=0 sentinel
    invalid_pixels = int((rgba[..., 3] < 255).sum()) if finite_ok else int(rgba.shape[0] * rgba.shape[1])

    rgb = rgba[..., :3].astype(np.float64)
    lum = 0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] + 0.0722 * rgb[..., 2]
    mean_luma = float(lum.mean())
    clipped_pct = float((lum > 250.0).mean() * 100.0)
    seam_1px = float(np.max(np.abs(np.median(np.diff(lum, axis=0), axis=1)))) if lum.shape[0] >= 2 else 0.0
    seam_2px = float(np.max(np.abs(np.median(lum[2:, :] - lum[:-2, :], axis=1)))) if lum.shape[0] >= 3 else 0.0

    reasons: list[str] = []
    if not finite_ok or invalid_pixels > 0:
        reasons.append(f"nan_or_inf={invalid_pixels}")
    if mean_luma < min_mean_luma:
        reasons.append(f"too_dark({mean_luma:.1f}<{min_mean_luma:.1f})")
    if clipped_pct > max_clipped_pct:
        reasons.append(f"overexposed({clipped_pct:.2f}%>{max_clipped_pct:.1f}%)")
    if seam_1px > max_seam_1px:
        reasons.append(f"seam_1px({seam_1px:.2f}>{max_seam_1px:.2f})")
    if seam_2px > max_seam_2px:
        reasons.append(f"seam_2px({seam_2px:.2f}>{max_seam_2px:.2f})")

    return ImageHealth(
        invalid_pixels=invalid_pixels,
        mean_luma=mean_luma,
        clipped_pct=clipped_pct,
        seam_1px=seam_1px,
        seam_2px=seam_2px,
        passed=(len(reasons) == 0),
        reasons=reasons,
    )


DEFAULT_CASES = [
    RegressionCase("sponza_preset0_atrium_gi", 0, "Content/Scenes/Sponza/Sponza.uscene", ["--gi", "hybrid", "--taa", "on"]),
    RegressionCase("sponza_preset1_sky_cloud", 1, "Content/Scenes/Sponza/Sponza.uscene", ["--gi", "hybrid", "--taa", "on"]),
    RegressionCase("sponza_preset2_shadows", 2, "Content/Scenes/Sponza/Sponza.uscene", ["--gi", "hybrid", "--taa", "on"]),
    RegressionCase("sponza_preset3_dynamic_fx", 3, "Content/Scenes/Sponza/Sponza.uscene", ["--gi", "hybrid", "--taa", "on"]),
    RegressionCase(
        "sponza_preset0_taa_off_smoke",
        0,
        "Content/Scenes/Sponza/Sponza.uscene",
        ["--gi", "hybrid", "--taa", "off"],
        compare_golden=False,
        frames=8,
    ),
    RegressionCase(
        "cornell_restir_smoke",
        0,
        "Content/Scenes/CornellBox/CornellBox.uscene",
        ["--gi", "restir", "--taa", "on"],
        compare_golden=False,
        frames=24,
        max_seam_1px=3.5,
        max_seam_2px=5.5,
    ),
    RegressionCase(
        "cornell_ssgi_smoke",
        0,
        "Content/Scenes/CornellBox/CornellBox.uscene",
        ["--gi", "ssgi", "--taa", "on"],
        compare_golden=False,
        frames=24,
        max_seam_1px=3.5,
        max_seam_2px=5.5,
    ),
    RegressionCase(
        "cornell_ddgi_smoke",
        0,
        "Content/Scenes/CornellBox/CornellBox.uscene",
        ["--gi", "ddgi", "--taa", "on"],
        compare_golden=False,
        frames=24,
        max_seam_1px=3.5,
        max_seam_2px=5.5,
    ),
    RegressionCase(
        "cornell_pathtrace_reblur",
        0,
        "Content/Scenes/CornellBox/CornellBox.uscene",
        ["--pipeline", "pathtrace", "--pt-core", "unbiased", "--pt-denoiser", "reblur", "--pt-spp", "2", "--pt-bounces", "4"],
        compare_golden=False,
        frames=16,
        max_seam_1px=3.5,
        max_seam_2px=5.5,
    ),
    RegressionCase(
        "cornell_restirpt_reblur",
        0,
        "Content/Scenes/CornellBox/CornellBox.uscene",
        ["--pipeline", "pathtrace", "--pt-core", "restirpt", "--pt-accum", "off", "--pt-denoiser", "reblur", "--pt-spp", "1", "--pt-bounces", "4"],
        compare_golden=False,
        frames=16,
        max_seam_1px=3.5,
        max_seam_2px=5.5,
    ),
    RegressionCase(
        "sponza_dlss_dlrr_pipeline",
        0,
        "Content/Scenes/Sponza/Sponza.uscene",
        ["--gi", "restir", "--denoiser", "dlrr", "--taa", "dlss", "--dlss-quality", "quality"],
        compare_golden=False,
        frames=12,
        max_seam_1px=3.0,
        max_seam_2px=4.5,
    ),
]


def _gaussian_kernel_1d(size: int = 11, sigma: float = 1.5) -> np.ndarray:
    coords = np.arange(size, dtype=np.float64) - (size - 1) * 0.5
    kernel = np.exp(-(coords * coords) / (2.0 * sigma * sigma))
    return kernel / kernel.sum()


def _conv2d_separable(img: np.ndarray, kernel: np.ndarray) -> np.ndarray:
    pad = len(kernel) // 2
    padded = np.pad(img, ((pad, pad), (pad, pad)), mode="reflect")
    horiz = np.zeros_like(img, dtype=np.float64)
    for k_idx, w in enumerate(kernel):
        horiz += w * padded[pad : pad + img.shape[0], k_idx : k_idx + img.shape[1]]
    padded_h = np.pad(horiz, ((pad, pad), (0, 0)), mode="reflect")
    out = np.zeros_like(img, dtype=np.float64)
    for k_idx, w in enumerate(kernel):
        out += w * padded_h[k_idx : k_idx + img.shape[0], :]
    return out


def compute_ssim(img_a: np.ndarray, img_b: np.ndarray) -> float:
    # Luminance in [0, 255]
    a = 0.2126 * img_a[..., 0] + 0.7152 * img_a[..., 1] + 0.0722 * img_a[..., 2]
    b = 0.2126 * img_b[..., 0] + 0.7152 * img_b[..., 1] + 0.0722 * img_b[..., 2]
    a = a.astype(np.float64)
    b = b.astype(np.float64)

    kernel = _gaussian_kernel_1d(11, 1.5)
    mu_a = _conv2d_separable(a, kernel)
    mu_b = _conv2d_separable(b, kernel)

    mu_a2 = mu_a * mu_a
    mu_b2 = mu_b * mu_b
    mu_ab = mu_a * mu_b

    sigma_a2 = _conv2d_separable(a * a, kernel) - mu_a2
    sigma_b2 = _conv2d_separable(b * b, kernel) - mu_b2
    sigma_ab = _conv2d_separable(a * b, kernel) - mu_ab

    c1 = (0.01 * 255.0) ** 2
    c2 = (0.03 * 255.0) ** 2
    ssim_map = ((2.0 * mu_ab + c1) * (2.0 * sigma_ab + c2)) / (
        (mu_a2 + mu_b2 + c1) * (sigma_a2 + sigma_b2 + c2) + 1e-12
    )
    return float(np.mean(ssim_map))


def compute_psnr(img_a: np.ndarray, img_b: np.ndarray) -> float:
    diff = img_a.astype(np.float64) - img_b.astype(np.float64)
    mse = float(np.mean(diff * diff))
    if mse <= 1e-12:
        return 99.99
    return float(20.0 * np.log10(255.0 / np.sqrt(mse)))


def save_diff_heatmap(img_a: np.ndarray, img_b: np.ndarray, out_path: Path, gain: float = 8.0) -> None:
    diff = np.abs(img_a.astype(np.float32) - img_b.astype(np.float32)).mean(axis=2)
    amp = np.clip((diff * gain) / 255.0, 0.0, 1.0)
    heat = np.zeros((diff.shape[0], diff.shape[1], 3), dtype=np.uint8)
    heat[..., 0] = np.clip(amp * 2.0 * 255.0, 0, 255).astype(np.uint8)
    heat[..., 1] = np.clip((1.0 - np.abs(amp - 0.5) * 2.0) * 255.0, 0, 255).astype(np.uint8)
    heat[..., 2] = np.clip((1.0 - amp * 2.0) * 255.0, 0, 255).astype(np.uint8)
    Image.fromarray(heat, mode="RGB").save(out_path)


def find_game_exe(repo_root: Path, explicit: str | None) -> Path:
    if explicit:
        return Path(explicit).resolve()
    candidates = [
        repo_root / "build-vs/bin/RelWithDebInfo/UnicornGame.exe",
        repo_root / "build-vs/bin/Release/UnicornGame.exe",
        repo_root / "build/bin/UnicornGame.exe",
        repo_root / "build/bin/UnicornGame",
    ]
    for c in candidates:
        if c.exists():
            return c
    raise FileNotFoundError("Could not locate UnicornGame executable. Pass --exe <path>.")


def parse_validation_errors(output: str) -> int:
    matches = re.findall(r"ValidationErrors=(\d+)", output)
    if not matches:
        return -1
    return int(matches[-1])


def main() -> int:
    parser = argparse.ArgumentParser(description="UnicornEngine visual regression runner")
    parser.add_argument("--exe", default=None, help="Path to UnicornGame executable")
    parser.add_argument("--golden-dir", default="Tests/regression/golden", help="Golden PNG directory")
    parser.add_argument("--output-dir", default="Tests/regression/output", help="Output PNG & report directory")
    parser.add_argument("--update-golden", action="store_true", help="Render and overwrite golden reference PNGs")
    parser.add_argument("--ssim-threshold", type=float, default=0.985, help="Minimum passing SSIM")
    parser.add_argument("--gt-compare", action="store_true", help="Compare Raster ReSTIR GI against standalone Pure Path Tracing 256 SPP Ground Truth")
    args = parser.parse_args()

    repo_root = Path(__file__).resolve().parent.parent.parent
    exe = find_game_exe(repo_root, args.exe)
    golden_dir = (repo_root / args.golden_dir).resolve()
    output_dir = (repo_root / args.output_dir).resolve()
    golden_dir.mkdir(parents=True, exist_ok=True)
    output_dir.mkdir(parents=True, exist_ok=True)

    env = os.environ.copy()
    env.setdefault("UNICORN_SYNC_VALIDATION", "1")
    vk_sdk = env.get("VULKAN_SDK")
    if vk_sdk:
        layer_bin = Path(vk_sdk) / "Bin"
        if layer_bin.exists():
            env.setdefault("VK_ADD_LAYER_PATH", str(layer_bin))

    t_start = time.monotonic()
    if args.gt_compare:
        scene_path = (repo_root / "Content/Scenes/CornellBox/CornellBox.uscene").resolve()
        gt_png = output_dir / "gt_cornell_256spp.png"
        rt_png = output_dir / "raster_cornell_restir.png"
        for label, out_png, extra in [
            ("PurePathTracing (256 SPP)", gt_png, ["--pipeline", "pathtrace", "--pt-spp", "4", "--pt-bounces", "8", "--pt-accum-frames", "64"]),
            ("Rasterization (ReSTIR GI)", rt_png, ["--pipeline", "raster", "--gi", "restir", "--taa", "on", "--smoke-frames", "32"]),
        ]:
            cmd = [str(exe), "--scene", str(scene_path), "--camera-preset", "0", "--width", "960", "--height", "540", "--dump-frame", str(out_png), *extra]
            proc = subprocess.run(cmd, cwd=str(repo_root), env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
            combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
            val_err = parse_validation_errors(combined)
            print(f"[GT-Compare] {label}: rc={proc.returncode} ValErr={val_err} -> {out_png.name}")
            if proc.returncode != 0 or val_err != 0 or not out_png.exists():
                return 1
        img_gt_u8 = np.asarray(Image.open(gt_png).convert("RGB"))
        img_rt_u8 = np.asarray(Image.open(rt_png).convert("RGB"))
        img_gt = img_gt_u8.astype(np.float64)
        img_rt = img_rt_u8.astype(np.float64)
        diff = img_rt - img_gt
        rmse = float(np.sqrt(np.mean(diff * diff)))
        mae = float(np.mean(np.abs(diff)))
        psnr = compute_psnr(img_gt_u8, img_rt_u8)
        ssim = compute_ssim(img_gt_u8, img_rt_u8)
        gt_luma = float(np.mean(0.2126 * img_gt[..., 0] + 0.7152 * img_gt[..., 1] + 0.0722 * img_gt[..., 2]))
        rt_luma = float(np.mean(0.2126 * img_rt[..., 0] + 0.7152 * img_rt[..., 1] + 0.0722 * img_rt[..., 2]))
        report_md = output_dir / "gt_comparison_report.md"
        lines = [
            "# M23 Ground Truth Comparison Report (CornellBox)",
            "",
            "| Metric | Value |",
            "| :--- | :---: |",
            f"| Pure Path Tracing (256 SPP) Mean Luma | `{gt_luma:.2f}` |",
            f"| Rasterization (ReSTIR GI) Mean Luma | `{rt_luma:.2f}` |",
            f"| RMSE | `{rmse:.3f}` |",
            f"| MAE | `{mae:.3f}` |",
            f"| PSNR | `{psnr:.2f} dB` |",
            f"| SSIM | `{ssim:.5f}` |",
            "",
        ]
        report_md.write_text("\n".join(lines), encoding="utf-8")
        print("\n".join(lines))
        return 0

    rows: list[str] = []
    all_passed = True

    print(f"[Regression] Executable: {exe}")
    print(f"[Regression] Mode: {'UPDATE GOLDEN' if args.update_golden else 'VERIFY'} | SSIM >= {args.ssim_threshold:.3f}")

    for case in DEFAULT_CASES:
        target_png = (golden_dir if (args.update_golden and case.compare_golden) else output_dir) / f"{case.name}.png"
        scene_path = (repo_root / case.scene).resolve()
        cmd = [
            str(exe),
            "--scene",
            str(scene_path),
            "--camera-preset",
            str(case.preset),
            "--width",
            str(case.width),
            "--height",
            str(case.height),
            "--smoke-frames",
            str(case.frames),
            "--dump-frame",
            str(target_png),
            *case.extra_args,
        ]
        t0 = time.monotonic()
        proc = subprocess.run(cmd, cwd=str(repo_root), env=env, capture_output=True, text=True, encoding="utf-8", errors="replace")
        dt = time.monotonic() - t0
        combined = (proc.stdout or "") + "\n" + (proc.stderr or "")
        val_errors = parse_validation_errors(combined)
        case_ok = (proc.returncode == 0) and (val_errors == 0) and target_png.exists()

        ssim_str = "-"
        psnr_str = "-"
        health_str = "-"
        note = ""
        notes: list[str] = []

        if case_ok:
            health = evaluate_image_health(
                target_png,
                max_seam_1px=case.max_seam_1px,
                max_seam_2px=case.max_seam_2px,
            )
            health_str = (
                f"nan={health.invalid_pixels} luma={health.mean_luma:.1f} "
                f"clip={health.clipped_pct:.2f}% seam={health.seam_1px:.2f}/{health.seam_2px:.2f}"
            )
            if not health.passed:
                case_ok = False
                notes.extend(health.reasons)

        golden_png = golden_dir / f"{case.name}.png"
        should_compare_golden = case.compare_golden or golden_png.exists()
        if case_ok and should_compare_golden and not args.update_golden:
            if not golden_png.exists():
                case_ok = False
                notes.append("missing golden")
            else:
                img_ref = np.asarray(Image.open(golden_png).convert("RGB"))
                img_cur = np.asarray(Image.open(target_png).convert("RGB"))
                if img_ref.shape != img_cur.shape:
                    case_ok = False
                    notes.append(f"size mismatch {img_cur.shape} != {img_ref.shape}")
                else:
                    ssim = compute_ssim(img_ref, img_cur)
                    psnr = compute_psnr(img_ref, img_cur)
                    ssim_str = f"{ssim:.5f}"
                    psnr_str = f"{psnr:.2f} dB"
                    if ssim < args.ssim_threshold:
                        case_ok = False
                        diff_png = output_dir / f"{case.name}_diff.png"
                        save_diff_heatmap(img_ref, img_cur, diff_png)
                        notes.append(f"diff saved: {diff_png.name}")
        elif not case_ok and not notes:
            notes.append(f"exit={proc.returncode}, val={val_errors}")

        note = "; ".join(notes)
        status = "PASS" if case_ok else "FAIL"
        all_passed = all_passed and case_ok
        print(f"  [{status}] {case.name:<30} {dt:5.2f}s | ValErr={val_errors} | SSIM={ssim_str} | PSNR={psnr_str} | {health_str} {note}")
        rows.append(
            f"| `{case.name}` | {status} | {dt:.2f}s | {val_errors} | {ssim_str} | {psnr_str} | `{health_str}` | {note} |"
        )

    total_sec = time.monotonic() - t_start
    report_path = output_dir / "regression_report.md"
    report = [
        "# UnicornEngine Visual Regression Report",
        "",
        f"- **Mode**: `{'update-golden' if args.update_golden else 'verify'}`",
        f"- **Total Time**: `{total_sec:.2f}s`",
        f"- **SSIM Threshold**: `{args.ssim_threshold:.3f}`",
        f"- **Overall**: `{'PASS' if all_passed else 'FAIL'}`",
        "",
        "| Case | Status | Time | ValidationErrors | SSIM | PSNR | Health (NaN/Luma/Clip/Seam) | Note |",
        "| :--- | :---: | :---: | :---: | :---: | :---: | :--- | :--- |",
        *rows,
        "",
    ]
    report_path.write_text("\n".join(report), encoding="utf-8")
    print(f"[Regression] Report: {report_path} (Total {total_sec:.2f}s)")
    return 0 if all_passed else 1


if __name__ == "__main__":
    sys.exit(main())
