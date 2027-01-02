import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_runtime_syntax  # noqa: E402


class MissingHeader(unittest.TestCase):
    def test_both_compiler_wordings_are_understood(self):
        for line in ("a.cpp:1:10: fatal error: ppc_config.h: No such file or directory",
                     "a.cpp:1:10: fatal error: 'ppc_config.h' file not found"):
            found = check_runtime_syntax.MISSING.search(line)
            self.assertEqual(found.group(1) or found.group(2), "ppc_config.h")


if __name__ == "__main__":
    unittest.main()
