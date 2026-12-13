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

# Common screens, by the logical size a desktop's scaling makes of the panel, with the panel's own pixels and that scaling: Qt
# draws text at the panel's pixels, so a 1080p panel at 150 % lays text out a little taller than a 1280 x 720 panel at 100 %. Each
# has a taskbar of TASKBAR logical px.
PANELS = {"1280x720": (1920, 1080, 1.5), "1366x768": (1366, 768, 1.0), "1440x900": (1440, 900, 1.0), "1536x864": (1920, 1080, 1.25),
          "1920x1080": (1920, 1080, 1.0), "1707x960": (2560, 1440, 1.5), "2048x1152": (2560, 1440, 1.25),
          "2560x1440": (2560, 1440, 1.0), "2560x1600": (2560, 1600, 1.0), "1920x1200": (3840, 2400, 2.0),
          "3840x2160": (3840, 2160, 1.0)}
SCREENS = list(PANELS)
BASE_DPI = 96  # the logical DPI of a panel at 100 %
SIZES = [50, 75, 90, 100, 125, 150, 200, 300]  # AppOptions::kUiSizes
TIMEOUT_SECONDS = 600  # one run: every window at one screen and size


TASKBAR = 48  # px: a taskbar at the bottom of each screen


# The offscreen platform can't make a screen with a taskbar: the screen made is the work area, the panel less the taskbar. It is
# given as a desktop gives it, in panel pixels at a logical DPI of its scaling, which Qt turns into its logical size and ratio.
def screen_config(folder, screen):
    width, height, scaling = PANELS.get(screen) or (*(int(n) for n in screen.split("x")), 1.0)
    path = os.path.join(folder, f"screen-{screen}.json")
    with open(path, "w", encoding="utf-8") as f:
        json.dump({"screens": [{"name": screen, "x": 0, "y": 0, "width": width, "height": height - round(TASKBAR * scaling),
                                "logicalDpi": round(BASE_DPI * scaling), "logicalBaseDpi": BASE_DPI, "dpr": 1.0}]}, f)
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
