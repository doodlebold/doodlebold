import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from contextlib import redirect_stdout
from io import StringIO
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import check  # noqa: E402

PRESETS = {"version": 6,
           "configurePresets": [{"name": "base", "hidden": True, "binaryDir": "${sourceDir}/build-${presetName}"},
                                {"name": "develop", "inherits": "base", "generator": "Ninja"}],
           "testPresets": [{"name": "every", "configurePreset": "develop", "output": {"quiet": True}}]}
# Says it ran, then does what tests/fixtures/does.sh says.
PROGRAM = '#!/bin/sh\necho "$1" >> "{root}/ran"\n. "{root}/tests/fixtures/does.sh"\n'
MACHINE = {"packages": "qt 6.10", "cores": [0, 1]}


@unittest.skipUnless(sys.platform == "linux", "check.py is for Linux")
class Project(unittest.TestCase):
    """A small project with one program and two tests, built by hand and run by the real ctest."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name) / "project"
        self.record = Path(folder.name) / "record"
        self.build = self.root / "build-develop"
        self.program = self.build / "tests/program"
        self.arguments = ["one", "two"]
        self.settings = {"ENVIRONMENT": "SHARD=0"}
        self.write("CMakePresets.json", json.dumps(PRESETS))
        self.write("tests/fixtures/does.sh", "exit 0")
        self.write("tools/sanitizer-suppressions/tsan.supp", "race:Qt")
        self.write("build-develop/tests/test-plugins/one/plugin.so", "plugin")
        self.write("build-develop/tests/screens/laptop.json", "{}")
        self.write("build-develop/src/doodlebold-plugin-host", "helper")
        self.write("build-develop/tests/program", PROGRAM.format(root=self.root))
        self.program.chmod(0o755)
        for command in (["init", "-q"], ["add", "tests/fixtures"], ["commit", "-q", "-m", "first"]):
            subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *command], cwd=self.root, check=True)
        machine = mock.patch.object(check, "machine", lambda: MACHINE)
        machine.start()
        self.addCleanup(machine.stop)

    def write(self, path: str, text: str) -> None:
        file = self.root / path
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(text)

    def does(self, script: str) -> None:
        self.write("tests/fixtures/does.sh", script)

    def run_check(self, everything: bool = False) -> int:
        """Runs the check and gives how many tests ran; its exit status and what it said are kept."""
        settings = " ".join(f'{name} "{value}"' for name, value in self.settings.items())
        self.write("build-develop/CTestTestfile.cmake", "".join(
            f'add_test({name} "{self.program}" "{name}")\nset_tests_properties({name} PROPERTIES {settings})\n' for name in self.arguments))
        ran = self.root / "ran"
        ran.unlink(missing_ok=True)
        with redirect_stdout(StringIO()) as said:
            self.outcome = check.check_preset(self.root, "every", self.record, everything)
        self.status = self.outcome.status
        self.said = said.getvalue()
        return len(ran.read_text().splitlines()) if ran.exists() else 0

    def assert_runs_after(self, change) -> None:
        """What passed is left out until the change is made, and then runs again."""
        self.assertEqual(self.run_check(), 2)
        self.assertEqual(self.run_check(), 0)
        change()
        self.assertEqual(self.run_check(), 2)


class RunsAgain(Project):
    """Everything that can change a result, one at a time."""

    def test_after_the_program_changes(self):
        self.assert_runs_after(lambda: self.program.write_text(self.program.read_text() + "#"))

    def test_after_a_fixture_changes(self):
        self.assert_runs_after(lambda: self.does("exit 0 # another"))

    def test_after_a_fixture_is_added(self):
        self.assert_runs_after(lambda: self.write("tests/fixtures/deep/new.png", ""))

    def test_after_a_fixture_is_removed(self):
        self.write("tests/fixtures/extra.png", "")
        self.assert_runs_after(lambda: (self.root / "tests/fixtures/extra.png").unlink())

    def test_after_a_plugin_changes(self):
        self.assert_runs_after(lambda: self.write("build-develop/tests/test-plugins/one/plugin.so", "other"))

    def test_after_the_helper_program_changes(self):
        self.assert_runs_after(lambda: self.write("build-develop/src/doodlebold-plugin-host", "other"))

    def test_after_the_helper_program_goes(self):
        self.assert_runs_after(lambda: (self.build / "src/doodlebold-plugin-host").unlink())

    def test_after_a_screen_changes(self):
        self.assert_runs_after(lambda: self.write("build-develop/tests/screens/laptop.json", "[]"))

    def test_after_a_setting_changes(self):
        self.assert_runs_after(lambda: self.settings.update(ENVIRONMENT="SHARD=1"))

    def test_after_a_time_limit_changes(self):
        self.assert_runs_after(lambda: self.settings.update(TIMEOUT="77"))

    def test_after_a_command_changes(self):
        self.assert_runs_after(lambda: self.arguments.__setitem__(1, "three"))

    def test_after_the_presets_change(self):
        changed = PRESETS | {"testPresets": [PRESETS["testPresets"][0] | {"environment": {"TSAN_OPTIONS": "x"}}]}
        self.assert_runs_after(lambda: self.write("CMakePresets.json", json.dumps(changed)))

    def test_after_the_suppressions_change(self):
        self.assert_runs_after(lambda: self.write("tools/sanitizer-suppressions/tsan.supp", ""))

    def test_after_a_library_changes(self):
        library = self.root / "libmaths.so"
        library.write_text("one")
        with mock.patch.object(check, "libraries_of", lambda program: [library]):
            self.assert_runs_after(lambda: library.write_text("two"))

    def test_after_the_language_changes(self):
        with mock.patch.dict(os.environ, {"LANG": "C.UTF-8"}):
            self.assert_runs_after(lambda: os.environ.update(LANG="de_DE.UTF-8"))

    def test_after_the_system_changes(self):
        for changed in ({"packages": "qt 6.11"}, {"cores": [0]}, {"graphics": ["card0"]}):
            with self.subTest(changed), mock.patch.dict(MACHINE):
                self.assert_runs_after(lambda: MACHINE.update(changed))
                for file in self.record.iterdir():
                    file.unlink()

    def test_after_this_tool_changes(self):
        copy = self.root / "check.py"
        copy.write_text("")
        with mock.patch.object(check, "__file__", str(copy)):
            self.assert_runs_after(lambda: copy.write_text("#"))

    def test_with_a_test_added(self):
        self.run_check()
        self.arguments.append("three")
        self.assertEqual(self.run_check(), 3)

    def test_in_another_preset(self):
        both = PRESETS["testPresets"] + [PRESETS["testPresets"][0] | {"name": "other"}]
        self.write("CMakePresets.json", json.dumps(PRESETS | {"testPresets": both}))
        self.run_check()
        with redirect_stdout(StringIO()) as said:
            check.check_preset(self.root, "other", self.record, False)
        self.assertIn("running program, 2 tests", said.getvalue())

    def test_when_asked_for_everything(self):
        self.run_check()
        self.assertEqual(self.run_check(everything=True), 2)

    def test_when_the_system_is_unknown(self):
        with mock.patch.object(check, "machine", side_effect=OSError("no package list")):
            self.assertEqual(self.run_check(), 2)
            self.assertEqual(self.run_check(), 2)
        self.assertFalse(self.record.exists())

    def test_when_a_library_is_missing(self):
        with mock.patch.object(check, "libraries_of", side_effect=OSError("not found")):
            self.assertEqual(self.run_check(), 2)
            self.assertEqual(self.run_check(), 2)

    def test_a_check_with_no_program_of_ours(self):
        self.program = Path("/usr/bin/true")
        with redirect_stdout(StringIO()):
            self.run_check()
            self.run_check()
        self.assertIn("running the checks of the sources, 2 tests", self.said)


class RecordsOnlyFullPasses(Project):
    def assert_not_recorded(self, status_is_zero: bool = False) -> None:
        self.run_check()
        self.assertEqual(self.status == 0, status_is_zero)
        self.assertIn("isn't recorded as passed", self.said)
        self.assertFalse(list(self.record.glob("*")) if self.record.exists() else [])
        self.assertEqual(self.run_check(), 2)

    def test_not_a_failure(self):
        self.does("exit 1")
        self.assert_not_recorded()

    def test_not_one_failure_among_passes(self):
        self.does('[ "$1" = one ]')
        self.assert_not_recorded()

    def test_not_a_crash(self):
        self.does("kill -SEGV $$")
        self.assert_not_recorded()

    def test_not_a_test_out_of_time(self):
        self.settings["TIMEOUT"] = "0.1"
        self.does("sleep 2")
        self.assert_not_recorded()

    def test_not_a_run_that_was_stopped(self):
        with mock.patch.object(check, "run_tests", lambda *_: (0, {"one": check.Result("", [])})):
            self.run_check()
        self.assertIn("two didn't run", self.said)
        self.assertEqual(self.run_check(), 2)

    def test_not_an_unexpected_skip(self):
        self.does('echo "[  SKIPPED ] Sound.PlaysAClip (0 ms)"')
        self.assert_not_recorded(status_is_zero=True)
        self.assertIn("skipped Sound.PlaysAClip", self.said)

    def test_a_skip_by_design_is_a_pass(self):
        self.does('echo "[  SKIPPED ] CanvasPicture.StrokeShowsOnGl (0 ms)"')
        self.assertEqual(self.run_check(), 2)
        self.assertEqual(self.run_check(), 0)

    # As with the unit tests, which ctest runs one by one: it tells by their output that they skipped, and calls them not run.
    def test_a_skip_by_design_ctest_calls_not_run(self):
        self.settings["SKIP_REGULAR_EXPRESSION"] = "SKIPPED"
        self.does('echo "[  SKIPPED ] FrameStoreTest.SaveOverOtherCaseKeepsUndo (0 ms)"')
        self.assertEqual((self.run_check(), self.run_check()), (2, 0))

    def test_not_another_that_ctest_calls_not_run(self):
        self.settings["SKIP_REGULAR_EXPRESSION"] = "SKIPPED"
        self.does('echo "[  SKIPPED ] Sound.PlaysAClip (0 ms)"')
        self.assert_not_recorded(status_is_zero=True)

    # The list is closed: a skip that isn't on it is looked into, not added.
    def test_the_listed_skips_and_no_others(self):
        by_name = ["CrashReport.CrashingChild", "FrameStoreTest.SaveOverOtherCaseKeepsUndo", "PanelShots.PencilAndMarkerControls",
                   "ScreenFit.EveryWindowAndDialog"]
        patterns = [name.replace(".", r"\.") for name in by_name] + [r"SmallDisplay\.\w+", r"\w+\.\w+OnGl"]
        self.assertEqual(sorted(check.SKIPPED_BY_DESIGN), sorted(patterns))
        self.assertTrue(all(check.SKIPPED_BY_DESIGN.values()))
        for name in by_name:
            with self.subTest(name):
                self.does(f'echo "[  SKIPPED ] {name} (0 ms)"')
                self.assertEqual((self.run_check(), self.run_check()), (2, 0))
                self.does(f'echo "[  SKIPPED ] {name}Too (0 ms)"')
                self.assertEqual((self.run_check(), self.run_check()), (2, 2))

    def test_an_unexpected_skip_beside_one_by_design(self):
        self.does('echo "[  SKIPPED ] A.ShowsOnGl (0 ms)"; echo "[  SKIPPED ] Sound.PlaysAClip (0 ms)"')
        self.assert_not_recorded(status_is_zero=True)

    def test_a_skip_in_a_long_output_is_seen(self):
        self.does('head -c 3000000 /dev/zero | tr "\\0" "x"; echo; echo "[  SKIPPED ] Sound.PlaysAClip (0 ms)"')
        self.assert_not_recorded(status_is_zero=True)

    def test_not_what_changed_while_it_ran(self):
        self.does(f'echo changed >> "{self.root}/tests/fixtures/picture.png"')
        self.run_check()
        self.assertIn("it changed while its tests ran", self.said)
        self.assertFalse(self.record.exists())


class TheOnesThatNeedOpenGl(Project):
    """They skip offscreen, which is no failure: the check says whether they ran where there is OpenGL."""

    def made(self, passed: bool = True, skipped: tuple[str, ...] = ()) -> check.Outcome:
        return check.Outcome(0 if passed else 8, set(skipped), passed)

    def coverage(self, **outcomes) -> str:
        return check.opengl_coverage({name.replace("_", "-"): outcome for name, outcome in outcomes.items()})

    def test_not_run_is_said(self):
        self.assertIn("NOT RUN: 1 tests", self.coverage(main=self.made(skipped=("A.ShowsOnGl", "SmallDisplay.Fits"))))

    def test_a_failure_is_said(self):
        self.assertIn("NOT PASSED", self.coverage(main=self.made(skipped=("A.ShowsOnGl",)), linux_ui_gl=self.made(passed=False)))

    def test_covered_only_by_a_pass(self):
        self.assertIn("passed in linux-ui-gl", self.coverage(main=self.made(skipped=("A.ShowsOnGl",)), linux_ui_gl=self.made()))

    def test_nothing_to_say_of_other_skips(self):
        self.assertEqual(self.coverage(main=self.made(skipped=("SmallDisplay.Fits",))), "")

    def test_a_recorded_pass_still_tells_what_skipped(self):
        self.does('echo "[  SKIPPED ] A.ShowsOnGl (0 ms)"')
        for _ in range(2):
            self.run_check()
            self.assertEqual(self.outcome, check.Outcome(0, {"A.ShowsOnGl"}, True))

    def test_an_unrecorded_run_is_no_pass(self):
        self.does('echo "[  SKIPPED ] Sound.PlaysAClip (0 ms)"')
        self.run_check()
        self.assertFalse(self.outcome.all_passed)

    def test_only_a_names_ending_counts(self):
        self.does('echo "[  SKIPPED ] A.ShowsOnGlNow (0 ms)"')
        self.run_check()
        self.assertIn("isn't recorded as passed", self.said)


class TheRecord(Project):
    def spoil(self, text: str) -> None:
        for file in self.record.iterdir():
            file.write_text(text)

    def test_one_that_cannot_be_read_counts_as_none(self):
        self.run_check()
        for text in ("", "{", "[]", "null", '{"key": "another", "commit": "a", "when": "b", "skipped": []}', "{}"):
            with self.subTest(text):
                self.spoil(text)
                self.assertEqual(self.run_check(), 2)

    def test_two_sessions_at_once(self):
        """One writes the same pass over and over while another reads it: it's there whole, or not at all."""
        check.write_pass(self.record, "k", "program", 2, "abc", [])
        stop = threading.Event()

        def keep_writing():
            while not stop.is_set():
                check.write_pass(self.record, "k", "program", 2, "abc", [])

        writers = [threading.Thread(target=keep_writing) for _ in range(2)]
        for writer in writers:
            writer.start()
        try:
            self.assertNotIn(None, [check.recorded_pass(self.record, "k") for _ in range(2000)])
        finally:
            stop.set()
            for writer in writers:
                writer.join()
        self.assertEqual([file.name for file in self.record.iterdir()], ["k.json"])

    def test_names_the_commit_it_passed_at(self):
        self.run_check()
        self.run_check()
        head = check.commit_of(self.root).split()[0]
        self.assertIn(f"SKIPPED program, 2 tests: the same program passed at {head} with uncommitted changes", self.said)


class TheTestsSurroundings(Project):
    def test_no_slow_note_under_a_sanitizer(self):
        self.does('echo "[       OK ] Paint.Slow (9000 ms)"')
        with mock.patch.object(check, "configure_preset_of", lambda *_: "linux-thread-sanitizer"), \
                mock.patch.object(check, "build_folder", lambda *_: self.build):
            self.run_check()
        self.assertNotIn("Paint.Slow", self.said)

    def test_a_slow_one_is_named_and_still_a_pass(self):
        self.does('echo "[       OK ] Paint.Slow (9000 ms)"')
        self.assertEqual(self.run_check(), 2)
        self.assertIn("note: Paint.Slow took 9.0 s", self.said)
        self.assertEqual(self.run_check(), 0)

    def test_nothing_of_the_desktop_reaches_them(self):
        self.does(f'env > "{self.root}/seen"')
        outside = {"DISPLAY": ":0", "WAYLAND_DISPLAY": "w", "GTEST_FILTER": "A.*", "CI": "1", "DOODLEBOLD_THEME": "x", "LC_TIME": "C"}
        with mock.patch.dict(os.environ, outside):
            self.run_check()
        seen = dict(line.split("=", 1) for line in (self.root / "seen").read_text().splitlines() if "=" in line)
        self.assertEqual({name: seen.get(name) for name in outside}, dict.fromkeys(outside) | {"LC_TIME": "C"})
        self.assertEqual((seen["QT_QPA_PLATFORM"], seen["SHARD"]), ("offscreen", "0"))

    # With one set, a test on the list of skips would run, or make its pictures: they never reach the tests.
    def test_what_runs_a_listed_skip_is_dropped(self):
        self.does(f'env > "{self.root}/seen"')
        variables = ["DOODLEBOLD_CRASH_REPORT_CHILD", "DOODLEBOLD_PANEL_SHOTS", "DOODLEBOLD_SCREEN_FIT"]
        self.assertEqual(self.run_check(), 2)
        with mock.patch.dict(os.environ, dict.fromkeys(variables, "x")):
            self.assertEqual(self.run_check(), 0)
            self.assertEqual(self.run_check(everything=True), 2)
        seen = (self.root / "seen").read_text()
        self.assertEqual([name for name in variables if name in seen], [])

    def test_homes_start_empty(self):
        home = self.build / "tests/home"
        self.settings["ENVIRONMENT"] = f"HOME={home}"
        self.write("build-develop/tests/home/config/settings.ini", "old")
        self.does('ls -A "$HOME" > "$HOME/../seen"')
        self.run_check()
        self.assertEqual((self.build / "tests/seen").read_text(), "")

    def test_a_home_outside_the_build_is_kept(self):
        self.write("home/painting.doodle", "mine")
        self.settings["ENVIRONMENT"] = f"HOME={self.root}/home"
        self.run_check()
        self.assertTrue((self.root / "home/painting.doodle").exists())


@unittest.skipUnless(sys.platform == "linux", "check.py is for Linux")
class ThisMachine(unittest.TestCase):
    def test_reads_the_same_twice(self):
        try:
            first = check.machine()
        except (OSError, StopIteration, subprocess.CalledProcessError) as why:
            self.skipTest(f"this system can't be told apart: {why}")
        self.assertEqual(first, check.machine())

    def test_finds_a_programs_libraries(self):
        names = [library.name for library in check.libraries_of(Path(sys.executable).resolve())]
        self.assertTrue(any(name.startswith("libc.so") for name in names), names)


if __name__ == "__main__":
    unittest.main()
