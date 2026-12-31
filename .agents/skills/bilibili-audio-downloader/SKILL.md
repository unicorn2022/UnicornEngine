---
name: bilibili-audio-downloader
description: >-
  Use this skill when the user asks to download audio or music tracks from a
  Bilibili (B站) favorite list (收藏夹) or single video URL/BV ID in the highest
  available lossless/zero-re-encoding quality, named after each video title,
  with cover art, metadata, and ffprobe verification.
---

# Bilibili Audio Downloader

Download Bilibili favlist or single-video audio tracks with zero secondary
transcoding (`ffmpeg -c:a copy`), embedded cover art and tags, and full
`ffprobe` verification.

## Prerequisites & Environment Notes

- **Python** with `requests` installed.
  - On Windows in this environment, invoke
    `C:\Users\Admin\AppData\Local\Programs\Python\Python311\python.exe` instead
    of bare `python` (the WindowsApps alias can hit `Access is denied` inside
    the sandbox).
- **`ffmpeg` and `ffprobe`** on `PATH` (scripts also fall back to
  `D:\Program\ffmpeg\ffmpeg-master-latest-win64-gpl\bin\`).
- **Network access**: API and CDN calls require network access
  (`BypassSandbox: true`); local `ffprobe` verification runs inside the sandbox.
- **Optional VIP authentication**: Set the `SESSDATA` environment variable
  before running to unlock Bilibili 大会员 Hi-Res FLAC (`30251`), Dolby (`30250`),
  or OGV tracks. Never hardcode or echo cookie values in logs or commands.

## Lossless Policy

- Always extract the highest available DASH audio stream via bit-exact stream
  copy (`-c:a copy`, zero re-encoding):
  1. `30251` Hi-Res FLAC (`dash.flac.audio`) -> `.flac`
  2. `30250` Dolby (`dash.dolby.audio`) -> `.m4a`
  3. Highest `(id, bandwidth)` in `dash.audio` (typically `30280` AAC-LC) -> `.m4a`
- **Never** transcode AAC into fake WAV or FLAC.
- Embed video cover art (`-c:v mjpeg -disposition:v:0 attached_pic`) and tags
  (`title`, `artist`, `album`, `comment=https://www.bilibili.com/video/<bvid>`),
  falling back automatically to audio-only copy if cover fetch/mux fails.

## Workflow

Scripts live alongside this file:
- [download_bili_audio.py](./scripts/download_bili_audio.py)
- [verify_audio.py](./scripts/verify_audio.py)

### 1. Inspect the target first (`--inspect-only`)

Check total item count, invalid/expired videos, OGV/bangumi items, and any
multi-page videos before downloading:

```powershell
& 'C:\Users\Admin\AppData\Local\Programs\Python\Python311\python.exe' `
  '.agents\skills\bilibili-audio-downloader\scripts\download_bili_audio.py' `
  --inspect-only `
  --url '<favlist_or_video_url>'
```

Decide whether to pass `--all-pages`:
- **Pass `--all-pages`** when multi-page videos contain distinct songs or
  versions (e.g., series compilations, instrumental/vocal pairs, multilingual
  versions). Files are named `<title> - P<nn> <part><ext>`.
- **Omit `--all-pages`** when extra pages are duplicate-audio PVs (or note P2+
  to the user afterward).

### 2. Download audio tracks

Always put `--report` in a scratch directory (not inside `--out-dir`) so the
output music folder stays clean:

```powershell
& 'C:\Users\Admin\AppData\Local\Programs\Python\Python311\python.exe' `
  '.agents\skills\bilibili-audio-downloader\scripts\download_bili_audio.py' `
  --url '<favlist_or_video_url>' `
  --out-dir '<target_dir>' `
  --report '<scratch_dir>\download_report.json' `
  --all-pages `
  --workers 4
```

- You may also pass `--media-id <fid>` or `--bvid <BV...>` instead of `--url`.
- The downloader is idempotent: existing non-empty destination files are
  skipped. If transient network/CDN errors occur, re-run the exact same command
  once.
- Temporary `.m4s`, cover `.jpg`, and intermediate remux files are created in
  an OS temp directory and cleaned up automatically.

### 3. Verify downloaded files locally

Run `verify_audio.py` inside the sandbox (`BypassSandbox: false`):

```powershell
& 'C:\Users\Admin\AppData\Local\Programs\Python\Python311\python.exe' `
  '.agents\skills\bilibili-audio-downloader\scripts\verify_audio.py' `
  --out-dir '<target_dir>' `
  --report '<scratch_dir>\download_report.json'
```

Confirm exit code `0`, zero leftover temp files, valid codecs (`aac`/`flac`/`eac3`),
non-empty sizes, bitrates, embedded covers, and `title` tags.

### 4. Report concisely to the user

Include:
- Output folder link and file count (note multi-page expansion if used).
- Format / zero-re-encoding explanation (`.flac` vs `.m4a`, total size, min/max/avg
  audio bitrate, cover/tag status).
- Any VIP-gated Hi-Res FLAC (`30251`) or Dolby (`30250`) tracks (mentioning they
  can be re-downloaded if `SESSDATA` is provided).
- Any skipped invalid/expired items or OGV/pay-gated entries that could not be
  fetched anonymously.
- Any duration notes reported by `verify_audio.py`.

## Known Edge Cases & Pitfalls

- **WBI `/x/web-interface/nav` returns `code=-101` when logged out**: This is
  expected; `data.wbi_img` is still present and usable for WBI signing.
- **OGV / bangumi / gala items (`type=24`)**: `/x/player/wbi/playurl` returns
  `-404`. Use `/pgc/player/web/playurl?ep_id=...` (handled automatically); paid
  or VIP-only episodes return `is_preview=1` with no audio streams anonymously.
- **Legacy uploads with shorter audio than video**: Some older Bilibili uploads
  have DASH audio ending 3–10 seconds earlier than the video `timelength`. Treat
  duration differences flagged by `verify_audio.py` as informational and verify
  against the source stream `Content-Range` before assuming truncation.
- **Windows filename restrictions**: `\ / : * ? " < > |` are mapped to fullwidth
  equivalents (`＼ ／ ： ＊ ？ ＂ ＜ ＞ ｜`), control characters become spaces,
  trailing dots are stripped, base names are capped at 150 chars, and collisions
  get `_2`, `_3`, etc. (case-insensitive).
