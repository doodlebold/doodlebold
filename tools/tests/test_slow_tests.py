import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import slow_tests  # noqa: E402

RUN = """[       OK ] Paint.Quick (12 ms)
[       OK ] Paint.AtTheLimit (5000 ms)
[       OK ] Paint.Slow (5001 ms)
[       OK ] Sizes/Paint.Known/2 (9000 ms)
"""


class SlowTests(unittest.TestCase):
    def test_names_those_over_the_limit(self):
        self.assertEqual(slow_tests.unexplained(RUN, {"Sizes/Paint.Known/2"}), ["Paint.Slow took 5.0 s"])

    def test_the_longest_of_two_runs_counts(self):
        self.assertEqual(slow_tests.times_in(RUN + "[       OK ] Paint.Quick (7000 ms)\n[       OK ] Paint.Quick (3 ms)")["Paint.Quick"], 7.0)

    def test_a_name_without_a_reason_is_an_error(self):
        with self.assertRaises(ValueError):
            slow_tests.allowed_in("Paint.Slow\n")

    def test_every_listed_test_exists(self):
        sources = "".join(path.read_text(encoding="utf-8") for path in (slow_tests.ROOT / "tests").rglob("*.cpp"))
        for name in slow_tests.allowed_in(slow_tests.ALLOWED.read_text()):
            self.assertRegex(sources, rf"TEST(_F)?\({name.replace('.', ', ')}\)")


if __name__ == "__main__":
    unittest.main()
