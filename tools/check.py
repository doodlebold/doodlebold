#!/usr/bin/env python3
"""Builds, then runs the tests, leaving out each test program that already passed exactly as it is now.

  tools/check.py                the tests of test-before-merge, test-thread-counts and linux-ui-gl
  tools/check.py PRESET...      those of these test presets (CMakePresets.json)
  tools/check.py --all          every one of them, whatever passed before

A program is left out only if it is the same to the last byte as one that passed, and so is everything else that can change what it
does: see key(). When any of that can't be told, it runs. A pass is recorded only when every test of the program ran and passed.
The tests run in an environment of this tool's own (test_environment), never on the desktop. Linux only.

The record is a file for each pass in ~/.cache/doodlebold-checks, shared by every checkout. Deleting it is always safe.
"""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ElementTree
from collections.abc import Iterable
from pathlib import Path
from typing import NamedTuple

import slow_tests

ROOT = Path(__file__).resolve().parent.parent
RECORD = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "doodlebold-checks"
PRESETS = ["test-before-merge", "test-thread-counts", "linux-ui-gl"]
OPENGL_PRESET = "linux-ui-gl"

# What the test programs read besides themselves, all of it part of every key. In the source tree: the fixtures, the presets (which
# hold settings that ctest's list of the tests doesn't show), the sanitizers' suppressions and what names the functions they go by.
SOURCE_INPUTS = ["tests/fixtures", "CMakePresets.json", "tools/sanitizer-suppressions", "tools/sanitizer-symbolizer"]
# In the build folder: the plugins the tests load, the helper program they start and the screens the UI tests run on.
BUILD_INPUTS = ["tests/test-plugins", "tests/screens", "src/doodlebold-plugin-host"]

# The variables the tests get from outside, each part of the key. Nothing else reaches them: not DISPLAY or WAYLAND_DISPLAY, so
# they never touch the desktop, and none of the DOODLEBOLD_, GTEST_, QT_ or CI ones that change what they do.
PASSED_ON = re.compile(r"LANG|LANGUAGE|LC_\w+|TZ|USER|LOGNAME|TMPDIR|XDG_RUNTIME_DIR")
# The system's own programs only, whose versions the key holds: a program in the user's folders could change unseen.
SEARCH_PATH = "/usr/bin:/bin"

# The tests that skip on every run by design, and where each one runs instead. A run that skipped any other isn't a pass. What makes
# each one skip is in the key too, so a pass is never taken for one where another test would have skipped.
NEEDS_OPENGL = r"\w+\.\w+OnGl"
SKIPPED_BY_DESIGN = {
    NEEDS_OPENGL: f"needs OpenGL: {OPENGL_PRESET} runs it, and opengl_coverage says whether it has",
    r"SmallDisplay\.\w+": "needs a small screen: doodlebold_ui_small_display runs it, and fails if it skips",
    r"FrameStoreTest\.SaveOverOtherCaseKeepsUndo": "needs a disk that takes A and a for the same name, as Windows has",
    # Each of these runs only where a variable is set, and none of the three variables is PASSED_ON.
    r"CrashReport\.CrashingChild": "not a test of its own: the other CrashReport tests start the program again as it, to crash",
    r"PanelShots\.PencilAndMarkerControls": "makes pictures to look at, by hand (DOODLEBOLD_PANEL_SHOTS)",
    r"ScreenFit\.EveryWindowAndDialog": "tools/screen_fit.py runs it, by hand (DOODLEBOLD_SCREEN_FIT)",
}
SKIPPED_LINE = re.compile(r"^\[  SKIPPED \] (\w+(?:/\w+)*\.\w+(?:/\w+)*)", re.M)

# Enough for the output of any test (the longest is a UI shard's, under 1 MB). ctest's own limit for a passed one, 1 KB, would cut off
# the lines that say what was skipped.
OUTPUT_BYTES = 64 * 1024 * 1024
READ_BYTES = 1024 * 1024


class Test(NamedTuple):
    name: str
    command: list[str]
    properties: dict


class Pass(NamedTuple):
    commit: str
    when: str
    skipped: list[str]


class Result(NamedTuple):
    why_not: str  # why it isn't a pass, or empty
    skipped: list[str]


class Outcome(NamedTuple):
    status: int
    skipped: set[str]  # by design, in the programs that passed now or before
    all_passed: bool


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with open(path, "rb") as file:
        while block := file.read(READ_BYTES):
            digest.update(block)
    return digest.hexdigest()


def contents(paths: Iterable[Path]) -> dict[str, str]:
    """The digest of each file, and of every file in each folder. A path that isn't there says so: it may come later."""
    found = {}
    for path in paths:
        if path.is_dir():
            found |= {str(file): sha256(file) for file in sorted(path.rglob("*")) if file.is_file()}
        else:
            found[str(path)] = sha256(path) if path.is_file() else "missing"
    return found


# --- The presets and their tests ---------------------------------------------------------------------------------------------------


def preset_value(presets: list[dict], name: str, field: str) -> str | None:
    """A preset's field, its own or the first one it inherits."""
    preset = next(p for p in presets if p["name"] == name)
    if field in preset:
        return preset[field]
    parents = preset.get("inherits", [])
    for parent in [parents] if isinstance(parents, str) else parents:
        if (value := preset_value(presets, parent, field)) is not None:
            return value
    return None


def configure_preset_of(root: Path, test_preset: str) -> str:
    presets = json.loads((root / "CMakePresets.json").read_text())["testPresets"]
    if test_preset not in [p["name"] for p in presets if not p.get("hidden")]:
        sys.exit(f"check.py: there is no test preset {test_preset}: ctest --list-presets names them")
    return preset_value(presets, test_preset, "configurePreset")


def build_folder(root: Path, configure_preset: str) -> Path:
    presets = json.loads((root / "CMakePresets.json").read_text())["configurePresets"]
    folder = preset_value(presets, configure_preset, "binaryDir")
    return Path(folder.replace("${sourceDir}", str(root)).replace("${presetName}", configure_preset))


def tests_of(root: Path, preset: str, env: dict[str, str]) -> list[Test]:
    """The preset's tests as ctest would run them: their commands and every property, the environment among them."""
    listed = subprocess.run(["ctest", "--preset", preset, "--show-only=json-v1"], cwd=root, env=env, check=True,
                            stdout=subprocess.PIPE).stdout
    return [Test(t["name"], t.get("command", []), {p["name"]: p["value"] for p in t.get("properties", [])})
            for t in json.loads(listed)["tests"]]


def program_of(test: Test, build: Path) -> str:
    """The program of this build that the test runs, itself or through another (xvfb-run). Empty for a test that runs none."""
    return next((word for word in test.command if Path(word).is_relative_to(build) and Path(word).is_file()), "")


def by_program(tests: list[Test], build: Path) -> dict[str, list[Test]]:
    groups: dict[str, list[Test]] = {}
    for test in tests:
        groups.setdefault(program_of(test, build), []).append(test)
    return groups


# --- What a result depends on -------------------------------------------------------------------------------------------------------


def test_environment(home: Path) -> dict[str, str]:
    kept = {name: value for name, value in os.environ.items() if PASSED_ON.fullmatch(name)}
    return kept | {"PATH": SEARCH_PATH, "HOME": str(home), "QT_QPA_PLATFORM": "offscreen"}


def installed_packages() -> str:
    """Every installed package with its version: Qt, the C library, Mesa, the fonts, ffmpeg. Raises where they can't be listed."""
    query = ["rpm", "-qa", "--qf", "%{NAME} %{EVR} %{ARCH} %{SHA256HEADER}\n"] if shutil.which("rpm") else ["dpkg-query", "-W"]
    listed = subprocess.run(query, check=True, capture_output=True, text=True).stdout
    if not listed.strip():
        raise OSError("no packages listed")
    return hashlib.sha256("\n".join(sorted(listed.splitlines())).encode()).hexdigest()


def control_group_limits() -> list[str]:
    """The memory and processor limits on this process, from its control group up: the program sizes itself by them."""
    own = next(line[3:] for line in Path("/proc/self/cgroup").read_text().splitlines() if line.startswith("0::"))
    group = Path("/sys/fs/cgroup") / own.strip("/")
    limits = []
    while group.is_relative_to("/sys/fs/cgroup"):
        limits += [(group / name).read_text().strip() for name in ("memory.max", "cpu.max") if (group / name).exists()]
        group = group.parent
    return [limit for limit in limits if not limit.startswith("max")]


def graphics() -> list[str]:
    """The graphics devices there are: with the packages, and no display passed on, what decides whether a test finds OpenGL."""
    devices = Path("/dev/dri")
    return sorted(device.name for device in devices.iterdir()) if devices.is_dir() else []


def ignores_case(folder: str) -> bool:
    """Whether the folder's disk takes a name in capitals for the same one."""
    with tempfile.NamedTemporaryFile(prefix="case", dir=folder) as file:
        return Path(folder, Path(file.name).name.upper()).exists()


def machine() -> dict:
    """The system and the machine, as far as a test can notice them. Raises OSError or CalledProcessError where that can't be told."""
    import resource  # Unix only: imported here so the module, and its tests, load on Windows too
    processor = Path("/proc/cpuinfo").read_text().split("\n\n")[0]
    return {
        "packages": installed_packages(),
        "kernel": platform.release() + platform.version(),
        "machine": Path("/etc/machine-id").read_text(),
        "processor": re.findall(r"^(?:model name|microcode|flags)\s*:.*", processor, re.M),
        "cores": sorted(os.sched_getaffinity(0)),
        "memory": re.findall(r"^(?:MemTotal|SwapTotal):.*", Path("/proc/meminfo").read_text(), re.M),
        "limits": control_group_limits(),
        "niceness": os.nice(0),
        "resources": [resource.getrlimit(limit) for limit in (resource.RLIMIT_NOFILE, resource.RLIMIT_STACK, resource.RLIMIT_AS)],
        "graphics": graphics(),
        "temporary files": [tempfile.gettempdir(), ignores_case(tempfile.gettempdir())],
        "time zone": os.path.realpath("/etc/localtime"),
    }


def libraries_of(program: Path) -> list[Path]:
    """The shared libraries the program loads as it starts. Those it loads later are the packages' (machine) or BUILD_INPUTS'."""
    if program.read_bytes()[:4] != b"\x7fELF":
        return []
    listed = subprocess.run(["ldd", str(program)], capture_output=True, text=True, env={"PATH": SEARCH_PATH}).stdout
    if "not found" in listed:
        raise OSError(f"{program} misses a library")
    return [Path(path) for path in re.findall(r"(/\S+) \(0x", listed)]


def key(root: Path, build: Path, preset: str, program: str, tests: list[Test], env: dict[str, str], system: dict) -> str:
    """Names everything the results of these tests depend on. Two runs with the same key give the same results."""
    # Each once: a program has up to thousands of tests.
    named = [Path(word) for word in {word for test in tests for word in test.command} if word.startswith("/") and Path(word).exists()]
    inputs = [root / path for path in SOURCE_INPUTS] + [build / path for path in BUILD_INPUTS]
    parts = {
        "tool": sha256(Path(__file__)),
        "preset": preset,
        "tests": sorted(tests),
        "files": contents([*named, *inputs]),
        "libraries": contents(libraries_of(Path(program))),
        "environment": env,
        "system": system,
    }
    return hashlib.sha256(json.dumps(parts, sort_keys=True).encode()).hexdigest()


# --- The record ---------------------------------------------------------------------------------------------------------------------


def commit_of(root: Path) -> str:
    """The checked-out commit, saying so when the files aren't quite that commit's."""
    def git(*args: str) -> str:
        return subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True, text=True).stdout.strip()
    return git("rev-parse", "--short", "HEAD") + (" with uncommitted changes" if git("status", "--porcelain") else "")


def recorded_pass(record: Path, wanted: str) -> Pass | None:
    """The pass with this key, or None if there is none or its file can't be made sense of."""
    try:
        kept = json.loads((record / f"{wanted}.json").read_text())
        return Pass(kept["commit"], kept["when"], list(kept["skipped"])) if kept["key"] == wanted else None
    except (OSError, ValueError, KeyError, TypeError):
        return None


def write_pass(record: Path, passed: str, program: str, count: int, commit: str, skipped: list[str]) -> None:
    """Written beside its place and moved there in one step, so another session never reads half a file."""
    record.mkdir(parents=True, exist_ok=True)
    kept = {"key": passed, "program": program, "tests": count, "commit": commit, "when": time.strftime("%Y-%m-%d %H:%M"),
            "skipped": skipped}
    with tempfile.NamedTemporaryFile("w", dir=record, suffix=".part", delete=False) as file:
        json.dump(kept, file)
    os.replace(file.name, record / f"{passed}.json")


# --- Running them -------------------------------------------------------------------------------------------------------------------


def empty_homes(tests: list[Test], build: Path, own_home: Path) -> None:
    """Every run starts from empty home folders, so that none rests on what an earlier run left there."""
    homes = {own_home}
    for test in tests:
        homes |= {Path(value.removeprefix("HOME=")) for value in test.properties.get("ENVIRONMENT", []) if value.startswith("HOME=")}
    for home in homes:
        if home.is_relative_to(build) and home != build:
            shutil.rmtree(home, ignore_errors=True)
            home.mkdir(parents=True)


def result_of(case: ElementTree.Element) -> Result:
    skipped = sorted(set(SKIPPED_LINE.findall(case.findtext("system-out") or "")))
    unexpected = [name for name in skipped if not any(re.fullmatch(pattern, name) for pattern in SKIPPED_BY_DESIGN)]
    ran = case.get("status") == "run" and case.find("failure") is None
    # The unit tests are run one by one, and ctest says of one that skipped that it wasn't run.
    skipped_whole = case.find("skipped") is not None and bool(skipped)
    if not ran and not skipped_whole:
        return Result("failed or didn't run", skipped)
    return Result(f"skipped {', '.join(unexpected)}" if unexpected else "", skipped)


def results_in(junit: Path) -> dict[str, Result]:
    """What became of each test ctest ran. Nothing if ctest left no results."""
    try:
        return {case.get("name", ""): result_of(case) for case in ElementTree.parse(junit).getroot().iter("testcase")}
    except (OSError, ElementTree.ParseError):
        return {}


def why_not_a_pass(tests: list[Test], results: dict[str, Result]) -> str:
    """Empty if every one of the tests ran and passed."""
    whys = [(test.name, results[test.name].why_not if test.name in results else "didn't run") for test in tests]
    return "; ".join(f"{name} {why}" for name, why in whys if why)


def run_tests(root: Path, preset: str, tests: list[Test], env: dict[str, str]) -> tuple[int, dict[str, Result]]:
    with tempfile.TemporaryDirectory() as folder:
        names, junit = Path(folder) / "tests.txt", Path(folder) / "results.xml"
        names.write_text("".join(f"{test.name}\n" for test in tests))
        status = subprocess.run(["ctest", "--preset", preset, "--tests-from-file", str(names), "--output-junit", str(junit),
                                 "--test-output-size-passed", str(OUTPUT_BYTES), "--test-output-size-failed", str(OUTPUT_BYTES)],
                                cwd=root, env=env).returncode
        if junit.exists() and "sanitizer" not in configure_preset_of(root, preset):  # under one, every test takes longer
            for slow in slow_tests.unexplained(junit.read_text(), slow_tests.allowed_in(slow_tests.ALLOWED.read_text())):
                print(f"check: note: {slow}: shorten it, or give its reason in {slow_tests.ALLOWED.name}")
        return status, results_in(junit)


def check_preset(root: Path, preset: str, record: Path, everything: bool) -> Outcome:
    """Runs what has to run of one preset and records what passed."""
    build = build_folder(root, configure_preset_of(root, preset))
    own_home = build / "check-home"
    env = test_environment(own_home)
    try:
        system = machine()
    except (OSError, StopIteration, subprocess.CalledProcessError) as why:
        print(f"check: this system can't be told apart from another ({why}), so everything runs and nothing is recorded")
        system = None

    def key_of(program: str, tests: list[Test]) -> str | None:
        try:
            return key(root, build, preset, program, tests, env, system) if program and system else None
        except OSError:
            return None

    groups = by_program(tests_of(root, preset, env), build)
    keys = {program: key_of(program, tests) for program, tests in groups.items()}
    to_run = []
    all_skipped: set[str] = set()
    for program, tests in groups.items():
        name = Path(program).name or "the checks of the sources"
        before = recorded_pass(record, keys[program]) if keys[program] and not everything else None
        if before:
            print(f"check: {preset}: SKIPPED {name}, {len(tests)} tests: the same program passed at {before.commit}, {before.when}")
            all_skipped |= set(before.skipped)
        else:
            print(f"check: {preset}: running {name}, {len(tests)} tests")
            to_run.append(program)
    sys.stdout.flush()
    if not to_run:
        return Outcome(0, all_skipped, True)

    commit = commit_of(root)
    running = [test for program in to_run for test in groups[program]]
    empty_homes(running, build, own_home)
    status, results = run_tests(root, preset, running, env)
    all_passed = status == 0
    for program in to_run:
        why = why_not_a_pass(groups[program], results)
        # Something built or edited while the tests ran: what passed may be neither the one nor the other.
        if not why and keys[program] and key_of(program, groups[program]) != keys[program]:
            why = "it changed while its tests ran"
        skipped = sorted({name for test in groups[program] if test.name in results for name in results[test.name].skipped})
        all_skipped |= set(skipped)
        all_passed = all_passed and not why
        if why and program:
            print(f"check: {preset}: {Path(program).name} isn't recorded as passed: {why}")
        elif not why and keys[program]:
            write_pass(record, keys[program], program, len(groups[program]), commit, skipped)
    return Outcome(status, all_skipped, all_passed)


def opengl_coverage(outcomes: dict[str, Outcome]) -> str:
    """Says whether the tests that skipped for want of OpenGL ran where there is some. Their skipping is no failure, so it must be said.

    Only this run's word counts, passes on record included: it has built the program it speaks of.
    """
    skipped = {name for outcome in outcomes.values() for name in outcome.skipped if re.fullmatch(NEEDS_OPENGL, name)}
    if not skipped:
        return ""
    if OPENGL_PRESET not in outcomes:
        return f"check: NOT RUN: {len(skipped)} tests that need OpenGL. tools/check.py {OPENGL_PRESET} runs them"
    if not outcomes[OPENGL_PRESET].all_passed:
        return f"check: NOT PASSED: the {len(skipped)} tests that need OpenGL, which skip elsewhere: see {OPENGL_PRESET} above"
    return f"check: the {len(skipped)} tests that skipped for want of OpenGL passed in {OPENGL_PRESET}"


def build(root: Path, configure_preset: str) -> int:
    for command in (["cmake", "--preset", configure_preset], ["cmake", "--build", "--preset", configure_preset]):
        if status := subprocess.run(command, cwd=root).returncode:
            return status
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("presets", nargs="*", metavar="PRESET", default=PRESETS)
    parser.add_argument("--all", action="store_true", help="run everything, whatever passed before")
    options = parser.parse_args()
    for configure_preset in dict.fromkeys(configure_preset_of(ROOT, preset) for preset in options.presets):
        if status := build(ROOT, configure_preset):
            return status
    # Each preset runs though one before it failed, so one run shows every failure.
    outcomes = {preset: check_preset(ROOT, preset, RECORD, options.all) for preset in options.presets}
    if said := opengl_coverage(outcomes):
        print(said)
    return next((outcome.status for outcome in outcomes.values() if outcome.status), 0)


if __name__ == "__main__":
    sys.exit(main())
