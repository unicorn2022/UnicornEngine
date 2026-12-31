import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import requests

# Force UTF-8 output on Windows consoles
if hasattr(sys.stdout, "reconfigure"):
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
if hasattr(sys.stderr, "reconfigure"):
    sys.stderr.reconfigure(encoding="utf-8", errors="replace")

FALLBACK_FFMPEG = r"D:\Program\ffmpeg\ffmpeg-master-latest-win64-gpl\bin\ffmpeg.exe"

USER_AGENT = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) "
    "AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
)
HEADERS = {
    "User-Agent": USER_AGENT,
    "Referer": "https://www.bilibili.com/",
}

MIXIN_KEY_ENC_TAB = [
    46, 47, 18, 2, 53, 8, 23, 32, 15, 50, 10, 31, 58, 3, 45, 35, 27, 43, 5, 49,
    33, 9, 42, 19, 29, 28, 14, 39, 12, 38, 41, 13, 37, 48, 7, 16, 24, 55, 40,
    61, 26, 17, 0, 1, 60, 51, 30, 4, 22, 25, 54, 21, 56, 59, 6, 63, 57, 62, 11,
    36, 20, 34, 44, 52,
]

FILENAME_TRANS = str.maketrans({
    "\\": "＼",
    "/": "／",
    ":": "：",
    "*": "＊",
    "?": "？",
    '"': "＂",
    "<": "＜",
    ">": "＞",
    "|": "｜",
})

_api_lock = threading.Lock()
_last_api_ts = 0.0
_print_lock = threading.Lock()
_thread_local = threading.local()


def log(msg: str) -> None:
    with _print_lock:
        print(msg, flush=True)


def resolve_ffmpeg(explicit: str | None) -> str:
    if explicit:
        return explicit
    found = shutil.which("ffmpeg")
    if found:
        return found
    if Path(FALLBACK_FFMPEG).exists():
        return FALLBACK_FFMPEG
    raise RuntimeError("ffmpeg not found. Install ffmpeg or pass --ffmpeg <path>.")


def get_session() -> requests.Session:
    sess = getattr(_thread_local, "session", None)
    if sess is None:
        sess = requests.Session()
        sess.headers.update(HEADERS)
        sessdata = os.environ.get("SESSDATA", "").strip()
        if sessdata:
            sess.cookies.set("SESSDATA", sessdata, domain=".bilibili.com")
        _thread_local.session = sess
    return sess


def rate_limited_get_json(
    url: str,
    params: dict | None = None,
    retries: int = 4,
    allow_codes: tuple[int, ...] = (0,),
) -> dict:
    global _last_api_ts
    sess = get_session()
    last_err = None
    for attempt in range(1, retries + 1):
        with _api_lock:
            now = time.monotonic()
            wait = 0.25 - (now - _last_api_ts)
            if wait > 0:
                time.sleep(wait)
            _last_api_ts = time.monotonic()
        try:
            resp = sess.get(url, params=params, timeout=20)
            resp.raise_for_status()
            data = resp.json()
            code = data.get("code")
            if code in allow_codes:
                return data
            last_err = RuntimeError(f"API error code={code} message={data.get('message')}")
            if code in (-412, -352, -509, -799):
                time.sleep(2.0 * attempt)
            else:
                time.sleep(0.8 * attempt)
        except Exception as exc:
            last_err = exc
            time.sleep(1.0 * attempt)
    raise last_err if last_err else RuntimeError(f"Failed API request: {url}")


def get_mixin_key() -> str:
    nav = rate_limited_get_json(
        "https://api.bilibili.com/x/web-interface/nav",
        allow_codes=(0, -101),
    )
    wbi_img = nav["data"]["wbi_img"]
    img_key = wbi_img["img_url"].rsplit("/", 1)[1].split(".")[0]
    sub_key = wbi_img["sub_url"].rsplit("/", 1)[1].split(".")[0]
    orig = img_key + sub_key
    return "".join(orig[i] for i in MIXIN_KEY_ENC_TAB)[:32]


def sign_wbi(params: dict, mixin_key: str) -> dict:
    signed = dict(params)
    signed["wts"] = round(time.time())
    signed = dict(sorted(signed.items()))
    signed = {k: "".join(c for c in str(v) if c not in "!'()*") for k, v in signed.items()}
    query = urllib.parse.urlencode(signed)
    signed["w_rid"] = hashlib.md5((query + mixin_key).encode("utf-8")).hexdigest()
    return signed


def sanitize_filename(title: str) -> str:
    cleaned = re.sub(r"[\x00-\x1f\x7f]", " ", title)
    cleaned = cleaned.translate(FILENAME_TRANS)
    cleaned = cleaned.strip().rstrip(".")
    return cleaned or "untitled"


def parse_target(url: str | None, media_id: str | None, bvid: str | None) -> tuple[str, str]:
    if media_id:
        return "favlist", str(media_id).strip()
    if bvid:
        return "video", bvid.strip()
    if url:
        parsed = urllib.parse.urlparse(url)
        qs = urllib.parse.parse_qs(parsed.query)
        for key in ("fid", "media_id"):
            if qs.get(key) and qs[key][0].isdigit():
                return "favlist", qs[key][0]
        m_bv = re.search(r"(BV[0-9A-Za-z]+)", url)
        if m_bv:
            return "video", m_bv.group(1)
    raise ValueError(
        "Could not parse a favlist ID (fid/media_id) or video BV ID from input."
    )


def fetch_favlist(media_id: str) -> tuple[str, list[dict]]:
    medias: list[dict] = []
    album_title = f"favlist_{media_id}"
    page = 1
    while True:
        data = rate_limited_get_json(
            "https://api.bilibili.com/x/v3/fav/resource/list",
            params={"media_id": media_id, "pn": page, "ps": 20, "platform": "web"},
        )
        info = (data.get("data") or {}).get("info") or {}
        if info.get("title"):
            album_title = info["title"]
        page_medias = (data.get("data") or {}).get("medias") or []
        medias.extend(page_medias)
        if not (data.get("data") or {}).get("has_more"):
            break
        page += 1
    return album_title, medias


def fetch_single_video(bvid: str) -> tuple[str, list[dict]]:
    data = rate_limited_get_json(
        "https://api.bilibili.com/x/web-interface/view",
        params={"bvid": bvid},
    )
    v = data["data"]
    item = {
        "id": v.get("aid"),
        "type": 2,
        "title": v["title"],
        "cover": v.get("pic", ""),
        "page": int(v.get("videos") or len(v.get("pages") or [1])),
        "duration": int(v.get("duration") or 0),
        "upper": {"name": (v.get("owner") or {}).get("name", "")},
        "attr": 0,
        "bvid": v["bvid"],
        "bv_id": v["bvid"],
        "ugc": {"first_cid": v.get("cid")},
        "ogv": None,
        "link": f"https://www.bilibili.com/video/{v['bvid']}",
    }
    return v["title"], [item]


def is_invalid_item(m: dict) -> bool:
    return m.get("attr") == 9 or m.get("title") == "已失效视频"


def is_ogv_item(m: dict) -> bool:
    return m.get("type") == 24 or bool(m.get("ogv"))


def extract_ep_id(m: dict) -> str | None:
    link = m.get("link") or ""
    match = re.search(r"ep(\d+)", link)
    if match:
        return match.group(1)
    if is_ogv_item(m) and m.get("id"):
        return str(m["id"])
    return None


def inspect_items(album_title: str, medias: list[dict]) -> None:
    invalid_items = [m for m in medias if is_invalid_item(m)]
    ogv_items = [m for m in medias if not is_invalid_item(m) and is_ogv_item(m)]
    multi_items = [
        m for m in medias
        if not is_invalid_item(m) and int(m.get("page") or 1) > 1
    ]

    log(f"Title: {album_title}")
    log(
        f"Total items: {len(medias)} | Invalid/Expired: {len(invalid_items)} "
        f"| OGV/Bangumi: {len(ogv_items)} | Multi-page: {len(multi_items)}"
    )

    if invalid_items:
        log("\nInvalid/Expired items:")
        for m in invalid_items:
            log(f"  - {m.get('bvid') or m.get('id')} | {m.get('title')}")

    if ogv_items:
        log("\nOGV/Bangumi items:")
        for m in ogv_items:
            log(f"  - {m.get('bvid')} | ep={extract_ep_id(m)} | {m.get('title')}")

    if multi_items:
        log("\nMulti-page videos:")
        for m in multi_items:
            bvid = m["bvid"]
            try:
                pl = rate_limited_get_json(
                    "https://api.bilibili.com/x/player/pagelist",
                    params={"bvid": bvid},
                )
                pages = pl.get("data") or []
            except Exception as exc:
                log(f"  - {bvid} ({m.get('page')} pages) | {m.get('title')} [pagelist error: {exc}]")
                continue
            log(f"  - {bvid} ({len(pages)} pages): {m.get('title')}")
            for p in pages:
                log(
                    f"      P{int(p.get('page') or 1):02d} cid={p.get('cid')} "
                    f"dur={p.get('duration')}s | {p.get('part')}"
                )


def expand_tracks(medias: list[dict], all_pages: bool) -> list[dict]:
    tracks: list[dict] = []
    for v_idx, m in enumerate(medias, start=1):
        bvid = m.get("bvid") or m.get("bv_id") or ""
        title = m.get("title") or ""
        artist = (m.get("upper") or {}).get("name", "")
        cover_url = m.get("cover", "")
        page_count = int(m.get("page") or 1)
        ogv = is_ogv_item(m)
        ep_id = extract_ep_id(m) if ogv else None

        if is_invalid_item(m):
            tracks.append({
                "video_index": v_idx,
                "bvid": bvid,
                "cid": None,
                "page": 1,
                "page_count": page_count,
                "part": "",
                "video_title": title,
                "track_title": title,
                "artist": artist,
                "cover_url": cover_url,
                "duration_s": int(m.get("duration") or 0),
                "is_invalid": True,
                "is_ogv": ogv,
                "ep_id": ep_id,
            })
            continue

        if all_pages and page_count > 1 and not ogv:
            pl = rate_limited_get_json(
                "https://api.bilibili.com/x/player/pagelist",
                params={"bvid": bvid},
            )
            pages = pl.get("data") or []
            for p in pages:
                pnum = int(p.get("page") or 1)
                part = (p.get("part") or "").strip()
                raw_track_title = f"{title} - P{pnum:02d} {part}" if part else f"{title} - P{pnum:02d}"
                tracks.append({
                    "video_index": v_idx,
                    "bvid": bvid,
                    "cid": p["cid"],
                    "page": pnum,
                    "page_count": len(pages),
                    "part": part,
                    "video_title": title,
                    "track_title": raw_track_title,
                    "artist": artist,
                    "cover_url": cover_url,
                    "duration_s": int(p.get("duration") or 0),
                    "is_invalid": False,
                    "is_ogv": False,
                    "ep_id": None,
                })
        else:
            cid = (m.get("ugc") or {}).get("first_cid")
            tracks.append({
                "video_index": v_idx,
                "bvid": bvid,
                "cid": cid,
                "page": 1,
                "page_count": page_count,
                "part": "",
                "video_title": title,
                "track_title": title,
                "artist": artist,
                "cover_url": cover_url,
                "duration_s": int(m.get("duration") or 0),
                "is_invalid": False,
                "is_ogv": ogv,
                "ep_id": ep_id,
            })
    return tracks


def extract_urls(stream: dict) -> list[str]:
    urls: list[str] = []
    for key in ("baseUrl", "base_url"):
        val = stream.get(key)
        if val and val not in urls:
            urls.append(val)
    for key in ("backupUrl", "backup_url"):
        vals = stream.get(key) or []
        for val in vals:
            if val and val not in urls:
                urls.append(val)
    return urls


def select_best_audio(dash: dict) -> tuple[dict, str, bool, bool]:
    flac = dash.get("flac") or {}
    flac_audio = flac.get("audio")
    hires_vip_gated = bool(flac.get("display") and not flac_audio)
    if flac_audio:
        return flac_audio, ".flac", False, False

    dolby = dash.get("dolby") or {}
    dolby_audios = dolby.get("audio") or []
    if isinstance(dolby_audios, dict):
        dolby_audios = [dolby_audios]
    dolby_vip_gated = bool(dolby.get("type") and not dolby_audios)
    if dolby_audios:
        best_dolby = max(dolby_audios, key=lambda a: (a.get("id", 0), a.get("bandwidth", 0)))
        return best_dolby, ".m4a", hires_vip_gated, False

    audios = dash.get("audio") or []
    if not audios:
        raise RuntimeError("No audio streams found in DASH payload")
    best = max(audios, key=lambda a: (a.get("id", 0), a.get("bandwidth", 0)))
    return best, ".m4a", hires_vip_gated, dolby_vip_gated


def download_with_mirrors(urls: list[str], dest: Path, retries_per_url: int = 3) -> None:
    sess = get_session()
    last_err = None
    for url in urls:
        for attempt in range(1, retries_per_url + 1):
            try:
                with sess.get(url, stream=True, timeout=(15, 60)) as resp:
                    resp.raise_for_status()
                    expected_len = resp.headers.get("Content-Length")
                    total = 0
                    with open(dest, "wb") as f:
                        for chunk in resp.iter_content(chunk_size=128 * 1024):
                            if chunk:
                                f.write(chunk)
                                total += len(chunk)
                    if expected_len and total != int(expected_len):
                        raise IOError(f"Incomplete download: got {total}, expected {expected_len}")
                    if total == 0:
                        raise IOError("Downloaded 0 bytes")
                    return
            except Exception as exc:
                last_err = exc
                if dest.exists():
                    dest.unlink(missing_ok=True)
                time.sleep(0.8 * attempt)
    raise last_err if last_err else RuntimeError("All download mirrors failed")


def download_cover(cover_url: str, dest: Path) -> bool:
    if not cover_url:
        return False
    urls = []
    if cover_url.startswith("http://"):
        urls.append("https://" + cover_url[len("http://"):])
    urls.append(cover_url)
    try:
        download_with_mirrors(urls, dest, retries_per_url=2)
        return dest.exists() and dest.stat().st_size > 0
    except Exception:
        dest.unlink(missing_ok=True)
        return False


def run_ffmpeg_remux(
    ffmpeg_bin: str,
    audio_path: Path,
    cover_path: Path | None,
    out_path: Path,
    ext: str,
    title: str,
    artist: str,
    album: str,
    bvid: str,
) -> bool:
    common_meta = [
        "-metadata", f"title={title}",
        "-metadata", f"artist={artist}",
        "-metadata", f"album={album}",
        "-metadata", f"comment=https://www.bilibili.com/video/{bvid}",
    ]
    faststart = ["-movflags", "+faststart"] if ext == ".m4a" else []

    if cover_path and cover_path.exists():
        cmd_cover = [
            ffmpeg_bin, "-y", "-hide_banner", "-loglevel", "error",
            "-i", str(audio_path),
            "-i", str(cover_path),
            "-map", "0:a:0",
            "-map", "1:v:0",
            "-c:a", "copy",
            "-c:v", "mjpeg",
            "-disposition:v:0", "attached_pic",
            *common_meta,
            *faststart,
            str(out_path),
        ]
        res = subprocess.run(cmd_cover, capture_output=True, text=True, encoding="utf-8", errors="replace")
        if res.returncode == 0 and out_path.exists() and out_path.stat().st_size > 0:
            return True
        out_path.unlink(missing_ok=True)

    cmd_audio = [
        ffmpeg_bin, "-y", "-hide_banner", "-loglevel", "error",
        "-i", str(audio_path),
        "-vn",
        "-map", "0:a:0",
        "-c:a", "copy",
        *common_meta,
        *faststart,
        str(out_path),
    ]
    res = subprocess.run(cmd_audio, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if res.returncode != 0 or not out_path.exists() or out_path.stat().st_size == 0:
        raise RuntimeError(f"ffmpeg failed (rc={res.returncode}): {res.stderr.strip()}")
    return False


def fetch_play_data(track: dict, mixin_key: str) -> dict:
    bvid = track["bvid"]
    cid = track["cid"]
    if track["is_ogv"]:
        ep_id = track["ep_id"]
        if not cid and bvid:
            try:
                vinfo = rate_limited_get_json(
                    "https://api.bilibili.com/x/web-interface/view",
                    params={"bvid": bvid},
                )
                cid = vinfo["data"].get("cid")
            except Exception:
                cid = None
        if not ep_id:
            raise RuntimeError("OGV/番剧综艺缺少 ep_id，无法请求播放地址")
        params: dict[str, object] = {
            "ep_id": ep_id,
            "fnval": 4048,
            "fnver": 0,
            "fourk": 1,
        }
        if cid:
            params["cid"] = cid
        pgc = rate_limited_get_json(
            "https://api.bilibili.com/pgc/player/web/playurl",
            params=params,
        )
        result = pgc.get("result") or {}
        dash = result.get("dash") or {}
        has_audio = bool(
            (dash.get("audio") or [])
            or ((dash.get("flac") or {}).get("audio"))
            or ((dash.get("dolby") or {}).get("audio"))
        )
        if result.get("is_preview") == 1 or not has_audio:
            raise RuntimeError("OGV/番剧综艺受版权或大会员限制，当前账号/未登录状态无完整音频流")
        return result

    if not cid:
        vinfo = rate_limited_get_json(
            "https://api.bilibili.com/x/web-interface/view",
            params={"bvid": bvid},
        )
        cid = vinfo["data"]["cid"]
        track["cid"] = cid

    play_params = sign_wbi(
        {"bvid": bvid, "cid": cid, "fnval": 4048, "fnver": 0, "fourk": 1},
        mixin_key,
    )
    play_data = rate_limited_get_json(
        "https://api.bilibili.com/x/player/wbi/playurl",
        params=play_params,
    )
    return play_data.get("data") or {}


def process_track(
    track: dict,
    index: int,
    base_name: str,
    album_title: str,
    mixin_key: str,
    ffmpeg_bin: str,
    out_dir: Path,
    tmp_dir: Path,
    prev_entry: dict | None,
) -> dict:
    bvid = track["bvid"]
    cid = track["cid"]
    title = track["track_title"]
    artist = track["artist"]
    cover_url = track["cover_url"]

    entry = {
        "index": index,
        "video_index": track["video_index"],
        "bvid": bvid,
        "cid": cid,
        "page": track["page"],
        "page_count": track["page_count"],
        "is_ogv": track["is_ogv"],
        "title": title,
        "filename": "",
        "audio_id": None,
        "bandwidth": None,
        "expected_duration_ms": track["duration_s"] * 1000,
        "file_size": 0,
        "has_cover": False,
        "hires_vip_gated": False,
        "dolby_vip_gated": False,
        "status": "error",
        "error": None,
    }

    if track["is_invalid"]:
        entry["status"] = "skipped_invalid"
        entry["error"] = "视频已失效"
        log(f"[{index:03d}] SKIP_INVALID {bvid} | {title}")
        return entry

    uid = f"{bvid or 'ogv'}_{cid or index}_{index}"
    audio_tmp = tmp_dir / f"{uid}.m4s"
    cover_tmp = tmp_dir / f"{uid}.jpg"
    out_tmp: Path | None = None

    try:
        pdata = fetch_play_data(track, mixin_key)
        entry["cid"] = track["cid"]
        if pdata.get("timelength"):
            entry["expected_duration_ms"] = int(pdata["timelength"])

        dash = pdata.get("dash") or {}
        best_audio, ext, hires_vip_gated, dolby_vip_gated = select_best_audio(dash)
        entry["audio_id"] = best_audio.get("id")
        entry["bandwidth"] = best_audio.get("bandwidth")
        entry["hires_vip_gated"] = hires_vip_gated
        entry["dolby_vip_gated"] = dolby_vip_gated

        filename = f"{base_name}{ext}"
        dest_path = out_dir / filename
        entry["filename"] = filename

        if dest_path.exists() and dest_path.stat().st_size > 0:
            entry["file_size"] = dest_path.stat().st_size
            entry["has_cover"] = bool(prev_entry.get("has_cover")) if prev_entry else False
            entry["status"] = "skipped"
            log(f"[{index:03d}] SKIP  {filename} (already exists, {entry['file_size']:,} B)")
            return entry

        urls = extract_urls(best_audio)
        if not urls:
            raise RuntimeError("Selected audio stream has no download URL")

        download_with_mirrors(urls, audio_tmp)
        got_cover = download_cover(cover_url, cover_tmp)

        out_tmp = tmp_dir / f"{uid}.remux{ext}"
        has_cover = run_ffmpeg_remux(
            ffmpeg_bin=ffmpeg_bin,
            audio_path=audio_tmp,
            cover_path=cover_tmp if got_cover else None,
            out_path=out_tmp,
            ext=ext,
            title=title,
            artist=artist,
            album=album_title,
            bvid=bvid,
        )
        entry["has_cover"] = has_cover

        shutil.move(str(out_tmp), str(dest_path))
        entry["file_size"] = dest_path.stat().st_size
        entry["status"] = "ok"
        flags = []
        if hires_vip_gated:
            flags.append("Hi-Res VIP")
        if dolby_vip_gated:
            flags.append("Dolby VIP")
        flag_note = f" [{', '.join(flags)}]" if flags else ""
        cov_note = " +cover" if has_cover else " (no cover)"
        log(
            f"[{index:03d}] OK    {filename} | id={entry['audio_id']} "
            f"bw={entry['bandwidth']} {entry['file_size']:,} B{cov_note}{flag_note}"
        )
        return entry
    except Exception as exc:
        entry["error"] = str(exc)
        entry["status"] = "error"
        log(f"[{index:03d}] ERROR {bvid} (P{track['page']}) | {title} | {exc}")
        return entry
    finally:
        for p in (audio_tmp, cover_tmp, out_tmp):
            if p is not None and p.exists():
                p.unlink(missing_ok=True)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Download highest-quality zero-re-encoding audio from Bilibili favlists or videos."
    )
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument("--url", help="Bilibili favlist URL or video URL")
    src.add_argument("--media-id", help="Bilibili favlist media_id / fid")
    src.add_argument("--bvid", help="Single Bilibili video BV ID")

    parser.add_argument("--out-dir", help="Output directory (required unless --inspect-only)")
    parser.add_argument("--report", help="Optional JSON report output path")
    parser.add_argument(
        "--all-pages",
        action="store_true",
        help="Expand multi-page videos into individual tracks named '<title> - Pxx <part>'",
    )
    parser.add_argument("--workers", type=int, default=4, help="Concurrent download workers (default: 4)")
    parser.add_argument("--ffmpeg", help="Explicit path to ffmpeg executable")
    parser.add_argument(
        "--inspect-only",
        action="store_true",
        help="Print metadata (counts, invalid/OGV items, multi-page breakdown) and exit without downloading",
    )
    args = parser.parse_args()

    kind, ident = parse_target(args.url, args.media_id, args.bvid)
    if not args.inspect_only and not args.out_dir:
        parser.error("--out-dir is required unless --inspect-only is set")

    if kind == "favlist":
        log(f"Fetching favlist {ident}...")
        album_title, medias = fetch_favlist(ident)
    else:
        log(f"Fetching video {ident}...")
        album_title, medias = fetch_single_video(ident)

    if args.inspect_only:
        inspect_items(album_title, medias)
        return 0

    ffmpeg_bin = resolve_ffmpeg(args.ffmpeg)
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    report_path = Path(args.report) if args.report else None
    if report_path:
        report_path.parent.mkdir(parents=True, exist_ok=True)

    prev_by_key: dict[tuple[str, int], dict] = {}
    if report_path and report_path.exists():
        try:
            old_report = json.loads(report_path.read_text(encoding="utf-8"))
            for row in old_report:
                if row.get("bvid") and row.get("cid"):
                    prev_by_key[(row["bvid"], int(row["cid"]))] = row
        except Exception:
            pass

    log(f"Album: {album_title} | Total items: {len(medias)}")
    tracks = expand_tracks(medias, all_pages=args.all_pages)
    log(f"Total tracks: {len(tracks)} (all_pages={args.all_pages})")
    mixin_key = get_mixin_key()

    # Compute unique sanitized base names preserving order
    used_lower: dict[str, int] = {}
    base_names: list[str] = []
    for t in tracks:
        base = sanitize_filename(t["track_title"])
        if len(base) > 150:
            base = base[:150].rstrip(" .")
        key = base.lower()
        if key not in used_lower:
            used_lower[key] = 1
            base_names.append(base)
        else:
            used_lower[key] += 1
            candidate = f"{base}_{used_lower[key]}"
            while candidate.lower() in used_lower:
                used_lower[key] += 1
                candidate = f"{base}_{used_lower[key]}"
            used_lower[candidate.lower()] = 1
            base_names.append(candidate)

    results: list[dict] = []
    with tempfile.TemporaryDirectory(prefix="bili_audio_") as tmp_root:
        tmp_dir = Path(tmp_root)
        with ThreadPoolExecutor(max_workers=max(1, args.workers)) as executor:
            futures = {
                executor.submit(
                    process_track,
                    track,
                    idx,
                    base_names[idx - 1],
                    album_title,
                    mixin_key,
                    ffmpeg_bin,
                    out_dir,
                    tmp_dir,
                    prev_by_key.get((track["bvid"], int(track["cid"]))) if track.get("cid") else None,
                ): idx
                for idx, track in enumerate(tracks, start=1)
            }
            for fut in as_completed(futures):
                results.append(fut.result())

    results.sort(key=lambda r: r["index"])
    if report_path:
        report_path.write_text(json.dumps(results, ensure_ascii=False, indent=2), encoding="utf-8")

    ok_count = sum(1 for r in results if r["status"] in ("ok", "skipped"))
    invalid_count = sum(1 for r in results if r["status"] == "skipped_invalid")
    err_count = sum(1 for r in results if r["status"] == "error")
    vip_hires = sum(1 for r in results if r.get("hires_vip_gated"))
    vip_dolby = sum(1 for r in results if r.get("dolby_vip_gated"))
    log(
        f"Done: {ok_count}/{len(results)} succeeded, {invalid_count} invalid skipped, "
        f"{err_count} failed, {vip_hires} Hi-Res VIP-gated, {vip_dolby} Dolby VIP-gated."
    )
    return 0 if err_count == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
