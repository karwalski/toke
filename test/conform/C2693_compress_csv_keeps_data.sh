#!/usr/bin/env bash
# C2693_compress_csv_keeps_data.sh -- tkc --compress keeps every CSV value
# (story 127.691; docs/about/design.md: no silent failure).
#
# THE DEFECT.  compress_csv (src/compress.c) split on every comma, quoted or
# not, stopped a row at the header's column count and the header at 32:
# `name,city` over `"Smith, J",Oslo` gave the row `"Smith<TAB>J"` and lost
# Oslo; a 40-column file lost columns 33-40; a row longer than its header lost
# the extra values; a doubled quote stayed doubled.  Exit 0, no diagnostic.
#
# THE RULE.  Fields are read by RFC 4180, as std.csv reads them, and written
# one per tab-separated cell with any number of columns.  Input the TK:CSV
# form cannot hold (a row longer than the header, a value with a tab or line
# break, a column name with a comma, malformed quoting) comes back unchanged,
# without the magic, and `--decompress` returns it byte for byte.  When such
# input itself begins with "TK:" (it could be read as a compressed form), it
# comes back after "TK:RAW:", which `--decompress` removes.
#
# HOW.  python3's csv module is the reference: for each input, either the
# output is TK:CSV and its cells are the reference's, or it is the input.
# Fixed cases say which of the two; 300 seeded random inputs may be either.
#
# Negative control: TKC=<a tkc built at a48914e2>: 12 of the 13 checks fail.
#
# Story: 127.691
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
echo "C2693: --compress keeps every CSV value or returns the input (127.691)"
echo "------------------------------------------------------------"
C2693_GUARD="${TK_RUN_SECS}" TKC="${TKC}" python3 - <<'PY'
import csv, io, os, random, subprocess, sys

TKC, GUARD = os.environ["TKC"], int(os.environ["C2693_GUARD"])
fails = passes = 0


def tkc(flag, data):
    r = subprocess.run([TKC, flag], input=data, capture_output=True, timeout=GUARD)
    return r.returncode, r.stdout


def problem(data, want):
    """None, or what is wrong.  want: 'form', 'same' or 'any'."""
    keep = (b"TK:RAW:" if data.startswith(b"TK:") else b"") + data
    rc, out = tkc("--compress", data)
    if rc != 0:
        return f"exit {rc}"
    if out == keep and want != "form":
        rc, back = tkc("--decompress", out)
        return None if rc == 0 and back == data else f"--decompress gave {back!r}"
    if want == "same":
        return f"wanted the input unchanged, got {out!r}"
    if not out.startswith(b"TK:CSV:"):
        return f"neither TK:CSV nor the input: {out!r}"
    head, *rows = out.decode().split("\n")
    count, names = head[len("TK:CSV:"):].split(" ", 1)
    ref = [r for r in csv.reader(io.StringIO(data.decode(), newline=""), strict=True) if r]
    got = [names.split(",")] + [r.split("\t") for r in rows[:-1]]
    if rows[-1] != "":
        return f"no newline at the end: {out!r}"
    if int(count) != len(ref[0]) or got != ref:
        return f"cells differ: got {count} {got!r}, want {ref!r}"
    return None


def check(name, probs):
    global fails, passes
    probs = [p for p in probs if p]
    if probs:
        fails += 1
        print(f"  FAIL: {name}: {probs[0][:400]}")
    else:
        passes += 1
        print(f"  PASS: {name}")


def one(name, data, want):
    check(name, [problem(data, want)])


wide = (",".join(f"c{i}" for i in range(40)) + "\n" +
        ",".join(str(i) for i in range(40)) + "\n").encode()
one("a comma inside a quoted field", b'name,city\n"Smith, J",Oslo\n', "form")
one("a doubled quote is one quote", b'a,b\n"say ""hi""",2\n', "form")
one("40 columns, all kept", wide, "form")
one("a column name longer than 128 bytes", b"a," + b"n" * 300 + b"\n1,2\n", "form")
one("spaces are part of a value", b"a,b\n x , y\n", "form")
one("CRLF, a short row, no final newline", b"a,b,c\r\n1,2,3\r\n4\r\n5,,6", "form")
one("a row longer than its header", b"a,b\n1,2,3\n", "same")
one("a line break inside a quoted value", b'a,b\n"x\ny",2\n', "same")
one("a tab inside a value", b"a,b\nx\ty,2\n", "same")
one("a comma inside a quoted column name", b'"last, first",c\n1,2\n', "same")
check("malformed quoting: bare, trailing text, unterminated",
      [problem(b'a,b\nx"y",2\n', "same"), problem(b'a,b\n"x"y,2\n', "same"),
       problem(b'a,b\n"x,2\n', "same"), problem(b'a,b\nx, "y, z"\n', "same")])

check("input that begins like a compressed form",
      [problem(b"TK:P,The\nthe,THE  x\n1,2,3\n", "same"),
       problem(b"TK:P,b\n~t ~a,@R1\n1,2,3\n", "same"),
       problem(b"TK:CSV:2 a,b\n1,2,3\n", "same"),
       problem(b"TK:RAW:a,b\n1,2,3\n", "same"),
       problem(b"TK:P,The\nthe,THE  x\n", "form")])

rng = random.Random(127691)
probs = []
for _ in range(300):
    n = rng.randint(2, 45)
    text = [",".join(f"h{i}" for i in range(n))]
    for _ in range(rng.randint(0, 5)):
        cells = []
        for _ in range(n + rng.choice((0, 0, 0, 0, -1, 1))):
            v = "".join(rng.choice('ab  ,"$1Z' if rng.random() < 0.97 else "\t\n")
                        for _ in range(rng.randint(0, 6)))
            if any(c in v for c in ',"\n\r') or rng.random() < 0.2:
                v = '"' + v.replace('"', '""') + '"'
            cells.append(v)
        text.append(",".join(cells))
    data = (rng.choice(("\n", "\r\n")).join(text) + "\n").encode()
    p = problem(data, "any")
    probs.append(p and f"{data!r}: {p}")
check("300 random inputs: the reference's cells, or the input", probs)

print("------------------------------------------------------------")
print(f"C2693: {passes} passed, {fails} failed")
sys.exit(1 if fails else 0)
PY
