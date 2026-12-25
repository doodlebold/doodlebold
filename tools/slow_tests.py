#!/usr/bin/env python3
"""Names the tests that took over 5 seconds and aren't in tools/slow_tests_allowlist.txt, which gives each one there its reason.

  tools/slow_tests.py             after a ctest run in build/, for the tests of that run
  tools/slow_tests.py FILE...     for the runs in these files: ctest's LastTest.log or its --output-junit file

Exits 1 if it names any. The time is the machine's as it was: a test near the limit can go over it on a busy one, and under a
sanitizer everything takes longer, so use it on the everyday build. tools/check.py says the same after its runs, as a note.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ALLOWED = ROOT / "tools/slow_tests_allowlist.txt"
LAST_RUN = ROOT / "build/Testing/Temporary/LastTest.log"
# The longest a test may take without a reason. Of the 2,151 tests on 2026-12-24, 8 took longer, and each new one like them makes
# every check of every change longer.
MOST_SECONDS = 5.0
PASSED = re.compile(r"\[       OK \] (\w+(?:/\w+)*\.\w+(?:/\w+)*)(?:, where .*)? \((\d+) ms\)")


def times_in(output: str) -> dict[str, float]:
    """Each test's seconds, by its name; the longest where it ran more than once, as at another UI size."""
    times: dict[str, float] = {}
    for name, ms in PASSED.findall(output):
        times[name] = max(times.get(name, 0.0), int(ms) / 1000)
    return times


def allowed_in(text: str) -> set[str]:
    """The names in the list. One without its reason is an error."""
    names = set()
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, _, reason = line.partition("#")
        if not reason.strip():
            raise ValueError(f"slow_tests_allowlist.txt gives no reason for {name.strip()}")
        names.add(name.strip())
    return names


def unexplained(output: str, allowed: set[str]) -> list[str]:
    slow = {name: seconds for name, seconds in times_in(output).items() if seconds > MOST_SECONDS and name not in allowed}
    return [f"{name} took {seconds:.1f} s" for name, seconds in sorted(slow.items(), key=lambda item: -item[1])]


def main() -> int:
    files = [Path(arg) for arg in sys.argv[1:]] or [LAST_RUN]
    output = "".join(file.read_text(encoding="utf-8", errors="replace") for file in files)
    if not times_in(output):
        sys.exit("slow_tests.py: no test's time in " + ", ".join(map(str, files)))
    found = unexplained(output, allowed_in(ALLOWED.read_text()))
    for line in found:
        print(f"{line}, over {MOST_SECONDS:.0f}: shorten it, or give its reason in {ALLOWED.relative_to(ROOT)}")
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
