#!/usr/bin/env python3
"""Static lint, format check, and Quint-to-C architecture guard for clawputer-adv."""

from __future__ import annotations

import glob
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CORE_DIR = ROOT / "components" / "cp_core"
TEST_DIR = ROOT / "test" / "host"
SPEC_FILE = ROOT / "spec" / "clawputer.qnt"

FORBIDDEN_IN_CORE = [
    (r"\b(malloc|calloc|realloc|free)\s*\(", "dynamic memory allocation forbidden in cp_core"),
    (r'#include\s+[<"]esp_', "ESP-IDF headers forbidden in pure cp_core"),
    (r'#include\s+[<"]freertos/', "FreeRTOS headers forbidden in pure cp_core"),
    (r"\b(printf|fprintf|ESP_LOG[EWIHDV])\s*\(", "I/O logging forbidden in pure cp_core"),
]

MAX_CORE_FILE_LINES = 600


def find_clang_format() -> str | None:
    exe = shutil.which("clang-format")
    if exe:
        return exe
    candidates = sorted(
        glob.glob(r"C:\Espressif\tools\esp-clang\*\esp-clang\bin\clang-format.exe"),
        reverse=True,
    )
    return candidates[0] if candidates else None


def check_core_rules() -> list[str]:
    errors: list[str] = []
    if not CORE_DIR.exists():
        return errors
    for path in sorted(CORE_DIR.rglob("*")):
        if path.suffix not in {".c", ".h"}:
            continue
        text = path.read_text(encoding="utf-8")
        lines = text.splitlines()
        if len(lines) > MAX_CORE_FILE_LINES:
            errors.append(f"{path.relative_to(ROOT)}: {len(lines)} lines exceeds limit {MAX_CORE_FILE_LINES}")
        for idx, line in enumerate(lines, 1):
            stripped = line.strip()
            if stripped.startswith("//") or stripped.startswith("*"):
                continue
            for pat, reason in FORBIDDEN_IN_CORE:
                if re.search(pat, line):
                    errors.append(f"{path.relative_to(ROOT)}:{idx}: {reason}")
    return errors


def check_spec_parity() -> list[str]:
    errors: list[str] = []
    header = CORE_DIR / "include" / "cp_core.h"
    if not SPEC_FILE.exists() or not header.exists():
        return errors
    spec_text = SPEC_FILE.read_text(encoding="utf-8")
    hdr_text = header.read_text(encoding="utf-8")
    spec_fns = sorted(set(re.findall(r"pure def can([A-Za-z0-9_]+)\(", spec_text)))
    for name in spec_fns:
        snake = re.sub(r"(?<!^)(?=[A-Z])", "_", name).upper()
        ev = f"CP_EV_{snake}"
        if ev not in hdr_text:
            errors.append(f"Quint transition can{name} missing C event enum {ev} in cp_core.h")
    return errors


def check_format() -> list[str]:
    errors: list[str] = []
    cf = find_clang_format()
    if not cf:
        print("[lint] clang-format not found; skipping format check")
        return errors
    files = [
        str(p)
        for base in (ROOT / "components", ROOT / "main", TEST_DIR)
        if base.exists()
        for p in sorted(base.rglob("*"))
        if p.suffix in {".c", ".h"}
        and not ({"upstream", "mu", "mu_ttf", "ime_core", "skk_core", "minimp3", "opus"} & set(p.parts))
    ]
    if not files:
        return errors
    res = subprocess.run(
        [cf, "--dry-run", "--Werror", *files],
        cwd=str(ROOT),
        capture_output=True,
        text=True,
    )
    if res.returncode != 0:
        errors.append("clang-format violations detected (run tools/harness/fmt.ps1):\n" + res.stderr.strip())
    return errors


def main() -> int:
    errors: list[str] = []
    errors.extend(check_core_rules())
    errors.extend(check_spec_parity())
    errors.extend(check_format())
    if errors:
        for e in errors:
            print(f"[FAIL] {e}", file=sys.stderr)
        return 1
    print("[ok] harness lint + format + spec parity passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
