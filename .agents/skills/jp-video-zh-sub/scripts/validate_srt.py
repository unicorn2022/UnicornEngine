import argparse
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

TS_RE = re.compile(r"^(\d{2}):(\d{2}):(\d{2}),(\d{3}) --> (\d{2}):(\d{2}):(\d{2}),(\d{3})$")


def to_sec(h, m, s, ms) -> float:
    return int(h) * 3600 + int(m) * 60 + int(s) + int(ms) / 1000.0


def main():
    parser = argparse.ArgumentParser(description="Validate generated external SRT subtitle file.")
    parser.add_argument("--srt", required=True, help="Path to SRT file to validate.")
    parser.add_argument("--max-duration", type=float, default=None, help="Optional video duration in seconds.")
    parser.add_argument("--bilingual", action="store_true", help="Expect bilingual subtitles (suppresses high kana ratio warning).")
    parser.add_argument("--ffmpeg", default=None, help="Optional explicit path to ffmpeg executable.")
    args = parser.parse_args()

    srt_path = pathlib.Path(args.srt)
    if not srt_path.exists():
        print(f"ERROR: File not found: {srt_path}", file=sys.stderr)
        sys.exit(1)

    raw = srt_path.read_bytes()
    if len(raw) == 0:
        print(f"ERROR: File is empty: {srt_path}", file=sys.stderr)
        sys.exit(1)

    has_bom = raw.startswith(b"\xef\xbb\xbf")
    try:
        text = raw.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        print(f"ERROR: Invalid UTF-8 encoding: {exc}", file=sys.stderr)
        sys.exit(1)

    blocks = [b for b in re.split(r"\r?\n\r?\n", text.strip()) if b.strip()]
    if not blocks:
        print("ERROR: No subtitle cues found.", file=sys.stderr)
        sys.exit(1)

    errors = []
    prev_end = 0.0
    empty_cues = 0
    token_artifacts = []
    kana_cues = []
    total_cjk = 0
    total_kana = 0
    min_start = None
    max_end = 0.0

    for i, blk in enumerate(blocks, 1):
        lines = blk.splitlines()
        if len(lines) < 3:
            errors.append(f"Block {i}: fewer than 3 lines ({lines!r})")
            continue
        if lines[0].strip() != str(i):
            errors.append(f"Block {i}: non-sequential index {lines[0]!r}")
        m = TS_RE.match(lines[1].strip())
        if not m:
            errors.append(f"Block {i}: invalid timestamp {lines[1]!r}")
            continue
        g = m.groups()
        st = to_sec(*g[:4])
        et = to_sec(*g[4:])
        if min_start is None:
            min_start = st
        if st < prev_end - 0.001:
            errors.append(f"Block {i}: non-monotonic timestamp {st:.3f} < {prev_end:.3f}")
        if et <= st:
            errors.append(f"Block {i}: end <= start ({st:.3f} >= {et:.3f})")
        if args.max_duration is not None and et > args.max_duration + 0.5:
            errors.append(f"Block {i}: end exceeds video duration ({et:.3f} > {args.max_duration:.3f})")
        prev_end = et
        max_end = max(max_end, et)

        body = "\n".join(lines[2:]).strip()
        if not body:
            empty_cues += 1
            errors.append(f"Block {i}: empty cue body")
        if any(tok in body for tok in ("<|", "|>", "<｜", "｜>")):
            token_artifacts.append((i, body))
            errors.append(f"Block {i}: special-token artifact found")

        cjk_n = sum(1 for ch in body if "\u4e00" <= ch <= "\u9fff")
        kana_n = sum(1 for ch in body if "\u3040" <= ch <= "\u30ff")
        total_cjk += cjk_n
        total_kana += kana_n
        if kana_n > 0:
            kana_cues.append((i, body))

    kana_ratio = total_kana / max(1, total_cjk + total_kana)
    print(f"File: {srt_path} ({len(raw)} bytes | UTF-8 BOM: {has_bom})")
    print(f"Cue count: {len(blocks)} | Span: {min_start:.3f}s -> {max_end:.3f}s")
    print(f"Errors: {len(errors)} | Empty cues: {empty_cues} | Token artifacts: {len(token_artifacts)}")
    print(f"CJK chars: {total_cjk} | Kana chars: {total_kana} | Kana ratio: {kana_ratio:.4%} | Cues with kana: {len(kana_cues)}")

    if not args.bilingual and kana_ratio > 0.05:
        print(f"WARNING: High untranslated kana ratio ({kana_ratio:.2%}). Inspect cues containing kana.")
    if kana_cues and not args.bilingual:
        print(f"Sample kana cues: {kana_cues[:5]}")
    if errors:
        print("Sample errors:", errors[:10], file=sys.stderr)

    ffmpeg_bin = args.ffmpeg or shutil.which("ffmpeg")
    if ffmpeg_bin:
        with tempfile.TemporaryDirectory() as tmpdir:
            tmp_out = pathlib.Path(tmpdir) / "verify.srt"
            proc = subprocess.run(
                [ffmpeg_bin, "-y", "-v", "error", "-i", str(srt_path), "-c:s", "srt", str(tmp_out)],
                capture_output=True,
                text=True,
            )
            if proc.returncode != 0:
                print(f"ERROR: ffmpeg SRT parse failed (exit {proc.returncode}): {proc.stderr.strip()}", file=sys.stderr)
                errors.append(f"ffmpeg parse failed with exit {proc.returncode}")
            else:
                print(f"ffmpeg SRT parse check: OK (exit 0)")
    else:
        print("ffmpeg not found; skipping ffmpeg SRT parse check.")

    if errors:
        sys.exit(1)
    print("VALIDATION_PASSED")


if __name__ == "__main__":
    main()
