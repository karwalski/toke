#!/usr/bin/env bash
# C2770_compress_json_records_roundtrip.sh -- `tkc --compress` keeps every byte
# of JSON records that carries data (stories 131.168, 127.710, 127.711).
#
# THE DEFECT.  "1" and 1 were both written 1; an object's keys were cut at 32
# and its values at 255 bytes; a value landed under another key when a record's
# keys were in another order; escapes lost their backslash; and --decompress
# gave TK:JSON: text back as it was.  Exit 0, no diagnostic.
#
# THE RULE (src/compress.h).  The form is `TK:JSON:<records>`, a line of keys,
# then a line of values per record, each key and value being the input's own
# JSON text.  --decompress gives the input back without its insignificant
# whitespace: byte for byte when it had none.
#
# HOW.  Inputs are written as JSON text by this script (not by a serialiser, so
# 1.0, 1e5, \u0041 and A stay apart).  Each is compressed compact and with
# whitespace put between its tokens; both must give the same form, whose lines
# python's json parser must read as the input's keys and values, and which must
# restore the compact text.  Fixed cases, then 150 random ones, seed 131168.
#
# Negative control: TKC=<a tkc built at 613fa47e>: every check fails.
#
# Story: 131.168, 127.710, 127.711
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
echo "C2770: --compress / --decompress keep JSON records (131.168)"
echo "------------------------------------------------------------"
TK_GUARD="${TK_RUN_SECS}" TKC="${TKC}" python3 - <<'PY'
import json, os, random, subprocess, sys

TKC, GUARD = os.environ["TKC"], int(os.environ["TK_GUARD"])
fails = passes = 0
rng = random.Random(131168)


def tkc(flag, data):
    r = subprocess.run([TKC, flag], input=data, capture_output=True, timeout=GUARD)
    return r.returncode, r.stdout, r.stderr


def tagged(text):
    """The JSON value, with key order and each number's own spelling kept."""
    return json.loads(text, object_pairs_hook=lambda p: ("object", p),
                      parse_int=lambda s: ("number", s), parse_float=lambda s: ("number", s))


def text_of(keys, rows, ws=lambda: ""):
    recs = [ws() + "{" + ",".join(ws() + k + ws() + ":" + ws() + v + ws()
                                  for k, v in zip(keys, row)) + "}" + ws() for row in rows]
    return (ws() + "[" + ",".join(recs) + "]" + ws()).encode()


def problem(keys, rows):
    """None, or what is wrong.  keys and rows hold JSON text."""
    compact = text_of(keys, rows)
    spaced = text_of(keys, rows, lambda: "".join(rng.choice(" \t\r\n") for _ in range(rng.randint(0, 2))))
    rc, form, err = tkc("--compress", compact)
    if rc != 0 or err:
        return f"--compress: exit {rc}, {err[:200]!r}"
    if tkc("--compress", spaced) != (0, form, b""):
        return f"whitespace between tokens changed the form of {spaced[:200]!r}"
    lines = form.decode().split("\n")
    if lines[0] != f"TK:JSON:{len(rows)}" or lines[-1] != "" or len(lines) != len(rows) + 3:
        return f"not the documented lines: {form[:200]!r}"
    if [tagged(f"[{line}]") for line in lines[1:-1]] != [tagged("[" + ",".join(r) + "]") for r in [keys, *rows]]:
        return f"the lines do not read as the keys and values: {form[:200]!r}"
    rc, back, err = tkc("--decompress", form)
    if rc != 0 or err:
        return f"--decompress: exit {rc}, {err[:200]!r}"
    if back != compact:
        return f"restored {back[:200]!r}, wanted {compact[:200]!r}"
    return None


def check(name, probs):
    global fails, passes
    probs = [p for p in probs if p]
    if probs:
        fails += 1
        print(f"  FAIL: {name}: {probs[0][:600]}")
    else:
        passes += 1
        print(f"  PASS: {name}")


def one(name, keys, rows):
    check(name, [problem(keys, rows)])


one('"1" and 1, "true" and true, "null" and null', ['"a"', '"b"', '"c"'],
    [['"1"', '"true"', '"null"'], ["1", "true", "null"]])
one("number spelling", ['"n"'],
    [[n] for n in ("0", "-0", "1.0", "1.50", "1e5", "1E+5", "-2.5e-07", "0.1e1",
                   "123456789012345678901234567890", "3.14159265358979323846264338327950288")])
one("string escapes", ['"s"'],
    [[s] for s in (r'"\n"', r'"\u000a"', r'"A"', r'"\u0041"', r'"\/"', '"/"', r'"\"\\"', r'"\ud83d\ude00"',
                   '"\U0001f600"', r'"\ud800"', r'"\u0000"', '"\x7f"', r'"\t,\"x\""', '""')])
one("keys with commas, quotes, tabs, line breaks, escapes; the empty key",
    ['"last, first"', r'"say \"hi\""', r'"a\tb"', r'"a\nb"', r'"\u00e9"', '""', r'"\\"'],
    [["1", "2", "3", "4", "5", "6", "7"], ['","', r'"\""', r'"\n"', '"\\\\"', "null", '""', '"]}"']])
one("placeholder atoms", ['"$KEY_1"', '"note"'],
    [['"$PERSON_1"', '"$PERSON_1 wrote to $EMAIL_12, then $PERSON_1s"'], ['"$ADDR_3,$ADDR_4"', '"$X$PERSON_2$"']])
one("45 keys (the old limit was 32)", [f'"k{i}"' for i in range(45)],
    [[str(i * r) for i in range(45)] for r in range(3)])
one("a 70,000-byte value and a 5,000-byte key (the old limits were 255 and 127)",
    ['"' + "k" * 5000 + '"', '"v"'], [['"' + "x, " * 23334 + '"', "1"], ['"' + "é" * 35000 + '"', "2"]])
one("5,000 records", ['"id"', '"s"'], [[str(i), f'"v{i}"'] for i in range(5000)])
one("text that looks like the form", ['"TK:JSON:1"'], [[r'"TK:JSON:1\n\"a\"\n1\n"'], ['"TK:P~t"']])

CHARS = list("abcXYZ019 ,:;[]{}~@$_'") + ["é", "ß", "日", "本", "\U0001f600", "\u2028", "\x7f"]
ESCAPES = [r"\n", r"\t", r"\r", r"\b", r"\f", r"\"", r"\\", r"\/", r"\u0000", r"\u00E9", r"\ud83d\ude00", r"\uDC00"]


def rand_string(lo, hi):
    return '"' + "".join(rng.choice(ESCAPES) if rng.random() < 0.15 else rng.choice(CHARS)
                         for _ in range(rng.randint(lo, hi))) + '"'


def rand_value():
    kind = rng.random()
    if kind < 0.15:
        return rng.choice(["true", "false", "null", '""'])
    if kind < 0.5:
        n = rng.choice(["", "-"]) + str(rng.choice([0, rng.randint(1, 9), rng.randint(1, 10**20)]))
        if rng.random() < 0.4:
            n += "." + "".join(rng.choice("0123456789") for _ in range(rng.randint(1, 8)))
        if rng.random() < 0.3:
            n += rng.choice("eE") + rng.choice(["", "+", "-"]) + rng.choice(["0", "00", "7", "12"])
        return n
    return rand_string(0, 600 if rng.random() < 0.05 else 20)


probs = []
for _ in range(150):
    keys, seen = [], set()
    for _ in range(rng.randint(33, 60) if rng.random() < 0.15 else rng.randint(1, 8)):
        k = rand_string(0, 12)
        if json.loads(k) not in seen:
            seen.add(json.loads(k))
            keys.append(k)
    rows = [[rand_value() for _ in keys] for _ in range(rng.choice((1, 1, 2, 3, 10, 40)))]
    probs.append(problem(keys, rows))
check("150 random inputs", probs)

print("------------------------------------------------------------")
print(f"C2770: {passes} passed, {fails} failed")
sys.exit(1 if fails else 0)
PY
