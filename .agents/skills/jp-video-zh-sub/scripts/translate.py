import argparse
import json
import pathlib
import re
import time

import torch
from huggingface_hub import snapshot_download
from transformers import AutoModelForCausalLM, AutoTokenizer

DEFAULT_MODEL_ID = "tencent/HY-MT1.5-1.8B"
PROMPT_TEMPLATE = "将以下文本翻译为中文，注意只需要输出翻译后的结果，不要额外解释：\n\n{text}"


def fmt_ts(seconds: float) -> str:
    ms_total = max(0, int(round(seconds * 1000)))
    h, rem = divmod(ms_total, 3600000)
    m, rem = divmod(rem, 60000)
    s, ms = divmod(rem, 1000)
    return f"{h:02d}:{m:02d}:{s:02d},{ms:03d}"


def resolve_model_path(model_spec: str, max_attempts: int = 15, backoff_s: float = 3.0) -> str:
    local = pathlib.Path(model_spec)
    if local.exists():
        return str(local)
    if "/" not in model_spec:
        return model_spec

    last_err = None
    for attempt in range(1, max_attempts + 1):
        try:
            print(f"Downloading/verifying translation model {model_spec} (attempt {attempt}/{max_attempts})...", flush=True)
            path = snapshot_download(repo_id=model_spec)
            return path
        except Exception as exc:
            last_err = exc
            print(f"Download attempt {attempt} failed: {type(exc).__name__}: {str(exc)[:200]}", flush=True)
            if attempt < max_attempts:
                time.sleep(backoff_s)
    raise RuntimeError(f"Failed to download {model_spec} after {max_attempts} attempts: {last_err}")


def clean_translation(zh: str, src: str) -> str:
    zh = zh.strip()
    # Strip any stray special tokens (both ASCII and fullwidth pipes)
    zh = re.sub(r"<\|[^|>]+\|>", "", zh)
    zh = re.sub(r"<｜[^｜>]+｜>", "", zh).strip()

    # Collapse accidental blank lines / excess newlines to at most 2 lines
    lines = [ln.strip() for ln in zh.splitlines() if ln.strip()]
    if len(lines) == 0:
        return ""
    if len(lines) == 1:
        zh = lines[0]
    elif len(lines) == 2:
        zh = "\n".join(lines)
    else:
        zh = " ".join(lines)

    # Strip accidental surrounding quotes only if source had none
    quote_pairs = [('"', '"'), ("“", "”"), ("'", "'"), ("「", "」"), ("『", "』")]
    src_s = src.strip()
    for lq, rq in quote_pairs:
        if (
            len(zh) >= 2
            and zh.startswith(lq)
            and zh.endswith(rq)
            and not (src_s.startswith(lq) and src_s.endswith(rq))
        ):
            zh = zh[1:-1].strip()
    return zh


def build_prompt(tokenizer, text: str) -> str:
    messages = [{"role": "user", "content": PROMPT_TEMPLATE.format(text=text)}]
    return tokenizer.apply_chat_template(
        messages,
        tokenize=False,
        add_generation_prompt=False,
    )


def translate_batch(model, tokenizer, texts, max_new_tokens: int = 128):
    prompts = [build_prompt(tokenizer, t) for t in texts]
    enc = tokenizer(
        prompts,
        return_tensors="pt",
        padding=True,
        truncation=True,
        max_length=512,
    ).to(model.device)
    enc.pop("token_type_ids", None)
    input_len = enc["input_ids"].shape[1]
    with torch.inference_mode():
        outputs = model.generate(
            **enc,
            max_new_tokens=max_new_tokens,
            do_sample=False,
            repetition_penalty=1.05,
            pad_token_id=tokenizer.pad_token_id,
            eos_token_id=tokenizer.eos_token_id,
        )
    gen_tokens = outputs[:, input_len:]
    decoded = tokenizer.batch_decode(gen_tokens, skip_special_tokens=True)
    return [clean_translation(d, src) for d, src in zip(decoded, texts)]


def load_model_and_tokenizer(model_spec: str):
    t0 = time.time()
    model_path = resolve_model_path(model_spec)
    print(f"Loading {model_path}...", flush=True)
    tokenizer = AutoTokenizer.from_pretrained(model_path)
    tokenizer.padding_side = "left"
    if tokenizer.pad_token_id is None:
        tokenizer.pad_token_id = tokenizer.eos_token_id
    model = AutoModelForCausalLM.from_pretrained(
        model_path,
        dtype=torch.bfloat16,
        device_map="cuda",
    )
    model.eval()
    print(
        f"Loaded {model_spec} in {time.time() - t0:.1f}s | "
        f"pad_id={tokenizer.pad_token_id} eos_id={tokenizer.eos_token_id}",
        flush=True,
    )
    return model, tokenizer


def run_smoke_test(model, tokenizer):
    samples = ["おはようございます", "どこに行くの？", "ちょっと待ってよ"]
    print("=== SMOKE TEST ===", flush=True)
    out = translate_batch(model, tokenizer, samples)
    for s, z in zip(samples, out):
        print(f"  {s}  =>  {z!r}", flush=True)


def write_final_srt(segments, translations, path: pathlib.Path, bilingual: bool = False):
    path.parent.mkdir(parents=True, exist_ok=True)
    blocks = []
    for seg in segments:
        idx = seg["index"]
        zh = translations[idx].replace("\r\n", "\n").replace("\n", "\r\n")
        if bilingual:
            ja = seg["text"].strip()
            body = f"{zh}\r\n{ja}"
        else:
            body = zh
        blocks.append(f"{idx}\r\n{fmt_ts(seg['start'])} --> {fmt_ts(seg['end'])}\r\n{body}")
    content = "\uFEFF" + "\r\n\r\n".join(blocks) + "\r\n"
    path.write_bytes(content.encode("utf-8"))


def main():
    parser = argparse.ArgumentParser(description="Translate Japanese subtitle JSON to Chinese SRT using HY-MT1.5-1.8B.")
    parser.add_argument("--input-json", help="Input Japanese segments JSON (required unless --smoke-test).")
    parser.add_argument("--output-srt", help="Output Chinese/bilingual SRT path (required unless --smoke-test).")
    parser.add_argument("--checkpoint", help="Optional JSONL checkpoint path (defaults to <input-json-parent>/zh_progress.jsonl).")
    parser.add_argument("--model", default=DEFAULT_MODEL_ID, help=f"HF repo ID or local path (default: {DEFAULT_MODEL_ID}).")
    parser.add_argument("--batch-size", type=int, default=16, help="Translation batch size (default: 16).")
    parser.add_argument("--bilingual", action="store_true", help="Output Chinese on line 1 and original Japanese on line 2.")
    parser.add_argument("--smoke-test", action="store_true", help="Run a 3-sentence translation smoke test and exit.")
    args = parser.parse_args()

    if not args.smoke_test and (not args.input_json or not args.output_srt):
        parser.error("--input-json and --output-srt are required unless --smoke-test is set.")

    model, tokenizer = load_model_and_tokenizer(args.model)

    if args.smoke_test:
        run_smoke_test(model, tokenizer)
        return

    ja_json_path = pathlib.Path(args.input_json)
    output_srt_path = pathlib.Path(args.output_srt)
    checkpoint_path = pathlib.Path(args.checkpoint) if args.checkpoint else (ja_json_path.parent / "zh_progress.jsonl")
    checkpoint_path.parent.mkdir(parents=True, exist_ok=True)

    segments = json.loads(ja_json_path.read_text(encoding="utf-8"))
    total = len(segments)
    print(f"Loaded {total} segments from {ja_json_path}", flush=True)

    translations = {}
    if checkpoint_path.exists():
        for line in checkpoint_path.read_text(encoding="utf-8").splitlines():
            if not line.strip():
                continue
            obj = json.loads(line)
            translations[int(obj["index"])] = obj["zh"]
        print(f"Resumed {len(translations)} translated segments from {checkpoint_path}.", flush=True)

    todo = [s for s in segments if s["index"] not in translations]
    batch_size = max(1, args.batch_size)
    print(f"Translating {len(todo)} remaining segments (batch_size={batch_size}, bilingual={args.bilingual})...", flush=True)

    t_start = time.time()
    pending_checkpoint = []
    i = 0

    while i < len(todo):
        batch = todo[i : i + batch_size]
        texts = [b["text"] for b in batch]
        try:
            outs = translate_batch(model, tokenizer, texts)
        except torch.cuda.OutOfMemoryError:
            torch.cuda.empty_cache()
            if batch_size > 1:
                batch_size = max(1, batch_size // 2)
                print(f"CUDA OOM! Reducing batch_size to {batch_size} and retrying...", flush=True)
                continue
            raise

        for b, zh in zip(batch, outs):
            if not zh:
                retry_out = translate_batch(model, tokenizer, [b["text"]], max_new_tokens=160)[0]
                zh = retry_out if retry_out else b["text"]
            translations[b["index"]] = zh
            pending_checkpoint.append({"index": b["index"], "zh": zh})

        i += len(batch)

        if len(pending_checkpoint) >= 50 or i >= len(todo):
            with checkpoint_path.open("a", encoding="utf-8") as f:
                for row in pending_checkpoint:
                    f.write(json.dumps(row, ensure_ascii=False) + "\n")
            pending_checkpoint.clear()
            done_total = len(translations)
            elapsed = time.time() - t_start
            rate = (i / elapsed) if elapsed > 0 else 0
            eta = ((len(todo) - i) / rate) if rate > 0 else 0
            print(
                f"[MT] {done_total}/{total} ({done_total / total * 100:.1f}%) | "
                f"elapsed {elapsed:.1f}s | {rate:.2f} seg/s | ETA {eta:.0f}s",
                flush=True,
            )

    missing = [s["index"] for s in segments if s["index"] not in translations or not translations[s["index"]].strip()]
    if missing:
        print(f"WARNING: {len(missing)} missing/empty translations, filling with source text.", flush=True)
        seg_map = {s["index"]: s["text"] for s in segments}
        for idx in missing:
            translations[idx] = seg_map[idx]

    write_final_srt(segments, translations, output_srt_path, bilingual=args.bilingual)
    print(f"Wrote final SRT to {output_srt_path} ({output_srt_path.stat().st_size} bytes)", flush=True)

    print("--- SAMPLE TRANSLATIONS ---", flush=True)
    for s in segments[:10]:
        print(f"  [{s['index']}] {s['text']}  =>  {translations[s['index']]}", flush=True)


if __name__ == "__main__":
    main()
