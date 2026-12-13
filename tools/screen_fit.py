#!/usr/bin/env python3
"""Opens every window and dialog Doodlebold has (the UI test ScreenFit.EveryWindowAndDialog) on common screens at every listed
UI size, offscreen, and prints which sizes fit each screen and every fault found.

Usage: tools/screen_fit.py <build dir> <output folder> [--jobs N] [--screens 1280x720,...] [--sizes 50,75,...]
Writes <output folder>/rows.tsv (one row a window, screen and size) and <output folder>/report.md.

A screen is given in logical px at a device pixel ratio of 1, as a desktop's scaling makes it (a 1920 x 1080 panel at 150 % is
1280 x 720); the work area is the screen less a 48 px taskbar. A window fits when it fits the work area at its opening size and
at its least size, nothing in it is cut off and no text is cut short.
"""

import argparse
import concurrent.futures
import json
import os
import subprocess
import sys
import tempfile

# Common screens, logical px: a 1080p laptop at 150 %, 1366 x 768, 1440 x 900, 1080p at 125 %, 1080p, 1440p at 150 % and 125 %,
# 1440p, 2560 x 1600, a 2400p panel at 200 %, and 4K at 100 %; each with a taskbar of TASKBAR px.
SCREENS = ["1280x720", "1366x768", "1440x900", "1536x864", "1920x1080", "1707x960", "2048x1152", "2560x1440", "2560x1600",
           "1920x1200", "3840x2160"]
SIZES = [50, 75, 90, 100, 125, 150, 200, 300]  # AppOptions::kUiSizes
TIMEOUT_SECONDS = 600  # one run: every window at one screen and size


TASKBAR = 48  # px: a taskbar at the bottom of each screen


# The offscreen platform can't make a screen with a taskbar: the screen made is the work area, the screen less the taskbar.
def screen_config(folder, screen):
    width, height = (int(n) for n in screen.split("x"))
    path = os.path.join(folder, f"screen-{screen}.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"screens": [{"name": screen, "x": 0, "y": 0, "width": width, "height": height - TASKBAR, "logicalDpi": 96,
                                "logicalBaseDpi": 96, "dpr": 1.0}]}, f)
    return path


def run(binary, folder, screen, size):
    rows = os.path.join(folder, f"rows-{screen}-{size}.tsv")
    if os.path.exists(rows):
        os.remove(rows)
    home = tempfile.mkdtemp(prefix=f"home-{screen}-{size}-", dir=folder)
    env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY", "QT_SCALE_FACTOR")}
    # The config is named from its own folder: Qt splits the platform's arguments at colons, which a Windows drive letter has.
    env.update({"QT_QPA_PLATFORM": f"offscreen:configfile=screen-{screen}.json", "DOODLEBOLD_TEST_UI_SIZE": str(size),
                "DOODLEBOLD_SCREEN_FIT": rows, "HOME": home, "XDG_CONFIG_HOME": os.path.join(home, "config"),
                "XDG_DATA_HOME": os.path.join(home, "data"), "XDG_CACHE_HOME": os.path.join(home, "cache"),
                "DOODLEBOLD_UI_SHARD": f"fit-{screen}-{size}"})
    result = subprocess.run([binary, "--gtest_filter=ScreenFit.*"], cwd=folder, env=env, capture_output=True, text=True,
                            timeout=TIMEOUT_SECONDS)
    if result.returncode != 0 or not os.path.exists(rows):
        return screen, size, None, result.stdout[-2000:] + result.stderr[-2000:]
    with open(rows, encoding="utf-8") as f:
        return screen, size, [line.rstrip("\n").split("\t") for line in f if line.strip()], ""


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("build")
    parser.add_argument("output")
    parser.add_argument("--jobs", type=int, default=4)
    parser.add_argument("--screens", default=",".join(SCREENS))
    parser.add_argument("--sizes", default=",".join(str(s) for s in SIZES))
    args = parser.parse_args()
    binary = os.path.abspath(os.path.join(args.build, "tests", "doodlebold_ui_tests"))
    folder = os.path.abspath(args.output)
    os.makedirs(folder, exist_ok=True)
    screens = args.screens.split(",")
    sizes = [int(s) for s in args.sizes.split(",")]
    for screen in screens:
        screen_config(folder, screen)

    results = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for screen, size, rows, error in pool.map(lambda job: run(binary, folder, *job), [(s, z) for s in screens for z in sizes]):
            results[(screen, size)] = rows
            if rows is None:
                print(f"{screen} at {size} %: the run failed\n{error}", file=sys.stderr)

    with open(os.path.join(folder, "rows.tsv"), "w", encoding="utf-8") as f:
        f.write("screen\tsize\twindow\topening fits\topening\tleast fits\tleast\tcut off\ttext cut short\n")
        for key in sorted(results):
            for row in results[key] or []:
                f.write("\t".join(row) + "\n")

    # The table: whether every window fits the work area at its opening size and at its least size; then each fault inside a
    # window (cut off, text cut short), with the screens and sizes it shows at.
    lines = ["| screen | " + " | ".join(f"{z} %" for z in sizes) + " |", "|---|" + "---|" * len(sizes)]
    over = []
    inside = {}
    for screen in screens:
        cells = []
        for size in sizes:
            rows = results.get((screen, size))
            if rows is None:
                cells.append("run failed")
                continue
            too_big = [row[2] for row in rows if row[3] != "fits" or row[5] != "fits"]
            if not too_big:
                cells.append("fits")
            elif any(name.startswith("Main window") for name in too_big):
                cells.append("main window over")
            else:
                cells.append(f"{len(too_big)} over")
            for row in rows:
                if row[3] != "fits" or row[5] != "fits":
                    over.append(f"- {screen} at {size} %, {row[2]}: opens at {row[4]} ({row[3]}), least {row[6]} ({row[5]})")
                for kind, column in (("cut off", 7), ("text cut short", 8)):
                    if row[column] != "-":
                        inside.setdefault(f"{row[2]}: {kind}: {row[column]}", []).append(f"{screen}@{size}")
        lines.append(f"| {screen} | " + " | ".join(cells) + " |")
    faults_inside = [f"- {fault} — {len(where)} of {len(screens) * len(sizes)} runs ({', '.join(where[:6])}{', …' if len(where) > 6 else ''})"
                     for fault, where in sorted(inside.items(), key=lambda kv: -len(kv[1]))]
    with open(os.path.join(folder, "report.md"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n\n## Over the work area\n\n" + "\n".join(over) + "\n\n## Faults inside windows\n\n" +
                "\n".join(faults_inside) + "\n")
    print("\n".join(lines))
    print(f"\n{len(over)} windows over the work area, {len(faults_inside)} faults inside windows; all in {os.path.join(folder, 'report.md')}")


if __name__ == "__main__":
    main()
