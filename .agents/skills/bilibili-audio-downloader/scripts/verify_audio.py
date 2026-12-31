import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

FALLBACK_FFPROBE = r"D:\Program\ffmpeg\ffmpeg-master-latest-win64-gpl\bin\ffprobe.exe"
VALID_CODECS = ("aac", "flac", "eac3")
AUDIO_EXTS = (".m4a", ".flac")
LEFTOVER_EXTS = (".tmp", ".m4s", ".jpg", ".part")


def resolve_ffprobe(explicit: str | None) -> str:
    if explicit:
        return explicit
    found = shutil.which("ffprobe")
    if found:
        return found
    if Path(FALLBACK_FFPROBE).exists():
        return FALLBACK_FFPROBE
    raise RuntimeError("ffprobe not found. Install ffmpeg/ffprobe or pass --ffprobe <path>.")


def probe_file(ffprobe_bin: str, fpath: Path) -> dict:
    res = subprocess.run(
        [ffprobe_bin, "-v", "error", "-show_format", "-show_streams", "-of", "json", str(fpath)],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if res.returncode != 0:
        raise RuntimeError(res.stderr.strip() or f"ffprobe returned {res.returncode}")
    return json.loads(res.stdout)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Verify integrity, codecs, bitrates, covers, and metadata of downloaded audio files."
    )
    parser.add_argument("--out-dir", required=True, help="Directory containing downloaded audio files")
    parser.add_argument("--report", help="Optional JSON report produced by download_bili_audio.py")
    parser.add_argument("--ffprobe", help="Explicit path to ffprobe executable")
    parser.add_argument(
        "--duration-tolerance",
        type=float,
        default=3.0,
        help="Report informational duration mismatch above this many seconds (default: 3.0)",
    )
    args = parser.parse_args()

    ffprobe_bin = resolve_ffprobe(args.ffprobe)
    out_dir = Path(args.out_dir)
    if not out_dir.is_dir():
        print(f"ERROR: Directory does not exist: {out_dir}")
        return 1

    all_entries = sorted(out_dir.iterdir())
    leftovers = [p.name for p in all_entries if p.is_file() and p.suffix.lower() in LEFTOVER_EXTS]
    disk_audio = [p for p in all_entries if p.is_file() and p.suffix.lower() in AUDIO_EXTS]
    print(f"Directory: {out_dir}")
    print(f"Total entries: {len(all_entries)} | Audio files: {len(disk_audio)} | Leftovers: {leftovers}")

    integrity_errors: list[str] = []
    if leftovers:
        integrity_errors.append(f"Leftover temporary files found: {leftovers}")

    report_rows: list[dict] = []
    if args.report:
        report_path = Path(args.report)
        if not report_path.exists():
            print(f"ERROR: Report file does not exist: {report_path}")
            return 1
        report_rows = json.loads(report_path.read_text(encoding="utf-8"))

    verified = 0
    failed_downloads: list[tuple] = []
    skipped_invalid: list[tuple] = []
    dur_notes: list[tuple] = []
    vip_hires: list[tuple] = []
    vip_dolby: list[tuple] = []
    exts: dict[str, int] = {}
    codecs: dict[str, int] = {}
    covers = 0
    total_bytes = 0
    audio_brs: list[int] = []
    fmt_brs: list[int] = []

    if report_rows:
        targets = []
        for row in report_rows:
            st = row.get("status")
            if row.get("hires_vip_gated"):
                vip_hires.append((row.get("index"), row.get("bvid"), row.get("title")))
            if row.get("dolby_vip_gated"):
                vip_dolby.append((row.get("index"), row.get("bvid"), row.get("title")))
            if st == "skipped_invalid":
                skipped_invalid.append((row.get("index"), row.get("bvid"), row.get("title")))
                continue
            if st == "error":
                failed_downloads.append((row.get("index"), row.get("bvid"), row.get("title"), row.get("error")))
                continue
            targets.append((out_dir / row["filename"], row))
    else:
        targets = [(p, None) for p in disk_audio]

    for fpath, row in targets:
        if not fpath.exists():
            integrity_errors.append(f"MISSING: {fpath.name}")
            continue
        try:
            info = probe_file(ffprobe_bin, fpath)
        except Exception as exc:
            integrity_errors.append(f"FFPROBE FAIL: {fpath.name} -> {exc}")
            continue

        fmt = info.get("format") or {}
        streams = info.get("streams") or []
        a_streams = [s for s in streams if s.get("codec_type") == "audio"]
        v_streams = [
            s for s in streams
            if s.get("codec_type") == "video" and (s.get("disposition") or {}).get("attached_pic") == 1
        ]

        errs = []
        if not a_streams:
            errs.append("no audio stream")
        else:
            codec = (a_streams[0].get("codec_name") or "").lower()
            if codec not in VALID_CODECS:
                errs.append(f"unexpected codec={codec}")
        size = int(fmt.get("size") or fpath.stat().st_size)
        if size <= 50_000:
            errs.append(f"file too small ({size} B)")
        br = int(fmt.get("bit_rate") or 0)
        if br <= 0:
            errs.append(f"invalid bit_rate ({br})")
        tags = fmt.get("tags") or {}
        if not tags.get("title"):
            errs.append("missing format.tags.title")

        if errs:
            integrity_errors.append(f"{fpath.name}: {', '.join(errs)}")
            continue

        verified += 1
        total_bytes += size
        fmt_brs.append(br)
        codec = (a_streams[0].get("codec_name") or "").lower()
        codecs[codec] = codecs.get(codec, 0) + 1
        if a_streams[0].get("bit_rate"):
            audio_brs.append(int(a_streams[0]["bit_rate"]))
        if v_streams:
            covers += 1
        ext = fpath.suffix.lower()
        exts[ext] = exts.get(ext, 0) + 1

        if row and row.get("expected_duration_ms"):
            dur = float(fmt.get("duration") or 0)
            exp = float(row["expected_duration_ms"]) / 1000.0
            diff = dur - exp
            if abs(diff) > args.duration_tolerance:
                dur_notes.append((row.get("index"), row.get("bvid"), fpath.name, round(dur, 2), round(exp, 2), round(diff, 2)))

    expected_total = len(targets)
    print(f"Verified audio files: {verified}/{expected_total}")
    print(f"Extensions: {exts} | Codecs: {codecs} | Cover art: {covers}/{verified}")
    print(f"Total size: {total_bytes / (1024 * 1024):.2f} MB ({total_bytes:,} bytes)")
    if audio_brs:
        print(
            f"Audio bitrate (kbps): min={min(audio_brs)/1000:.1f}, "
            f"max={max(audio_brs)/1000:.1f}, avg={sum(audio_brs)/len(audio_brs)/1000:.1f}"
        )
    if fmt_brs:
        print(
            f"Container bitrate (kbps): min={min(fmt_brs)/1000:.1f}, "
            f"max={max(fmt_brs)/1000:.1f}, avg={sum(fmt_brs)/len(fmt_brs)/1000:.1f}"
        )

    if skipped_invalid:
        print(f"Skipped invalid/expired ({len(skipped_invalid)}):")
        for x in skipped_invalid:
            print(" ", x)
    if failed_downloads:
        print(f"Unfetched/failed rows in report ({len(failed_downloads)}):")
        for x in failed_downloads:
            print(" ", x)
    if dur_notes:
        print(f"Duration notes (> ±{args.duration_tolerance:.1f}s, {len(dur_notes)}):")
        for x in dur_notes:
            print(" ", x)
    if vip_hires:
        print(f"Hi-Res VIP-gated tracks ({len(vip_hires)}):")
        for x in vip_hires:
            print(" ", x)
    if vip_dolby:
        print(f"Dolby VIP-gated tracks ({len(vip_dolby)}):")
        for x in vip_dolby:
            print(" ", x)

    if integrity_errors:
        print(f"INTEGRITY ERRORS ({len(integrity_errors)}):")
        for err in integrity_errors:
            print(" ", err)
        return 1

    print("Integrity check: PASSED")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
