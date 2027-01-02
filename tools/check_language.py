#!/usr/bin/env python3
"""Refuses Spanish or Portuguese text in git: code, comments, docs, configs and commit-bound files are English.

A line is refused when it has an inverted mark (¿ or ¡) or at least two different Spanish/Portuguese function
words (de, la, para, não, ...). The word list avoids English words and code tokens (no "con", "no", "es", "el",
"del", "com", "dos", "todo", "al"), so English text and identifiers are not refused.

C, C++ and Java sources are checked in their comments only, so UI translation strings (the game's menus and
the installer's labels in string tables) pass. Python and everything else is checked in full.

    python tools/check_language.py                  the staged files (the pre-commit hook in .githooks/)
    python tools/check_language.py --all            every tracked file (CI)

Not checked: languages/ and thirdparty/ (translations and third-party code), binary files, and the files in
ALLOWED_FILES (this checker and its test, which must hold the word lists). ALLOWED_TERMS are names that may
appear in English text (proper names, example paths); they are removed from a line before it is checked.

Exit code 0 = clean, 1 = something refused (listed with the line).
"""

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Folders whose text is not ours to write in English
SKIPPED_PREFIXES = ("languages/", "thirdparty/")

# Files allowed to contain Spanish/Portuguese on purpose, with the reason
ALLOWED_FILES = {
    "tools/check_language.py": "this checker: it holds the word lists",
    "tools/tests/test_check_language.py": "the checker's test: it holds the sample sentences",
}

# Names that may appear in English text; removed from a line before checking
ALLOWED_TERMS = (
    "João",  # proper name
    "Área",  # example path segment
)

# Sources where only the comments are checked (string literals are UI text and may be translated).
# .inc is C++ here: the launcher's files are #included into launcher.cpp.
C_FAMILY_EXTENSIONS = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inc", ".java", ".mm", ".m"}

# Spanish and Portuguese function words; each is distinctive enough to be absent from English prose and code
FUNCTION_WORDS = frozenset({
    # Spanish
    "de", "la", "las", "los", "una", "unos", "unas", "que", "por", "para", "pero", "porque", "cuando", "donde",
    "también", "está", "están", "este", "esta", "estos", "estas", "esto", "puede", "pueden", "tiene", "tienen",
    "hay", "como", "aunque", "sino", "entre", "desde", "hasta", "sobre", "según", "además", "ahora", "muy", "pues",
    # Portuguese
    "não", "você", "são", "uma", "isso", "então", "pelo", "pela", "ainda", "aqui", "muito", "mais", "foi", "pode",
    "nós",
})

WORD_RE = re.compile(r"[^\W\d_]+")
MIN_WORDS = 2


class Hit:
    def __init__(self, path, line, reason, snippet):
        self.path, self.line, self.reason, self.snippet = path, line, reason, snippet

    def __str__(self):
        return f"{self.path}:{self.line}: {self.reason}: {self.snippet[:140]}"


def problem(text):
    """Return the reason a single line is refused, or None."""
    for term in ALLOWED_TERMS:
        text = text.replace(term, "")
    if "¿" in text or "¡" in text:
        return "inverted punctuation (¿ or ¡)"
    words = sorted({w.lower() for w in WORD_RE.findall(text)} & FUNCTION_WORDS)
    if len(words) >= MIN_WORDS:
        return "Spanish/Portuguese words: " + ", ".join(words)
    return None


def c_comment_lines(src):
    """Yield (line number, comment text) for each line of a C/C++/Java source, skipping string and char literals."""
    out = []
    i, n, line = 0, len(src), 1
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            i += 1
        elif src.startswith("//", i):
            end = src.find("\n", i)
            end = n if end < 0 else end
            out.append((line, src[i + 2:end]))
            i = end
        elif src.startswith("/*", i):
            close = src.find("*/", i + 2)
            stop = n if close < 0 else close
            body = src[i + 2:stop]
            for k, part in enumerate(body.split("\n")):
                out.append((line + k, part))
            line += body.count("\n")
            i = n if close < 0 else close + 2
        elif c == '"' and i > 0 and src[i - 1] == "R":
            # Raw string literal R"delim( ... )delim"
            paren = src.find("(", i)
            if paren < 0:
                i += 1
                continue
            end_marker = ")" + src[i + 1:paren] + '"'
            close = src.find(end_marker, paren)
            stop = n if close < 0 else close
            line += src[i:stop].count("\n")
            i = n if close < 0 else close + len(end_marker)
        elif c in "\"'":
            j = i + 1
            while j < n and src[j] != c and src[j] != "\n":
                if src[j] == "\\" and j + 1 < n and src[j + 1] == "\n":
                    line += 1
                    j += 2
                else:
                    j += 2 if src[j] == "\\" else 1
            i = j + 1 if j < n and src[j] == c else j
        else:
            i += 1
    return out


def file_hits(path, text):
    """Refused lines of one file (path relative to the repository root, text decoded)."""
    if path in ALLOWED_FILES or path.startswith(SKIPPED_PREFIXES):
        return []
    if Path(path).suffix.lower() in C_FAMILY_EXTENSIONS:
        lines = c_comment_lines(text)
    else:
        lines = enumerate(text.split("\n"), 1)
    hits = []
    for number, content in lines:
        reason = problem(content)
        if reason:
            hits.append(Hit(path, number, reason, content.strip()))
    return hits


def is_binary(data):
    return b"\0" in data[:8192]


def git(*args):
    return subprocess.run(["git", *args], cwd=ROOT, check=True, capture_output=True).stdout


def tracked_paths():
    return [p for p in git("ls-files", "-z").decode("utf-8").split("\0") if p]


def staged_paths():
    return [p for p in git("diff", "--cached", "--name-only", "-z", "--diff-filter=ACMR").decode("utf-8").split("\0") if p]


def read_working(path):
    full = ROOT / path
    return full.read_bytes() if full.is_file() else None


def read_staged(path):
    return git("show", f":{path}")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--all", action="store_true", help="check every tracked file (default: the staged files)")
    args = parser.parse_args()

    if args.all:
        paths, read = tracked_paths(), read_working
    else:
        paths, read = staged_paths(), read_staged

    hits = []
    for path in paths:
        if path in ALLOWED_FILES or path.startswith(SKIPPED_PREFIXES):
            continue
        data = read(path)
        if data is None or is_binary(data):
            continue
        hits.extend(file_hits(path, data.decode("utf-8", errors="replace")))

    for hit in hits:
        print(hit)
    if hits:
        files = len({h.path for h in hits})
        print(f"check_language: {len(hits)} line(s) in {files} file(s) are not English", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
