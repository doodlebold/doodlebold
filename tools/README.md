# Tools

How to build, test and package Doodlebold. Everything goes through CMake presets (`CMakePresets.json`), so a developer, the
workflows in `.github/workflows/` and every operating system run the same commands. CMake 3.25 or newer.

**The compiler** is Clang with the LLD linker, version 22 in every package. On Linux the presets ask for `clang`, `clang++` and LLD.
On Windows the `windows-clang` presets ask for `clang-cl`, Clang taking the Microsoft compiler's options, with Visual Studio's C++
library and Windows SDK, so the libraries built for that compiler (Qt's, vcpkg's) fit. The `windows-msvc` presets, with the Microsoft
compiler itself, are kept only for its address sanitizer, until that works with `clang-cl`. The MinGW presets use GCC.
CMake before 3.29 doesn't know how to ask for a linker and takes the system's own, which works too. The sanitizer presets also need
Clang's sanitizer libraries and `llvm-symbolizer`, which names the functions in their reports (Fedora's `compiler-rt` and `llvm`).
Without it functions go unnamed or take a neighbour's name, so the suppressions, which go by names, miss Qt's known leaks and races.

**A build folder that GCC made** needs `--fresh` once: `cmake --fresh --preset linux-develop`, and the same for each other preset in use.
Without it CMake drops the preset's settings as it changes the compiler, so a sanitizer folder would build without its sanitizer.

## Which one to run

| You want to | Run | Takes about (16 cores) |
|---|---|---|
| Build and check a change before committing | `cmake --workflow --preset test-before-commit` | 1 minute after an incremental build |
| Check a branch before merging | `cmake --workflow --preset test-before-merge` | 3 minutes after an incremental build |
| Check a change to threading code | `ctest --preset test-thread-counts` | 2 minutes |
| Do those two and the OpenGL tests, leaving out each test program that already passed exactly as it is now | `tools/check.py`; `--all` leaves nothing out ([more](#running-only-what-a-change-can-affect)) | Seconds to 7 minutes, plus building |
| Only build | `cmake --preset linux-develop` once, then `cmake --build --preset linux-develop` | Seconds to 2 minutes |
| Run some tests by name | `ctest --test-dir build -R 'BrushEngine'` | |
| Check what the canvas draws with OpenGL (the UI tests whose names end in `OnGl`, which skip or check less offscreen) | `cmake --build --preset linux-develop`, then `ctest --preset linux-ui-gl`: it starts a virtual display of its own (needs `xvfb-run`) | 20 seconds after a build |
| Look for memory errors (the plugin helper and the plugins are left out: the helper's own limits leave the sanitizer no room) | `cmake --workflow --preset linux-address-sanitizer` | 16 minutes |
| Look for undefined behaviour alone (overflows, bad shifts, casts and the like), in 5 GB of memory; the first one found stops its test | `cmake --workflow --preset linux-undefined-sanitizer` | 3 minutes after a build, 13 with it |
| Look for data races (by hand only; builds only the unit tests, and runs the `threads` label) | `cmake --workflow --preset linux-thread-sanitizer` | |
| Build an RPM and install it | `cmake --workflow --preset fedora-rpm`, then `sudo dnf install build-linux-release/*.rpm` | |
| Build the Windows zip on Windows | `cmake --workflow --preset windows-zip` (a Developer prompt, `VCPKG_ROOT` set, LLVM's `bin` on the `PATH`) | |
| Build and test on Windows | `cmake --workflow --preset windows-clang`, then `ctest --preset windows-clang-brush-pixels` for every brush-pixel case (the same prompt) | |
| Build and test on Windows without Visual Studio | `cmake --workflow --preset windows-mingw` (an MSYS2 MINGW64 shell with its gcc, cmake, ninja, qt6-base, qt6-svg, qt6-multimedia, gtest and libjpeg-turbo packages) | |
| Build the Windows zip on Linux | `cmake --workflow --preset windows-mingw-zip` (Fedora's mingw64 packages, which `ci/install-fedora-mingw-packages.sh` installs, or a `fedora:44` container) | 1.5 minutes |
| See whether a change made painting faster | `tools/compare_brush_speed.py` | 1 minute, plus building |
| Check that painting keeps within its speed budget, on a quiet machine | `cmake --workflow --preset linux-speed-budget` | |
| Check the formatting and clang-tidy of the lines a branch changed | `tools/lint_changed.py`, after an everyday build | Seconds |
| Check formatting, clang-tidy and every warning, in every file and the benches | `cmake --workflow --preset lint` | 4 minutes after a build |
| Lay out the sources as `.clang-format` says | `cmake --build build --target format` | Seconds |

The everyday build goes in `build/`, every other preset in `build-<preset>/`. `cmake --list-presets all` lists them.
Installing the same version again takes `sudo dnf reinstall`, or a higher release: `cmake --preset linux-release
-DDOODLEBOLD_RPM_RELEASE=2`.

Tests never touch the desktop: the UI tests run on Qt's `offscreen` platform, each shard with a home folder of its own.
Only release.yml starts the program itself, on a Windows runner.

## Formatting and lint

- **Layout:** `.clang-format` (LLVM's style, adjusted to the code) lays out the sources.
- **Checks:** `.clang-tidy` picks the checks: bugprone, performance, modernize, readability and the C++ Core Guidelines checks
  that fit Qt and the painting code. Each check left out says why in the file. `tests/`, `plugins/`, `tests/plugins/` and the
  painting folders (`src/core/stroke`, `paint`, `raster`) add a `.clang-tidy` of their own that leaves a few more out, each with
  its reason.
- **Warnings:** the project's own code builds with `-Wall -Wextra -Wpedantic -Wshadow -Wconversion` (`/W4` with `clang-cl` and MSVC). Qt's and
  miniz's headers are system headers, so their warnings don't show.
- **The `lint` preset** makes every warning an error, then fails on a file clang-format would change or anything clang-tidy
  reports. It needs clang-format and run-clang-tidy (Fedora's `clang-tools-extra`).

## Test labels

The test presets pick tests by their CTest label.

| Label | What | In |
|---|---|---|
| `unit` | The unit tests, the plugin loader's included | before commit, before merge, the address and undefined-behaviour sanitizers |
| `threads` | The unit suites that reach more than one thread: all but the few `tests/CMakeLists.txt` names, so a new suite is in | the thread sanitizer |
| `ui` | The UI tests, in 8 shards, and those that follow the screen and the UI size again at other sizes | before commit, before merge, the address and undefined-behaviour sanitizers |
| `ui-opengl` | The UI tests that need OpenGL, on a virtual display | `linux-ui-gl` |
| `tool-scripts` | The Python tools' tests (`tools/tests/`), the UI theme-token lint and the painting-maths lint | before commit, before merge |
| `brush-pixels-subset` | Some of the brush-pixel cases | before commit |
| `brush-pixels-all` | Every brush-pixel case, in parts | before merge |
| `brush-pixels-cores` | Every case again on 2 and on 4 threads, in the same parts | `test-thread-counts`, and ci.yml |
| `speed-budget` | Speed checks | `linux-speed-budget`, by hand: a busy machine fails them |

Two unit tests that check wall-clock time are left out of the gates by name, and so is `LargeTips.SavingWork…` (90 s) before a
commit. The presets say which.

## Running only what a change can affect

A change to the interface can't alter the brush pixels, so painting them all again tells nothing. `tools/check.py` builds, and then
leaves out each test program that already passed exactly as it is now. It doesn't guess which files matter. A program is left out only
if all of this is the same, to the last byte, as when it passed:

- the program, the libraries it loads, and the plugins, helper program, screens and fixtures it reads;
- each of its tests' commands and settings, the presets, and the sanitizers' suppressions;
- the variables it's given, the installed packages (Qt, Mesa, the fonts, ffmpeg and the rest), the kernel, and the machine with its
  processor, memory and limits. A run under another memory limit counts as another machine: the program sizes itself by it.

It says what it left out, and the commit that passed. Where any of this can't be told, the program runs. A pass is recorded only when
every test of a program ran and passed; the few that skip on every run by design are listed in the tool with their reasons, and any
other skip means no record. The Python tests and the lints always run, as what they read is the sources themselves. The tests get
no variable but the few the tool names, start from empty home folders, and never see the desktop.

The record is in `~/.cache/doodlebold-checks`, for every checkout and for several sessions at once. A program holds the path of the
checkout it was built in, so a pass in one checkout isn't one in another. The presets themselves always run everything. A test that fails
only now and then can hide behind an earlier pass, so run everything (`--all`, or the presets) before a release.

A change that alters what a test reads from outside its program adds it to `SOURCE_INPUTS` or `BUILD_INPUTS` in the tool.

## Slow tests

A test that takes over 5 seconds needs a reason in `slow_tests_allowlist.txt`. After an everyday run, `tools/slow_tests.py` names those
without one, and `tools/check.py` does so after its own runs. It's a note, not a failure: a busy machine can slow any test.

The thread sanitizer runs the painting 10 to 20 times slower, so there, and only there, the longest tests that repeat themselves do fewer
rounds or a spread of their settings (`tests/unit/ThreadCheck.h`). Tests about threads themselves keep every round.

## Brush pixels

The brush pixels are Doodlebold's golden results for its brushes: a saved record of the correct output, used to notice when it
changes by accident. `tests/fixtures/brush-pixels/` holds a few hundred cases. Each is a stroke painted with a certain tool and settings,
kept as a SHA-256 of the layer's 16-bit pixels, and for some cases a picture.

`build/tests/doodlebold_brush_pixels` paints every case again and compares it with its checksum. If even one pixel is different,
the case fails, and its new picture is saved in `build/tests/brush-pixels-differences/`, with the pixels that changed in magenta.
A change to brush code that isn't meant to change how brushes look must leave every case as it was.

The subset before a commit covers every tool at 200 px and at 1500 px over paint, two stabilizer sweeps, and every bristle tool's
Round Bristle at 200 px. Every case runs before a merge and on every merge to main.

The `bristles/` cases hold a bristle map's hairs, which are laid a pixel at a time, to their pixels. Each tool a bristle map shapes
and that works on a painted layer (the Pencil, Brush, Water Color, Marker, Blur and Smudge) paints Round Bristle at 50, 200 and
600 px and Sparse and Flat Bristle at 200 px, over the field. At 200 px one thing changes at a time: Hair at 1 % (the thinnest hair
with a width) and at 100 % (the widest), pressure on size turned the other way from the tool's start, and an empty layer. The Eraser
and Clone Stamp and the selection pens, which take the map through the Pencil's stamps, paint Round Bristle at 200 px. The Brush
also paints with its Direction at None, the paper and a selection, and the Brush and Water Color with a backlog at 1500 px: a
backlog lays waiting samples together into fuller dabs only for a tip 1000 px across or wider. The Marker paints the transparent
colour, which it lays off its events. The last case is the Brush a painter's pen lagged with on a 15000 px canvas: Round Bristle
at 150 px, Strength 61 %, Min Size 0 %, Angle -45° and Stabilizer 11.

If you did mean to change how a brush looks, write the checksums again and say so in your commit:

```bash
build/tests/doodlebold_brush_pixels --write tests/fixtures/brush-pixels
```

### Why the pixels match to the bit

Every system paints the same pixels, so there is one `checksums.txt`, and anyone can write it, on Linux or Windows.

- **The compiler:** `cmake/FloatingPoint.cmake` forbids fused multiply-adds, fast-math and processor-specific flags. The painting
  files are built with AVX2 and nothing newer (`-mavx2`, `/arch:AVX2`), and the program refuses processors without AVX2 at start-up.
- **The maths library:** every system rounds `pow`, `expm1`, `sin` and the like a little differently. With the system's own, MinGW-w64
  painted 141 of the 479 cases otherwise than Linux. So the painting calls one copy of these functions, built into the program,
  through `src/core/util/Maths.h`: musl's (`third_party/musl/`), and for speed CORE-MATH's float `expm1` and `log1p`
  (`third_party/core-math/`). What IEEE 754 gives one right answer for (`sqrt`, `fmod`, `floor` and the like) stays the system's.
- **The thread count** doesn't change a pixel (`brush-pixels-cores` proves it).

Two checks keep it so. `tools/lint_painting_maths.py` fails on a call to the system's functions in `src/core/brush`, `stroke`, `paint`,
`raster` or `transform`. The unit test `Maths.SameBitsEverywhere` names the function when one differs.

Measured on 2026-12-04: all 479 cases painted on Windows with GCC 16 (MinGW-w64) match the checksums that Linux had written with
glibc's functions, so changing the functions moved no pixel.

A MinGW build without optimization (`CMAKE_BUILD_TYPE=Debug`) is the exception: there `std::sqrt` calls MinGW's own function, which
rounds twice and misses the right answer about once in 4,000 times. Every other build uses the processor's instruction.

### Brush pixels on other platforms

Every platform is checked against the same `checksums.txt`. If one differs, find out where with a dump from a platform that matches:

```bash
# where the cases match; all of them come to more than 20 GB, so pick some
doodlebold_brush_pixels --check tests/fixtures/brush-pixels --only grid/pencil- --dump dumps
# where they don't, with dumps copied over: how many pixels moved and how far, and pictures of them
doodlebold_brush_pixels --compare dumps --only grid/pencil- --pictures pictures
```

`--write` gives the same checksums everywhere. The PNG files it writes can differ in their bytes between two versions of Qt while
holding the same picture, so commit only the pictures whose checksum changed.

A platform could also keep a checksum file of its own (`--checksums`, `--compare --within`, and the jobs of ci.yml that are run by hand).
That is from before every platform painted the same, and none is known to need it.

## Hardening

`cmake/Hardening.cmake` gives every build the usual protections against a memory error being turned into running code. Its
comments say what each one guards against.

- **Linux:** `-fstack-protector-strong`, `-fstack-clash-protection`, position-independent executables (the plugin helper too),
  full RELRO (`-z relro -z now`) and `-D_FORTIFY_SOURCE=3`. FORTIFY is left out of Debug builds, which aren't optimised, and out of
  the sanitizer builds, where AddressSanitizer replaces the same functions.
- **Windows:** Control Flow Guard (`/guard:cf`) with `clang-cl` and MSVC, and the stack protector with MinGW. The CET shadow stack (`/CETCOMPAT`) is
  left out, as it made painting 8 % slower.

None of them changes a floating-point result, and every brush-pixel case is the same with them. To see them on a linked
program: `readelf -h -l -d build/src/doodlebold` shows `DYN`, `GNU_RELRO` and `BIND_NOW`; on Windows, `dumpbin /headers /loadconfig`
shows `Guard`.

## The workflows

| File | When | Jobs |
|---|---|---|
| `pr.yml` | Every pull request | Linux (`test-before-commit`, in `fedora:44`), Windows (unit and UI tests) |
| `ci.yml` | Every push to main, or by hand | Linux (`test-before-merge` and `test-thread-counts`), ASan and UBSan, UI tests with OpenGL on Xvfb, Windows (unit and UI tests, brush pixels); by hand also the Windows platform checksums |
| `release.yml` | A release is published, or by hand | The Windows zip (started once on a clean runner), the RPM, the AppImage, attached to the release |

They all install their dependencies through `.github/actions/setup/` and build through the presets above. A step that takes
more than one command is a script in `ci/`, named for what it does, so the workflows read as the steps they take and each script
can be run on its own. pr.yml and ci.yml are templates until the repository has a remote: their headers say what to do then.

## Versions and releases

A release takes its version from its GitHub tag. Publish a release on GitHub under a tag `vX.Y.Z` (or `X.Y.Z`), for example
`v1.2.0`. release.yml passes the tag to every job as `DOODLEBOLD_RELEASE_VERSION`, and `cmake/Version.cmake` makes it the
build's version: About shows "Version 1.2.0 (abc1234)", with the commit it was built from, and the zip, RPM and AppImage are
named for it. Nothing in the repository needs changing for a release. A tag in any other form, such as `v1.2.0-beta` (an RPM
version can't hold a `-`), stops every job at configure with a message, before anything is packaged. Once the packages are
attached, release.yml writes the release's version to `VERSION` and commits it to the default branch (`ci/record-release-version.sh`;
only ever forward, so a fix released for an older version leaves it alone).

Any other build names the version in `VERSION`, the last release, with `-dev` after it, for example "Version 1.2.0-dev": work
after 1.2.0, not released. No build asks git anything. The commit comes from GitHub's `GITHUB_SHA`, so builds on GitHub show
it, for example "Version 1.2.0 (abc1234)", and a local build shows the version alone. The version and commit also go into bug
reports (Help > Report a Bug) and the tablet diagnostics report.

The program checks for a newer release itself (`src/core/util/UpdateCheck.*`, `src/ui/UpdateNotice.*`): at start, at most once a
day and unless Options > View turns it off, and from Help > Check for Updates. It asks GitHub's latest-release endpoint
(`api.github.com/repos/<owner>/<repo>/releases/latest`, which leaves out drafts and pre-releases), compares the release's tag with
the build's version part by part as numbers, and only tells the user, with a link to the release page. A `-dev` build counts as
after the release it names, so "1.2.0-dev" is not told of 1.2.0, only of 1.2.1 and later. For the check to see a release, it must be
published as a full release (not a pre-release) under its `vX.Y.Z` tag. The Windows zip needs Qt's `tls` plugins for HTTPS:
windeployqt and `cmake/MinGWDeploy.cmake` put them beside the exe.

To build a release by hand: `cmake --preset linux-release -DDOODLEBOLD_RELEASE_VERSION=v1.2.0`. The version is set at the
first configure of a build folder; to change it, pass `-DDOODLEBOLD_RELEASE_VERSION=` again (empty for a `-dev` build).

## Other tools

| Tool | What it does |
|---|---|
| `compare_brush_speed.py` | Measures how much faster or slower this checkout paints than another commit, which it builds itself with the benches on, both with Clang and LLD. Linux only: CPU counters through `perf` (`perf_event_paranoid` at 2 or lower); `--time` needs `taskset`, `--screen` needs `xvfb-run` and Mesa. `--help` for its options. Speed is judged on 2 and 4 cores and software OpenGL, as typical machines have, never on one fast machine alone. |
| `check.py` | Builds, then runs the tests that a change can affect: [above](#running-only-what-a-change-can-affect). `tools/check.py PRESET...` does it for other test presets, the sanitizers' among them. Linux only. |
| `slow_tests.py` | Names the tests of the last run that took over 5 seconds without a reason in `slow_tests_allowlist.txt`. |
| `lint_changed.py` | clang-format and clang-tidy on the lines changed since the branch left `dev` (`--base` for another). Needs Fedora's `clang-tools-extra` and `git-clang-format`. |
| `generate_brush_pictures.py` | Draws the built-in brush pictures in `resources/brushes/` again. The output is the same every time. |
| `lint_painting_maths.py` | Flags calls to the system's maths functions in the painting code: they come from `src/core/util/Maths.h`, so every system paints the same pixels. |
| `screen_fit.py` | Opens every window and dialog (the UI test `ScreenFit.EveryWindowAndDialog`) on common screens, each with a 48 px taskbar, at every listed UI size, offscreen, and writes which sizes fit each screen and every fault inside a window: `tools/screen_fit.py build <output folder>`. About two minutes after a build of the UI tests. |
| `lint_ui_theme_tokens.py` | Flags raw sizes, spacings, radii, fonts and colours in the UI code: they come from `src/ui/Theme.h` or the shared components. Exceptions, each with its reason, are in `ui_theme_tokens_allowlist.txt`. |
| `lint_test_names.py` | Flags test names over 35 characters: a test's name is the one thing it checks, as a short claim. Run as the `test_names` test. |
| `windows-start-and-quit.ps1` | Starts `doodlebold.exe`, closes it, and fails if it crashes, hangs or quits with an unexpected code. |
| `sanitizer-suppressions/` | The leaks and races that belong to Qt, Mesa or the system, which the sanitizer presets pass on. |

## Adding a tool

- Start the file with what it does and how to run it, and add it to this page.
- Name it for what it acts on and what it does: `compare_brush_speed.py`, not `speed.py`.
- Don't write absolute paths or anything specific to one computer.
- A check that every change should pass is a CTest test with a label, not a script.

## Testing the Python tools

```bash
python3 -m unittest discover -s tools/tests
```

They build nothing and take a few seconds, and `test-before-commit` runs them too. One of them protects the brush pictures in
`resources/brushes/`, because only three of those pictures are painted by a brush-pixel case. If you did mean to change a picture,
redraw them, save new checksums and say so in your commit:

```bash
tools/generate_brush_pictures.py
python3 tools/tests/test_brush_pictures.py --write
```
