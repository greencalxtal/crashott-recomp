"""tools/check_language.py: refuses Spanish/Portuguese lines, checks C/C++/Java comments only, skips allowlists.

No game and no git are needed for these tests (the git modes are exercised by the pre-commit hook and CI).

    python3 tools/tests/test_check_language.py
"""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import check_language as cl  # noqa: E402


class ProblemTest(unittest.TestCase):
    def test_inverted_marks_are_refused(self):
        self.assertIsNotNone(cl.problem("Quit? ¿Seguro?"))
        self.assertIsNotNone(cl.problem("¡Cuidado!"))

    def test_two_distinct_function_words_are_refused(self):
        self.assertIsNotNone(cl.problem("This is a test para la prueba"))
        self.assertIsNotNone(cl.problem("Não foi possível copiar"))

    def test_one_function_word_or_repeats_pass(self):
        self.assertIsNone(cl.problem("Copy the file to de folder"))
        self.assertIsNone(cl.problem("la la la la"))
        self.assertIsNone(cl.problem("Press any key to continue"))

    def test_english_and_code_pass(self):
        self.assertIsNone(cl.problem("// TODO: handle the case where the pad is not connected"))
        self.assertIsNone(cl.problem("int com = 0; char *no = nullptr; struct del_entry *el;"))
        self.assertIsNone(cl.problem("Done in 2 seconds, see DOS box settings"))

    def test_allowed_terms_are_removed_before_checking(self):
        # The names alone never make a line refused (they are also not function words)
        self.assertIsNone(cl.problem("Author: João; the Área example path"))
        # Names do not hide function words that are really there: "de" and "la" still count
        self.assertIsNotNone(cl.problem("João de la Área"))


class CommentScannerTest(unittest.TestCase):
    def test_line_and_block_comments_keep_their_line_numbers(self):
        src = "int a = 1; // ¿hola?\n/* para la\n   de */ int b;\n"
        self.assertEqual(
            cl.c_comment_lines(src),
            [(1, " ¿hola?"), (2, " para la"), (3, "   de ")],
        )

    def test_string_and_char_literals_are_not_comments(self):
        src = 'const char *s = "¿no? para la";\nchar q = \'"\'; // fine\n'
        self.assertEqual(cl.c_comment_lines(src), [(2, " fine")])

    def test_raw_string_is_skipped(self):
        src = 'const char *s = R"x(\n// para la\n)x";\n// done\n'
        self.assertEqual(cl.c_comment_lines(src), [(4, " done")])

    def test_cpp_ui_strings_pass_but_comments_do_not(self):
        src = (
            'T({ "Not found.", "¡No encontrado! para la prueba" });\n'
            '// ¡Esto es un comentario!\n'
        )
        hits = cl.file_hits("launcher/example.inc", src)
        self.assertEqual([h.line for h in hits], [2])

    def test_python_is_checked_in_full(self):
        hits = cl.file_hits("tools/example.py", 'msg = "para la prueba"\n')
        self.assertEqual(len(hits), 1)


class PathTest(unittest.TestCase):
    def test_skipped_prefixes_and_allowed_files_produce_no_hits(self):
        text = "¿Hola? para la prueba\n"
        self.assertEqual(cl.file_hits("languages/es.txt", text), [])
        self.assertEqual(cl.file_hits("thirdparty/lib/readme.md", text), [])
        for path in cl.ALLOWED_FILES:
            self.assertEqual(cl.file_hits(path, text), [], path)

    def test_ordinary_docs_are_checked(self):
        hits = cl.file_hits("docs/example.md", "Esto es para la guía.\n")
        self.assertEqual(len(hits), 1)

    def test_binary_detection(self):
        self.assertTrue(cl.is_binary(b"\x89PNG\0\0"))
        self.assertFalse(cl.is_binary("¿texto?".encode("utf-8")))


if __name__ == "__main__":
    unittest.main()
