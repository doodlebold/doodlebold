"""Tests tools/lint_ui_theme_tokens.py: the UI code is clean, and the check still catches what it is for.

python3 -m unittest discover -s tools/tests (the tool-scripts tests run it).
"""

import contextlib
import importlib.util
import io
import ntpath
import os
import subprocess
import sys
import unittest
from unittest import mock

TOOLS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(TOOLS, "lint_ui_theme_tokens.py")
spec = importlib.util.spec_from_file_location("lint_ui_theme_tokens", SCRIPT)
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


class CheckUiTokens(unittest.TestCase):
    def test_the_ui_code_is_clean(self):
        run = subprocess.run([sys.executable, "-I", SCRIPT], capture_output=True, text=True)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_windows_paths_meet_the_allowlist(self):
        # Windows walks the tree with `\`; the allowlist names files with `/`. Every allowed file and line must still match.
        relpath = os.path.relpath

        def windows_relpath(path, start):
            return ntpath.normpath(relpath(path, start))

        out = io.StringIO()
        with mock.patch.object(check.os.path, "relpath", windows_relpath), contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(io.StringIO()):
            result = check.main()
        self.assertEqual(result, 0, out.getvalue())
        self.assertEqual(check.repo_path("src\\ui\\CanvasView.cpp"), "src/ui/CanvasView.cpp")

    def flags(self, line):
        return [what for _, what in check.check_cpp("x.cpp", line)]

    def test_raw_values_are_flagged(self):
        self.assertTrue(self.flags("layout->setContentsMargins(12, 8, 12, 8);"))
        self.assertTrue(self.flags("row->setSpacing(6);"))
        self.assertTrue(self.flags("b->setFixedSize(24, 24);"))
        self.assertTrue(self.flags("p.drawRoundedRect(r, 10, 10);"))
        self.assertTrue(self.flags("p.setPen(QPen(ink, 2));"))
        self.assertTrue(self.flags("const QColor c(0x25, 0x63, 0xeb); QColor d = QColor(37, 99, 235);"))
        self.assertTrue(self.flags('label->setStyleSheet(QStringLiteral("color: #9b9ba5;"));'))
        self.assertTrue(self.flags("f.setBold(true);"))
        self.assertTrue(self.flags("constexpr int kButtonSize = 18;"))

    def test_tokens_and_marked_metrics_pass(self):
        self.assertFalse(self.flags("layout->setContentsMargins(0, 0, 0, 0);"))
        self.assertFalse(self.flags("row->setSpacing(Theme::kSpace2);"))
        self.assertFalse(self.flags("b->setFixedSize(Theme::compact::kControlMd, Theme::compact::kControlMd);"))
        self.assertFalse(self.flags("p.drawRoundedRect(r, height() / 2.0, height() / 2.0);"))
        self.assertFalse(self.flags("constexpr Theme::Px kRowHeight{44};  // component metric: a layer row"))
        self.assertFalse(self.flags("constexpr int kMaxRows = 3;"), "not a visual constant")

    def test_component_metrics_follow_the_ui_size(self):
        # A length marked as a component metric is a Theme::Px, named, so it is read at the UI size.
        self.assertTrue(self.flags("constexpr int kRowHeight = 44;  // component metric: a layer row"))
        self.assertTrue(self.flags("row->setFixedHeight(44);  // component metric: a layer row"))
        self.assertFalse(self.flags("row->setFixedHeight(kRowHeight);  // component metric: a layer row"))
        self.assertFalse(self.flags("constexpr int kRowAlpha = 120;  // component metric: a row's fill"), "not a length")

    def test_the_ui_size_is_not_worked_around(self):
        self.assertTrue(self.flags("const int h = kRowHeight.design;"), "the design value, not the one at the UI size")
        self.assertTrue(self.flags("const int kGap = Theme::kSpace2;"), "made before the UI size is set")
        self.assertTrue(self.flags("    static const int gap = Theme::kSpace2;"), "made once, at the first call")
        self.assertFalse(self.flags("    const int gap = Theme::kSpace2;"), "read at each call")
        self.assertTrue(self.flags("const int w = Theme::scaled(12);"))
        self.assertFalse(self.flags("const int w = Theme::scaled(kRowHeight);"))

    def test_the_style_sheet_takes_placeholders(self):
        self.assertTrue(check.check_qss("x.qss", "QMenu { padding: 4px; }"))
        self.assertTrue(check.check_qss("x.qss", "QLabel { color: #0b0c0e; }"))
        self.assertFalse(check.check_qss("x.qss", "QMenu { padding: @space1; color: @Text~200; }"))
        self.assertFalse(check.check_qss("x.qss", "QScrollBar { width: 14px; } /* component metric: its width */"))


if __name__ == "__main__":
    unittest.main()
