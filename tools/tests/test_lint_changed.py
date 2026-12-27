import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

import lint_changed  # noqa: E402

DIFF = """diff --git a/src/A.cpp b/src/A.cpp
--- a/src/A.cpp
+++ b/src/A.cpp
@@ -3 +3 @@ void f() {
-    int a;
+    int b;
@@ -10,0 +11,3 @@
+one
+two
+three
@@ -20,2 +23,0 @@
-gone
-gone
diff --git a/src/Gone.cpp b/src/Gone.cpp
--- a/src/Gone.cpp
+++ /dev/null
@@ -1,2 +0,0 @@
-gone
-gone
diff --git a/tests/CMakeLists.txt b/tests/CMakeLists.txt
--- a/tests/CMakeLists.txt
+++ b/tests/CMakeLists.txt
@@ -1 +1 @@
-a
+b
"""


class LintChanged(unittest.TestCase):
    def test_takes_the_lines_added_or_changed(self):
        self.assertEqual(lint_changed.changed_lines(DIFF), {"src/A.cpp": [[3, 3], [11, 13]]})

    def test_a_header_is_read_through_its_own_source(self):
        sources = {"src/A.cpp": '#include "core/B.h"', "src/core/B.cpp": '#include "core/B.h"'}
        self.assertEqual(lint_changed.includer_of("src/core/B.h", sources), "src/core/B.cpp")

    def test_or_through_another_that_includes_it(self):
        sources = {"src/A.cpp": '#include "core/AB.h"', "src/C.cpp": '#include "B.h"'}
        self.assertEqual(lint_changed.includer_of("src/core/B.h", sources), "src/C.cpp")
        self.assertIsNone(lint_changed.includer_of("src/core/D.h", sources))


if __name__ == "__main__":
    unittest.main()
