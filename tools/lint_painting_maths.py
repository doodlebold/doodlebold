#!/usr/bin/env python3
"""Flags calls to the system's maths functions in the painting code, which takes them from src/core/util/Maths.h.

Usage: tools/lint_painting_maths.py
Exits 1 and prints file:line: what for each finding; 0 when the painting code is clean.

Every system's maths library rounds pow, exp, sin and the like a little differently, so a stroke that calls them paints different
pixels on Linux, Windows and macOS, and the brush pixels (tools/README.md) fail on all but one. What IEEE 754 gives one right answer
for is left alone: sqrt, fmod, remainder, floor, ceil, round, abs and the like.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PAINTING = ["src/core/brush", "src/core/stroke", "src/core/paint", "src/core/raster", "src/core/transform"]
SUFFIXES = {".cpp", ".h", ".inc"}

FUNCTIONS = ("pow|exp|exp2|exp10|expm1|log|log2|log10|log1p|hypot|cbrt|sin|cos|tan|asin|acos|atan|atan2|sinh|cosh|tanh|"
             "asinh|acosh|atanh|erf|erfc|tgamma|lgamma")
# std::pow and ::pow, with or without a call, so that passing one on is caught too.
QUALIFIED = re.compile(rf"(?:\bstd|(?<![\w>]))::(?:{FUNCTIONS})[fl]?\b")
# pow(x, y) as C has it. Not log(), which is also what the timing log's own function is called.
BARE = re.compile(rf"(?<![\w.:>])(?!log\()(?:{FUNCTIONS})[fl]?\(")
QT = re.compile(r"\bq(?:Pow|Exp|Ln|Hypot|Sin|Cos|Tan|Asin|Acos|Atan|Atan2)\(")


def check(text: str) -> list[tuple[int, str]]:
    found = []
    for number, line in enumerate(text.splitlines(), 1):
        code = line.split("//", 1)[0]
        for pattern in (QUALIFIED, BARE, QT):
            found += [(number, match.group().rstrip("(")) for match in pattern.finditer(code)]
    return found


def main() -> int:
    files = [path for folder in PAINTING for path in sorted((ROOT / folder).rglob("*")) if path.suffix in SUFFIXES]
    if not files:
        print("no painting code found: the folders in PAINTING have moved")
        return 1
    findings = [f"{path.relative_to(ROOT).as_posix()}:{number}: {name} is the system's: call maths:: (src/core/util/Maths.h)"
                for path in files for number, name in check(path.read_text(encoding="utf-8"))]
    print("\n".join(findings) if findings else "the painting code calls no maths function of the system's")
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
