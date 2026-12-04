"""Tests tools/lint_painting_maths.py: the painting code is clean, and the check still catches what it is for.

python3 -m unittest discover -s tools/tests (the tool-scripts tests run it).
"""

import importlib.util
import subprocess
import sys
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parent.parent / "lint_painting_maths.py"
spec = importlib.util.spec_from_file_location("lint_painting_maths", SCRIPT)
lint = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lint)


class LintPaintingMaths(unittest.TestCase):
    def test_the_painting_code_is_clean(self):
        run = subprocess.run([sys.executable, "-I", str(SCRIPT)], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def flags(self, line):
        return [name for _, name in lint.check(line)]

    def test_the_systems_functions_are_flagged(self):
        self.assertEqual(self.flags("const double a = std::pow(x, 2.0);"), ["std::pow"])
        self.assertEqual(self.flags("std::ranges::transform(in, out, std::expf);"), ["std::expf"])
        self.assertEqual(self.flags("return ::hypot(x, y);"), ["::hypot"])
        self.assertEqual(self.flags("return 1.0f - powf(x, y) * sin(z);"), ["powf", "sin"])
        self.assertEqual(self.flags("const double a = std::log(x);"), ["std::log"])
        self.assertEqual(self.flags("const double a = qSin(x);"), ["qSin"])

    def test_the_rest_passes(self):
        self.assertEqual(self.flags("return maths::pow(x, y) + maths::log1p(z);"), [])
        self.assertEqual(self.flags("return std::sqrt(x) + std::remainder(y, z) + std::floor(w);"), [])
        self.assertEqual(self.flags("const float cover = 1.0f;  // 1 - exp(-density)"), [])
        self.assertEqual(self.flags("if (Log* opened = log())"), [])
        self.assertEqual(self.flags("const float s = laneExp(x) + stamp.cos(y);"), [])


if __name__ == "__main__":
    unittest.main()
