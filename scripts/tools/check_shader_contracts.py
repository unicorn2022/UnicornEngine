#!/usr/bin/env python3
"""Static check gate for UnicornEngine shaders (.usf / .ush / .slang):
- Bans untyped ByteAddressBuffer .Load/.Load2/.Load3/.Load4/.Store/.Store2/.Store3/.Store4
  (allows Texture2D/Texture3D .Load(int2/int3/int4(...)) pixel fetches).
- Bans typed .Load<T>(...) / .Store<T>(...) with raw numeric byte-offset or stride magic numbers.
- Bans LoadMatrixFromBuffer / LoadMat4* helper calls with raw numeric byte offsets,
  and bans custom definitions of LoadMatrixFromBuffer / LoadMat4 outside SharedGpuTypes.h.
Shaders should include SharedGpuTypes.h and use typed `Buf.Load<FStructType>(Idx * sizeof(FStructType))`
or `Buf.Store<FStructType>(Idx * sizeof(FStructType), Val)`.
"""
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent.parent
SHADER_ROOT = ROOT / "Source" / "Runtime"
EXTENSIONS = (".usf", ".ush", ".slang")

# Common raw struct byte-offset / stride magic numbers (with optional 'u' suffix)
MAGIC_NUM_RE = re.compile(
    r"(?<![\w.])(?:4|8|12|16|20|24|28|32|40|48|56|64|80|96|112|128|144|160|176|192|208|224|240|256|272|288|304|320|336|352)u?(?![\w.])"
)

# Untyped ByteAddressBuffer Load/Store (excluding Texture.Load(int3(...)))
UNTYPED_LOAD_STORE_RE = re.compile(r"\.(?:Load|Store)[234]?\s*\(")
TEX_LOAD_ARG_RE = re.compile(r"\.Load\s*\(\s*(?:int[234]|uint[234])\s*\(")

# Typed .Load<T>(expr) / .Store<T>(expr, val)
TYPED_LOAD_STORE_RE = re.compile(r"\.(?:Load|Store)<[^>]+>\s*\(([^,)]*)")

# Matrix loader wrapper calls with raw offsets
WRAPPER_CALL_RE = re.compile(r"\bLoad(?:MatrixFromBuffer|Mat4\w*)\s*\(([^)]*)\)")
WRAPPER_DEF_RE = re.compile(r"\bfloat4x4\s+Load(?:MatrixFromBuffer|Mat4\w*)\s*\(")
# M37-3 (VIS-02): Ban legacy macro and writable view over readonly binding 3
LEGACY_RO_MACRO_RE = re.compile(r"\bUNICORN_READONLY_BINDLESS_BUFFERS\b")
RW_ON_RO_BINDLESS_RE = re.compile(r"\bRWByteAddressBuffer\s+\w+\s*=\s*BindlessBuffers\[")


def strip_comments(line: str) -> str:
    idx = line.find("//")
    return line[:idx] if idx != -1 else line


def main() -> int:
    violations = []
    file_counts = {}
    scanned_files = 0

    for dirpath, _, filenames in os.walk(SHADER_ROOT):
        for fn in filenames:
            if not fn.endswith(EXTENSIONS):
                continue
            if fn == "SharedGpuTypes.h":
                continue
            path = Path(dirpath) / fn
            scanned_files += 1
            try:
                text = path.read_text(encoding="utf-8", errors="ignore")
            except Exception as exc:
                print(f"[WARN] Could not read {path}: {exc}")
                continue

            for lineno, raw_line in enumerate(text.splitlines(), 1):
                code = strip_comments(raw_line)
                if not code.strip():
                    continue

                reason = None
                # Rule 0 (M37-3): ban legacy macro & RW view bound to readonly Binding 3
                if LEGACY_RO_MACRO_RE.search(code):
                    reason = "banned-legacy-ro-macro"
                elif RW_ON_RO_BINDLESS_RE.search(code):
                    reason = "rw-view-on-readonly-bindless-buffers"
                # Rule 1: custom wrapper definitions outside SharedGpuTypes.h
                elif WRAPPER_DEF_RE.search(code):
                    reason = "custom-mat4-loader-def"
                # Rule 2: untyped ByteAddressBuffer Load/Store (ignore Texture.Load(int3(...)))
                elif UNTYPED_LOAD_STORE_RE.search(code) and not TEX_LOAD_ARG_RE.search(code):
                    # Also handle rare multi-arg texture fetches only if clearly using int3
                    if ".Store" in code or ".Load2(" in code or ".Load3(" in code or ".Load4(" in code or not re.search(r"\.Load\s*\(\s*int[234]\b", code):
                        reason = "untyped-load-store"
                # Rule 3: typed Load<T>/Store<T> with raw byte-offset / stride magic number
                if reason is None:
                    for m in TYPED_LOAD_STORE_RE.finditer(code):
                        addr_expr = m.group(1)
                        if MAGIC_NUM_RE.search(addr_expr):
                            reason = "typed-raw-magic-offset"
                            break
                # Rule 4: LoadMatrixFromBuffer / LoadMat4* called with raw byte-offset / stride magic number
                if reason is None:
                    for m in WRAPPER_CALL_RE.finditer(code):
                        args = m.group(1)
                        if MAGIC_NUM_RE.search(args):
                            reason = "wrapper-raw-magic-offset"
                            break

                if reason is not None:
                    rel = path.relative_to(ROOT).as_posix()
                    violations.append((rel, lineno, reason, raw_line.strip()))
                    file_counts[rel] = file_counts.get(rel, 0) + 1

    if violations:
        print(f"[FAIL] Scanned {scanned_files} shader file(s) (.usf/.ush/.slang). Found {len(violations)} violation(s) across {len(file_counts)} file(s):")
        for rel, cnt in sorted(file_counts.items(), key=lambda kv: -kv[1]):
            print(f"  {cnt:3d}  {rel}")
        print("\nAll occurrences:")
        for rel, lineno, reason, snippet in violations:
            print(f"  {rel}:{lineno} [{reason}]: {snippet}")
        return 1

    print(f"[PASS] check_shader_contracts: scanned {scanned_files} shader file(s) (.usf/.ush/.slang), 0 violations.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
