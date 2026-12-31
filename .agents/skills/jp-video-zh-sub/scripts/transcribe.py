import argparse
import collections
import json
import os
import pathlib
import sys
import time

# Register CUDA/cuDNN DLL directories from venv BEFORE importing faster_whisper/ctranslate2
sp = pathlib.Path(sys.prefix) / "Lib" / "site-packages"
for rel in ("nvidia/cublas/bin", "nvidia/cudnn/bin"):
    dll_dir = sp / rel
    if dll_dir.exists():
        os.add_dll_directory(str(dll_dir))
        os.environ["PATH"] = str(dll_dir) + os.pathsep + os.environ.get("PATH", "")

from faster_whisper import WhisperModel
from huggingface_hub import snapshot_download

PHANTOM_EXACT = {
    "ご視聴ありがとうございました",
    "チャンネル登録よろしくお願いします",
    "字幕",
    "視聴ありがとうございました",
    "お疲れ様でした",
    "おつかれさまでした",
    "チャンネル登録",
    "高評価よろしくお願いします",
}


def fmt_ts(seconds: float) -> str:
    ms_total = max(0, int(round(seconds * 1000)))
    h, rem = divmod(ms_total, 3600000)
    m, rem = divmod(rem, 60000)
    s, ms = divmod(rem, 1000)
    return f"{h:02d}:{m:02d}:{s:02d},{ms:03d}"


def normalize_for_phantom(text: str) -> str:
    return text.strip().rstrip("。．.!！?？♪…").strip()


def resolve_model_path(model_spec: str, max_attempts: int = 10, backoff_s: float = 3.0) -> str:
    local = pathlib.Path(model_spec)
    if local.exists():
        return str(local)
    if "/" not in model_spec:
        return model_spec

    last_err = None
    for attempt in range(1, max_attempts + 1):
        try:
            print(f"Downloading/verifying Whisper model {model_spec} (attempt {attempt}/{max_attempts})...", flush=True)
            path = snapshot_download(repo_id=model_spec)
            return path
        except Exception as exc:
            last_err = exc
            print(f"Download attempt {attempt} failed: {type(exc).__name__}: {str(exc)[:200]}", flush=True)
            if attempt < max_attempts:
                time.sleep(backoff_s)
    raise RuntimeError(f"Failed to download {model_spec} after {max_attempts} attempts: {last_err}")


def post_process(raw_segments, max_duration: float):
    filtered = []
    dropped_phantom = 0
    dropped_empty = 0

    for seg in raw_segments:
        text = seg["text"].strip()
        if not text:
            dropped_empty += 1
            continue
        norm = normalize_for_phantom(text)
        if norm in PHANTOM_EXACT and (seg["no_speech_prob"] > 0.6 or seg["avg_logprob"] < -0.8):
            dropped_phantom += 1
            continue
        filtered.append(seg)

    # Collapse stuck-loop runs where the exact same short text repeats >= 4 consecutive times (keep at most 2)
    collapsed = []
    dropped_loop = 0
    i = 0
    n = len(filtered)
    while i < n:
        j = i + 1
        cur_text = filtered[i]["text"].strip()
        while j < n and filtered[j]["text"].strip() == cur_text:
            j += 1
        run_len = j - i
        if run_len >= 4 and len(cur_text) <= 20:
            collapsed.extend(filtered[i : i + 2])
            dropped_loop += run_len - 2
        else:
            collapsed.extend(filtered[i:j])
        i = j

    # Ensure valid monotonic non-overlapping timestamps
    final = []
    prev_end = 0.0
    for seg in collapsed:
        start = float(seg["start"])
        end = float(seg["end"])
        if start < prev_end:
            start = prev_end
        if end > max_duration:
            end = max_duration
        if end <= start:
            continue
        final.append({
            "index": len(final) + 1,
            "start": round(start, 3),
            "end": round(end, 3),
            "text": seg["text"].strip(),
        })
        prev_end = end

    print(
        f"Post-process: raw={len(raw_segments)}, dropped_empty={dropped_empty}, "
        f"dropped_phantom={dropped_phantom}, dropped_loop={dropped_loop}, final={len(final)}",
        flush=True,
    )
    return final


def write_srt(segments, path: pathlib.Path):
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = []
    for seg in segments:
        lines.append(str(seg["index"]))
        lines.append(f"{fmt_ts(seg['start'])} --> {fmt_ts(seg['end'])}")
        lines.append(seg["text"])
        lines.append("")
    path.write_text("\n".join(lines), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description="Transcribe Japanese audio to SRT/JSON using faster-whisper on CUDA.")
    parser.add_argument("--input", required=True, help="Path to 16kHz mono WAV audio file.")
    parser.add_argument("--out-srt", required=True, help="Output Japanese SRT path.")
    parser.add_argument("--out-json", required=True, help="Output JSON segments path.")
    parser.add_argument("--model", default="deepdml/faster-whisper-large-v3-turbo-ct2", help="HF repo ID or local CT2 model path.")
    parser.add_argument("--device", default="cuda", help="Device for faster-whisper (default: cuda).")
    parser.add_argument("--compute-type", default="float16", help="Compute type (default: float16).")
    parser.add_argument("--beam-size", type=int, default=5, help="Beam size (default: 5).")
    parser.add_argument("--vad-threshold", type=float, default=0.45, help="VAD threshold (default: 0.45).")
    parser.add_argument("--max-duration", type=float, default=None, help="Optional max duration clamp in seconds (defaults to audio duration).")
    args = parser.parse_args()

    audio_path = pathlib.Path(args.input)
    out_srt = pathlib.Path(args.out_srt)
    out_json = pathlib.Path(args.out_json)

    t0 = time.time()
    model_path = resolve_model_path(args.model)
    print(f"Loading WhisperModel from {model_path} on {args.device} ({args.compute_type})...", flush=True)
    model = WhisperModel(model_path, device=args.device, compute_type=args.compute_type)
    print(f"Model loaded in {time.time() - t0:.1f}s. Starting transcription of {audio_path}...", flush=True)

    segments_gen, info = model.transcribe(
        str(audio_path),
        language="ja",
        task="transcribe",
        beam_size=args.beam_size,
        vad_filter=True,
        vad_parameters=dict(
            min_silence_duration_ms=500,
            speech_pad_ms=250,
            threshold=args.vad_threshold,
        ),
        condition_on_previous_text=False,
        hallucination_silence_threshold=2.0,
        no_speech_threshold=0.6,
        log_prob_threshold=-1.0,
        compression_ratio_threshold=2.2,
        repetition_penalty=1.05,
    )
    max_dur = float(args.max_duration) if args.max_duration is not None else float(info.duration)
    print(
        f"Detected language: {info.language} (prob={info.language_probability:.3f}), "
        f"duration={info.duration:.2f}s, clamp={max_dur:.2f}s",
        flush=True,
    )

    raw_segments = []
    t_trans = time.time()
    for seg in segments_gen:
        raw_segments.append({
            "start": float(seg.start),
            "end": float(seg.end),
            "text": seg.text,
            "no_speech_prob": float(seg.no_speech_prob),
            "avg_logprob": float(seg.avg_logprob),
        })
        if len(raw_segments) % 50 == 0:
            elapsed = time.time() - t_trans
            pct = (seg.end / max_dur * 100.0) if max_dur > 0 else 0.0
            print(
                f"[ASR] {len(raw_segments)} segments | audio {seg.end:.1f}s / {max_dur:.0f}s "
                f"({pct:.1f}%) | elapsed {elapsed:.1f}s",
                flush=True,
            )

    print(f"Transcription finished in {time.time() - t_trans:.1f}s. Total raw segments: {len(raw_segments)}", flush=True)
    final = post_process(raw_segments, max_dur)

    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(final, ensure_ascii=False, indent=2), encoding="utf-8")
    write_srt(final, out_srt)

    if final:
        print(
            f"Saved {len(final)} segments to {out_srt} and {out_json}. "
            f"Span: {fmt_ts(final[0]['start'])} -> {fmt_ts(final[-1]['end'])}",
            flush=True,
        )
        num_buckets = max(1, int(max_dur // 1800) + 1)
        buckets = [0] * num_buckets
        for s in final:
            b = min(num_buckets - 1, int(s["start"] // 1800))
            buckets[b] += 1
        print(f"Segments per 30min bucket: {buckets}", flush=True)
        top_rep = collections.Counter(s["text"] for s in final).most_common(10)
        print(f"Top 10 repeated: {top_rep}", flush=True)
    else:
        print("WARNING: No segments produced!", flush=True)


if __name__ == "__main__":
    main()
