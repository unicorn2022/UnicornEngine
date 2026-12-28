#!/usr/bin/env python3
"""Static check gate for UnicornEngine shaders:
Flags raw numeric byte-offset ByteAddressBuffer loads (e.g. `.Load(16u)` or `.Load4(Off + 32u)`).
Shaders should include SharedGpuTypes.h and use typed `Buf.Load<FStructType>(offset)`.
"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SHADER_ROOT = ROOT / "Source" / "Runtime"

RAW_LOAD_RE = re.compile(
    r"\.Load[234]?\s*\(\s*(?:\d+u?\s*|[^,)]*\+\s*\d+u?\s*)\)"
)


def strip_comments(line: str) -> str:
    idx = line.find("//")
    return line[:idx] if idx != -1 else line


def main() -> int:
    violations = []
    file_counts = {}

    for dirpath, _, filenames in os.walk(SHADER_ROOT):
        for fn in filenames:
            if not fn.endswith(".usf"):
                continue
            path = Path(dirpath) / fn
            try:
                text = path.read_text(encoding="utf-8", errors="ignore")
            except Exception as exc:
                print(f"[WARN] Could not read {path}: {exc}")
                continue
            for lineno, raw_line in enumerate(text.splitlines(), 1):
                code = strip_comments(raw_line)
                if RAW_LOAD_RE.search(code):
                    rel = path.relative_to(ROOT).as_posix()
                    violations.append((rel, lineno, raw_line.strip()))
                    file_counts[rel] = file_counts.get(rel, 0) + 1

    if violations:
        print(f"[FAIL] Found {len(violations)} raw byte-offset Load() violation(s) across {len(file_counts)} file(s):")
        for rel, cnt in sorted(file_counts.items(), key=lambda kv: -kv[1]):
            print(f"  {cnt:3d}  {rel}")
        print("\nFirst 20 occurrences:")
        for rel, lineno, snippet in violations[:20]:
            print(f"  {rel}:{lineno}: {snippet}")
        return 1

    print("[PASS] check_shader_contracts: 0 raw byte-offset Load() violations.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
