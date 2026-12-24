#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""check_c99_string.py -- every caller of memchr, strchr, strpbrk, strrchr or
strstr includes src/stdlib/tk_c99_string.h (story 127.716).

Recent glibc defines those five as _Generic macros, and clang -std=c99
-Wpedantic -Werror rejects each expansion.  tk_c99_string.h removes the macros
(127.439).  macOS and older glibc have no such macros, so a file that forgets
the header compiles there and fails only on the Linux CI runners.  This check
reads the sources, so it gives the same answer on every host.

A file passes if it includes the header itself or through a chain of quoted
includes.  Comments and string literals are ignored, and so is a call that
suppresses the macro in place, `(strchr)(s, c)`.

  check_c99_string.py             check the tracked C sources
  check_c99_string.py --selftest  check the checker
"""
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HEADER = "tk_c99_string.h"
NAMES = ("memchr", "strchr", "strpbrk", "strrchr", "strstr")
CALL = re.compile(r"(?<![\w.])(?<!->)(%s)\s*\(" % "|".join(NAMES))
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]+"([^"]+)"', re.M)
TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def blank(match):
    """Replace a comment or literal by spaces, keeping line numbers."""
    return re.sub(r"[^\n]", " ", match.group(0))


def strip_comments(text):
    return TOKEN.sub(
        lambda m: blank(m) if m.group(0)[0] == "/" else m.group(0), text)


def read(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def reaches_header(path, dirs, seen):
    path = os.path.realpath(path)
    if path in seen:
        return False
    seen.add(path)
    for name in INCLUDE.findall(strip_comments(read(path))):
        if os.path.basename(name) == HEADER:
            return True
        for base in [os.path.dirname(path)] + dirs:
            cand = os.path.join(base, name)
            if os.path.isfile(cand):
                if reaches_header(cand, dirs, seen):
                    return True
                break
    return False


def check(root, files):
    dirs = [os.path.join(root, "src"), os.path.join(root, "src", "stdlib")]
    bad = []
    for rel in files:
        path = os.path.join(root, rel)
        if os.path.basename(rel) == HEADER or not os.path.isfile(path):
            continue
        code = TOKEN.sub(blank, read(path))
        hit = CALL.search(code)
        if hit and not reaches_header(path, dirs, set()):
            bad.append((rel, code.count("\n", 0, hit.start()) + 1, hit.group(1)))
    return bad


def tracked():
    # Untracked files count too: the check must see a file before its commit.
    out = subprocess.run(
        ["git", "-C", ROOT, "ls-files", "-co", "--exclude-standard", "--",
         "src/*.c", "src/*.h", "test/*.c", "test/*.h"],
        capture_output=True, text=True, check=True).stdout
    return sorted(set(out.split("\n")) - {""})


def selftest():
    cases = {
        "bad.c": ('#include <string.h>\nint f(char *s){return !strchr(s, 1);}\n', True),
        "spaced.c": ('int f(char *s){return !strstr (s, "a");}\n', True),
        "commented.c": ('/* #include "tk_c99_string.h" */\nint f(char *s){return !memchr(s,1,2);}\n', True),
        "direct.c": ('#include "stdlib/tk_c99_string.h"\nint f(char *s){return !strchr(s, 1);}\n', False),
        "via.c": ('#include "mid.h"\nint f(char *s){return !strrchr(s, 1);}\n', False),
        "mid.h": ('#include "stdlib/tk_c99_string.h"\n', False),
        "comment.c": ('/* strchr(s, 1) */ // strstr(a, b)\nint x;\n', False),
        "literal.c": ('const char *q = "strchr(s, 1)";\n', False),
        "paren.c": ('int f(char *s){return !(strchr)(s, 1);}\n', False),
        "other.c": ('int f(char *s){return tk_strchr(s) + p->strstr(s);}\n', False),
    }
    with tempfile.TemporaryDirectory() as tmp:
        os.makedirs(os.path.join(tmp, "src", "stdlib"))
        with open(os.path.join(tmp, "src", "stdlib", HEADER), "w") as fh:
            fh.write("#include <string.h>\n")
        for name, (text, _) in cases.items():
            with open(os.path.join(tmp, "src", name), "w") as fh:
                fh.write(text)
        got = {os.path.basename(b[0]) for b in
               check(tmp, [os.path.join("src", n) for n in cases])}
    want = {n for n, (_, flagged) in cases.items() if flagged}
    if got != want:
        print("check_c99_string selftest: FAIL -- flagged %s, expected %s"
              % (sorted(got), sorted(want)))
        return 1
    print("check_c99_string selftest: %d cases OK" % len(cases))
    return 0


def main():
    if sys.argv[1:] == ["--selftest"]:
        return selftest()
    files = tracked()
    if not files:
        print("check_c99_string: FAIL -- no C sources found")
        return 1
    bad = check(ROOT, files)
    for rel, line, name in bad:
        print('  FAIL: %s:%d calls %s without including "%s": recent glibc makes '
              "it a _Generic macro and clang -std=c99 rejects it" % (rel, line, name, HEADER))
    print("check_c99_string: %s (%d files read, %d without the header)"
          % ("FAIL" if bad else "OK", len(files), len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
