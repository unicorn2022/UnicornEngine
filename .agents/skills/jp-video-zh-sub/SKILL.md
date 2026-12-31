---
name: jp-video-zh-sub
description: >-
  Generates external Simplified Chinese (or bilingual Chinese/Japanese) SRT subtitles
  for local Japanese movies and videos using a fully local GPU pipeline on Windows
  (FFmpeg audio extraction, faster-whisper large-v3-turbo-ct2 ASR, and
  tencent/HY-MT1.5-1.8B translation). Use when the user asks to add, generate, or
  translate Chinese external subtitles (.srt) for a local Japanese video file.
---

# Japanese Video to External Chinese Subtitle (`jp-video-zh-sub`)

Generate a matching-basename external `.srt` file (UTF-8 with BOM, CRLF) next to a local Japanese video so players like PotPlayer, VLC, and MPC-HC auto-load it. All intermediate files (extracted WAV, Japanese SRT/JSON, checkpoints) stay in a temporary/scratch directory—never in the video's folder.

## Scripts

- [`./scripts/setup_env.ps1`](./scripts/setup_env.ps1) — Idempotently creates/verifies the persistent Python 3.11 GPU venv (`%LOCALAPPDATA%\jp-video-zh-sub\venv`).
- [`./scripts/transcribe.py`](./scripts/transcribe.py) — Transcribes 16kHz mono WAV to Japanese SRT/JSON using `faster-whisper` (`deepdml/faster-whisper-large-v3-turbo-ct2`) on CUDA float16 with VAD and anti-hallucination post-processing.
- [`./scripts/translate.py`](./scripts/translate.py) — Translates Japanese segments JSON to Simplified Chinese (or `--bilingual`) SRT using `tencent/HY-MT1.5-1.8B` (bfloat16, batched, checkpoint-resumable).
- [`./scripts/validate_srt.py`](./scripts/validate_srt.py) — Validates indices, timestamps, encoding, token artifacts, CJK/kana ratio, and FFmpeg SRT parsing.

## Workflow

1. **Probe the video & choose scratch dir**
   - Always quote video paths and use `-LiteralPath` in PowerShell (paths often contain `!`, spaces, or CJK characters).
   - Run `ffprobe -v error -show_format -show_streams "<video_path>"` to record total duration (seconds) and confirm an audio stream exists.
   - Choose a scratch directory (e.g. session scratch dir or `$env:TEMP\jp-sub-<basename>`) for all temp files. Only write `<video_dir>\<video_basename>.srt` next to the video.

2. **Ensure GPU environment**
   ```powershell
   & "<skill_dir>\scripts\setup_env.ps1"
   ```
   - Prints `ENV_READY` immediately if `%LOCALAPPDATA%\jp-video-zh-sub\venv` is already configured and passes CUDA/CTranslate2/ONNXRuntime/Transformers checks.
   - Uses `uv` to install `torch` (cu124) and pinned Windows-stable packages on first run.

3. **Extract 16kHz mono WAV**
   ```powershell
   ffmpeg -y -v warning -stats -i "<video_path>" -vn -ac 1 -ar 16000 -c:a pcm_s16le "<scratch>\audio.wav"
   ```

4. **Transcribe Japanese audio (separate process)**
   ```powershell
   $env:PYTHONUNBUFFERED = "1"
   $py = "$env:LOCALAPPDATA\jp-video-zh-sub\venv\Scripts\python.exe"
   & $py "<skill_dir>\scripts\transcribe.py" `
     --input "<scratch>\audio.wav" `
     --out-srt "<scratch>\ja.srt" `
     --out-json "<scratch>\ja_segments.json" `
     --max-duration <duration_seconds>
   ```
   - Use a generous timeout (`NotificationTimeoutSeconds=900` for long movies).
   - Inspect printed stats: segment count, time span, 30-minute bucket distribution, and top repeated strings.

5. **Translate to Chinese SRT (separate process)**
   - Optional quick sanity check on first install: add `--smoke-test`.
   ```powershell
   $env:PYTHONUNBUFFERED = "1"
   $py = "$env:LOCALAPPDATA\jp-video-zh-sub\venv\Scripts\python.exe"
   & $py "<skill_dir>\scripts\translate.py" `
     --input-json "<scratch>\ja_segments.json" `
     --output-srt "<video_dir>\<video_basename>.srt" `
     --batch-size 16
   ```
   - Add `--bilingual` to emit Chinese on line 1 and original Japanese on line 2.
   - Automatic JSONL checkpointing (`<scratch>\zh_progress.jsonl`) resumes if interrupted.
   - Automatic CUDA OOM backoff halves `--batch-size` if VRAM runs tight.

6. **Validate output & confirm clean directory**
   ```powershell
   $py = "$env:LOCALAPPDATA\jp-video-zh-sub\venv\Scripts\python.exe"
   & $py "<skill_dir>\scripts\validate_srt.py" `
     --srt "<video_dir>\<video_basename>.srt" `
     --max-duration <duration_seconds>
   ```
   - Add `--bilingual` when validating bilingual subtitles.
   - Confirm exit code `0`, `VALIDATION_PASSED`, and that no temporary files were written to `<video_dir>`.
   - Report cue count, time coverage, and the `.srt` file link to the user.

## Known Windows & Model Pitfalls

- **CTranslate2 access violation (`0xC0000005`)**: `ctranslate2==4.9.5` crashes on Windows during Whisper model load even on CPU. Pin `ctranslate2==4.6.0` and `setuptools<81` (for `pkg_resources`).
- **ONNXRuntime import crash**: `onnxruntime==1.32.0` crashes with access violation on import inside `faster_whisper/vad.py`. Pin `onnxruntime==1.20.1`.
- **CUDA 12 / cuDNN 9 DLL discovery**: Even if older system CUDA (e.g. v11.8) is installed, `ctranslate2` requires `nvidia/cublas/bin` and `nvidia/cudnn/bin` registered via `os.add_dll_directory()` and prepended to `PATH` *before* importing `faster_whisper` or `ctranslate2` (handled at the top of `transcribe.py`).
- **HunYuan `token_type_ids` error**: `HunYuanDenseV1ForCausalLM` raises `ValueError: The following model_kwargs are not used by the model: ['token_type_ids']` in `model.generate()`. Always call `enc.pop("token_type_ids", None)` (handled in `translate.py`).
- **8GB VRAM limit**: Never load Whisper and `HY-MT1.5-1.8B` in the same Python process; always run transcription and translation sequentially in separate processes.
- **HuggingFace downloads**: Do not force `HF_ENDPOINT=https://hf-mirror.com` (often returns HTTP 429). Download directly from `huggingface.co` with retry/resume (`snapshot_download` retry loops are built into both Python scripts).
- **FFmpeg subtitle validation**: Do *not* use `ffmpeg -i sub.srt -f null -` (fails with exit `-22` because null muxer expects audio/video streams). Validate using `-c:s srt <temp.srt>` (handled in `validate_srt.py`).
- **Corrupt Whisper cache**: Avoid `mobiuslabsgmbh/faster-whisper-large-v3-turbo` if its cached `model.bin` is 0 bytes; default to `deepdml/faster-whisper-large-v3-turbo-ct2`.
