#!/usr/bin/env python3
"""Flags test names longer than the project's limit.

Usage: tools/lint_test_names.py
Exits 1 and prints file:line: what for each finding; 0 when every test name is within the limit.

A test's name is the one thing it checks, as a short claim (ClearKeepsOneEmptyLayer), not the steps: details go in the test's
comment or its failure messages. Long sentence names made test lists, failure reports and filters hard to read.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TESTS = ROOT / "tests"
# The most characters a test's name may have, its suite's left out: about five words, room for a short claim. Chosen on
# 2026-12-16 when 1,299 of 2,238 names were longer (the longest 91) and every one was shortened to it.
MOST_CHARACTERS = 35
TEST = re.compile(r"\bTEST(?:_F|_P)?\(\s*(\w+)\s*,\s*(\w+)\s*\)")


def check(text: str) -> list[tuple[int, str]]:
    found = []
    for match in TEST.finditer(text):
        name = match.group(2)
        if len(name) > MOST_CHARACTERS:
            line = text.count("\n", 0, match.start()) + 1
            found.append((line, f"{match.group(1)}.{name} is {len(name)} characters, over {MOST_CHARACTERS}"))
    return found


def main() -> int:
    findings = 0
    for path in sorted(TESTS.rglob("*.cpp")):
        for line, what in check(path.read_text(encoding="utf-8", errors="replace")):
            print(f"{path.relative_to(ROOT)}:{line}: {what}")
            findings += 1
    return 1 if findings else 0


if __name__ == "__main__":
    sys.exit(main())
