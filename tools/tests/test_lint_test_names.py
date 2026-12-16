import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import lint_test_names  # noqa: E402


class LintTestNames(unittest.TestCase):
    def test_a_name_at_the_limit_passes(self):
        name = "A" * lint_test_names.MOST_CHARACTERS
        self.assertEqual(lint_test_names.check(f"TEST(Suite, {name}) {{}}"), [])

    def test_a_longer_name_is_found_with_its_line(self):
        name = "A" * (lint_test_names.MOST_CHARACTERS + 1)
        found = lint_test_names.check(f"\nTEST_F(Suite, {name}) {{}}")
        self.assertEqual(len(found), 1)
        self.assertEqual(found[0][0], 2)

    def test_the_suites_length_does_not_count(self):
        suite = "S" * 60
        self.assertEqual(lint_test_names.check(f"TEST_P({suite}, Short) {{}}"), [])


if __name__ == "__main__":
    unittest.main()
