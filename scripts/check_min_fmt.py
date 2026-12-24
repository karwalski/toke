#!/usr/bin/env python3
"""check_min_fmt.py -- tkc's two canonical forms keep the program (story 131.157).

For every git-tracked ``.tk`` file in this tree, with ``min`` = ``tkc --min``,
``fmt`` = ``tkc --fmt`` and ``pretty`` = ``tkc --pretty`` (131.160):

  1. min(min(x)) == min(x)           --min is idempotent; it never writes two
                                     tokens together that the lexer would read
                                     as one (`@( *i64)` as `@(*i64)` opened a
                                     `(*` comment and swallowed the program).
  2. min(fmt(x)) == min(x)           --fmt changes layout only, never tokens
                                     (it dropped a top-level `let`, `&a.f` to
                                     `&a`, `a.0` to `a.get(0)`, `mut` from
                                     `let mut x`, and moved parentheses).
  3. fmt(fmt(x)) == fmt(x)           --fmt is idempotent.
  4. --fmt never declines (E9037): a decline means the formatter would have
     produced another program and fell back to echoing the source.
  5. ast(min(x)) == ast(x) == ast(fmt(x))   the same program: `tkc --dump-ast`
     with positions dropped (2-4 compare a form with itself, so a --min that
     changes the program the same way twice -- `a.0 .1` as `a.0.1`, which lexes
     `a` `.` `0.1` -- passes them; this does not).  String values are compared
     with raw control characters escaped, as --min writes them (131.34).
  6. 131.160: --pretty is held to 2-5 as well: min(pretty(x)) == min(x),
     pretty(pretty(x)) == pretty(x), no E9037 decline, ast(pretty(x)) == ast(x).
     --pretty only adds spaces and blank lines to --fmt's layout, but it has
     printed another program (a top-level `let` dropped, `&a.f` as `&a`,
     `a.0` as `a.get(0)`) where --fmt did not.
  7. 131.164: --expand is held to 2, 4 and 5: its notes are `(* *)` comments,
     which --min drops and the parser never sees (as `/* */` they did not
     lex).  Not to 3: a second run reads the first run's notes as the source's
     comments, hoists them to their own lines and adds notes again.

A file --min cannot lex, or --fmt cannot parse, is skipped and counted (the
negative fixtures under test/); every other file must pass them all.

    python3 scripts/check_min_fmt.py              # the gate (make check-min-fmt)
    python3 scripts/check_min_fmt.py --selftest   # negative control
    python3 scripts/check_min_fmt.py FILE...      # just these files

TKC selects the compiler (default ./tkc).  Stdlib only.
Exit 0 = all pass; 1 = a property fails (one line per file and property);
2 = usage error / no tkc.
"""
from __future__ import annotations

import argparse
import concurrent.futures as cf
import json
import os
import subprocess
import sys
import tempfile

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
DECLINED = 4  # TKC_EXIT_DECLINED (E9037 for --fmt / --pretty / --expand)


def tracked_tk(root: str) -> list[str]:
    out = subprocess.run(["git", "-C", root, "ls-files", "-z", "--", "*.tk"],
                         capture_output=True, check=True).stdout.decode()
    return sorted(p for p in out.split("\0") if p and "hidden_tests/" not in p)


class Tkc:
    def __init__(self, path: str, tmp: str):
        self.path, self.tmp = path, tmp

    def run(self, mode: str, text: str) -> tuple[int, str]:
        fd, p = tempfile.mkstemp(suffix=".tk", dir=self.tmp)
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as f:
                f.write(text)
            r = subprocess.run([self.path, mode, p], capture_output=True)
            return r.returncode, r.stdout.decode("utf-8", "replace")
        finally:
            os.unlink(p)


def ast_shape(tkc: "Tkc", text: str):
    """--dump-ast without positions, or None when it does not parse."""
    rc, out = tkc.run("--dump-ast", text)
    if rc != 0:
        return None
    try:
        tree = json.loads(out)
    except ValueError:
        return None

    def strip(n):
        if isinstance(n, dict):
            return {k: strip(v) for k, v in n.items() if k not in ("pos", "span")}
        if isinstance(n, list):
            return [strip(v) for v in n]
        if isinstance(n, str):
            return n.replace("\n", "\\n").replace("\t", "\\t").replace("\r", "\\r")
        return n
    return strip(tree)


def first_diff(a: str, b: str) -> str:
    i = 0
    while i < min(len(a), len(b)) and a[i] == b[i]:
        i += 1
    return f"at {i}: {a[max(0, i - 30):i + 30]!r} vs {b[max(0, i - 30):i + 30]!r}"


def check_text(tkc: Tkc, name: str, text: str) -> tuple[str, list[str]]:
    """('ok' | 'skip-min' | 'skip-fmt', problems)."""
    probs: list[str] = []
    rc, mn = tkc.run("--min", text)
    if rc != 0:
        return "skip-min", probs
    rc, mmn = tkc.run("--min", mn)
    if rc != 0 or mmn != mn:
        probs.append(f"{name}: min(min(x)) != min(x) (rc {rc}) {first_diff(mn, mmn)}")
    ast = ast_shape(tkc, text)
    if ast is not None and ast_shape(tkc, mn) != ast:
        probs.append(f"{name}: ast(min(x)) != ast(x): --min changed the program")
    for mode, short in (("--fmt", "fmt"), ("--pretty", "pretty"), ("--expand", "expand")):
        rc, fm = tkc.run(mode, text)
        if rc == DECLINED:
            probs.append(f"{name}: {mode} declined (E9037): the formatter would change the tokens")
            continue
        if rc != 0 and mode == "--fmt":
            return "skip-fmt", probs
        if rc != 0:     # --fmt parsed it, so the others must too
            probs.append(f"{name}: {mode} failed (rc {rc}) where --fmt did not")
            continue
        rc, fmn = tkc.run("--min", fm)
        if rc != 0 or fmn != mn:
            probs.append(f"{name}: min({short}(x)) != min(x) (rc {rc}) {first_diff(mn, fmn)}")
        if mode != "--expand":
            rc, ff = tkc.run(mode, fm)
            if rc != 0 or ff != fm:
                probs.append(f"{name}: {short}({short}(x)) != {short}(x) (rc {rc}) {first_diff(fm, ff)}")
        if ast is not None and ast_shape(tkc, fm) != ast:
            probs.append(f"{name}: ast({short}(x)) != ast(x): {mode} changed the program")
    return "ok", probs


# Negative control (--selftest): fake compilers that break each property the
# way tkc did before 131.157 must be reported.
SELFTEST_SRC = "m=a;f=g():@( *i64){<1};\n"
FAKES = {
    # --min not idempotent (appends a token per pass); --fmt declines
    "min(min(x)) != min(x)": 'if [ "$1" = --min ]; then tr -d "\\n" < "$2"; echo ";"; exit 0; fi\nexit 4\n',
    "--fmt declined": 'if [ "$1" = --min ]; then cat "$2"; exit 0; fi\nexit 4\n',
    # --fmt drops a token (`*`): min(fmt(x)) != min(x)
    "min(fmt(x)) != min(x)": 'if [ "$1" = --min ]; then cat "$2"; exit 0; fi\ntr -d "*" < "$2"\n',
    # 131.160: --fmt keeps the tokens, --pretty drops one (`*`)
    "min(pretty(x)) != min(x)": ('if [ "$1" = --min ] || [ "$1" = --fmt ]; then cat "$2"; exit 0; fi\n'
                                 'tr -d "*" < "$2"\n'),
    # 131.160: --pretty declines (E9037)
    "--pretty declined": 'if [ "$1" = --min ] || [ "$1" = --fmt ]; then cat "$2"; exit 0; fi\nexit 4\n',
    # 131.164: --expand writes a note that is tokens, not a comment
    "min(expand(x)) != min(x)": 'cat "$2"; [ "$1" = --expand ] && echo "/* index */"; exit 0\n',
}


def selftest(tmp: str) -> int:
    bad = 0
    for i, (want, body) in enumerate(FAKES.items()):
        fake = os.path.join(tmp, f"fake_tkc{i}")
        with open(fake, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\n" + body)
        os.chmod(fake, 0o755)
        _, probs = check_text(Tkc(fake, tmp), "selftest.tk", SELFTEST_SRC)
        if not any(want in p for p in probs):
            print(f"check_min_fmt --selftest: FAIL: a planted '{want}' was not reported ({probs})")
            bad += 1
    if bad:
        return 1
    print(f"check_min_fmt --selftest: OK ({len(FAKES)} planted breaks reported)")
    return 0


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("files", nargs="*")
    ap.add_argument("--selftest", action="store_true")
    ap.add_argument("--jobs", type=int, default=6)
    a = ap.parse_args(argv)
    with tempfile.TemporaryDirectory(prefix="check_min_fmt_") as tmp:
        if a.selftest:
            return selftest(tmp)
        tkc_path = os.environ.get("TKC") or os.path.join(ROOT, "tkc")
        if not os.access(tkc_path, os.X_OK):
            print(f"check_min_fmt: no tkc at {tkc_path} (run make first)", file=sys.stderr)
            return 2
        tkc = Tkc(tkc_path, tmp)
        files = a.files or tracked_tk(ROOT)

        def one(rel: str) -> tuple[str, list[str]]:
            path = rel if os.path.isabs(rel) else os.path.join(ROOT, rel)
            try:
                with open(path, encoding="utf-8") as f:
                    text = f.read()
            except (OSError, UnicodeDecodeError):
                return "skip-min", []
            return check_text(tkc, rel, text)

        with cf.ThreadPoolExecutor(max(1, a.jobs)) as ex:
            results = list(ex.map(one, files))
    counts = {"ok": 0, "skip-min": 0, "skip-fmt": 0}
    probs = []
    for status, p in results:
        counts[status] += 1
        probs.extend(p)
    for p in probs:
        print(p)
    print(f"check_min_fmt: {len(files)} files, {counts['ok']} checked "
          f"({counts['skip-fmt']} --min only: --fmt cannot parse them; "
          f"{counts['skip-min']} skipped: --min cannot lex them), {len(probs)} problems")
    return 1 if probs else 0


if __name__ == "__main__":
    sys.exit(main())
