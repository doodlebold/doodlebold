#!/usr/bin/env python3
"""Checks the lines a branch changed with clang-format and clang-tidy: seconds, where the lint preset takes minutes for every file.

  tools/lint_changed.py              what changed since the branch left dev, uncommitted changes too
  tools/lint_changed.py --base REF   since it left another branch or commit

Only changed lines count, so a file laid out before the rules were doesn't have to be laid out anew to change a line of it. A changed
header is read through a source file that includes it, and a new file counts once git has it (git add). Needs clang-format, git-clang-format and run-clang-tidy (Fedora's
clang-tools-extra and git-clang-format), and an everyday build (build/), for the commands and the files Qt's moc makes.
Exits 1 if either finds anything.
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
OWN = ["src", "plugins", "tests"]
TIDY_JOBS = 4  # clang-tidy takes about 0.6 GB on the interface's files (measured), and this has to fit beside a desktop
COMPILED = {".cpp", ".c"}
INCLUDED = {".h", ".inc"}
FILE_LINE = re.compile(r"^\+\+\+ b/(.*)$")
PROGRESS_LINE = re.compile(r"^\[\s*\d+/\d+\]")
CHANGE_LINE = re.compile(r"^@@ -\S+ \+(\d+)(?:,(\d+))? @@")


def output(*command: str) -> str:
    return subprocess.run(command, cwd=ROOT, check=True, capture_output=True, text=True).stdout


def changed_lines(diff: str) -> dict[str, list[list[int]]]:
    """For each file of a diff without context, the first and last line of each part it adds or changes."""
    changed: dict[str, list[list[int]]] = {}
    file = ""
    for line in diff.splitlines():
        if match := FILE_LINE.match(line):
            file = match.group(1)
        elif match := CHANGE_LINE.match(line):
            first, count = int(match.group(1)), int(match.group(2) or 1)
            if count and Path(file).suffix in COMPILED | INCLUDED:
                changed.setdefault(file, []).append([first, first + count - 1])
    return changed


def includer_of(header: str, sources: dict[str, str]) -> str | None:
    """A source that includes the header, the one named like it if there is one. The sources are given with their text."""
    name = re.compile(rf'#include "(?:[^"]*/)?{re.escape(Path(header).name)}"')
    including = [source for source, text in sorted(sources.items()) if name.search(text)]
    return next((source for source in including if Path(source).stem == Path(header).stem), next(iter(including), None))


def compiled_sources() -> dict[str, str]:
    commands = json.loads((BUILD / "compile_commands.json").read_text())
    files = {(Path(entry["directory"]) / entry["file"]).resolve() for entry in commands}
    own = [file for file in files if any(file.is_relative_to(ROOT / folder) for folder in OWN) and file.suffix in COMPILED]
    return {str(file.relative_to(ROOT)): file.read_text(encoding="utf-8", errors="replace") for file in own}


def format_status(base: str) -> int:
    extensions = ",".join(suffix[1:] for suffix in sorted(COMPILED | INCLUDED))
    run = subprocess.run(["git", "clang-format", "--diff", "--extensions", extensions, base, "--", *OWN], cwd=ROOT,
                         capture_output=True, text=True)
    if "\n@@ " in run.stdout:
        print("clang-format would lay these lines out otherwise (git clang-format " + base[:9] + " does it):\n" + run.stdout)
        return 1
    if run.returncode:
        sys.exit("lint_changed.py: git clang-format failed: " + run.stderr)
    return 0


def tidy_status(changed: dict[str, list[list[int]]]) -> int:
    sources = compiled_sources()
    to_read = set()
    for file in changed:
        source = file if file in sources else includer_of(file, sources) if Path(file).suffix in INCLUDED else None
        if source:
            to_read.add(source)
        else:
            print(f"lint_changed.py: clang-tidy doesn't read {file}: the everyday build compiles nothing with it")
    if not to_read:
        return 0
    lines = json.dumps([{"name": file, "lines": parts} for file, parts in changed.items()])
    patterns = [f"^{re.escape(str(ROOT / source))}$" for source in sorted(to_read)]
    run = subprocess.run(["run-clang-tidy", "-quiet", "-j", str(TIDY_JOBS), "-p", str(BUILD), "-warnings-as-errors=*", f"-line-filter={lines}", *patterns],
                         cwd=ROOT, capture_output=True, text=True)
    if run.returncode:
        print("\n".join(line for line in run.stdout.splitlines() if not PROGRESS_LINE.match(line)) or run.stderr)
    return run.returncode


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", default="dev", help="the branch or commit it left (default: dev)")
    base = output("git", "merge-base", "HEAD", parser.parse_args().base).strip()
    changed = changed_lines(output("git", "diff", "--no-ext-diff", "--no-color", "-U0", base, "--", *OWN))
    if not changed:
        print("lint_changed.py: no source line changed")
        return 0
    return 1 if format_status(base) + tidy_status(changed) else 0


if __name__ == "__main__":
    sys.exit(main())
