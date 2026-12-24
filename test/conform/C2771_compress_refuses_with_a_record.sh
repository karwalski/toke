#!/usr/bin/env bash
# C2771_compress_refuses_with_a_record.sh -- `tkc --compress` and `--decompress`
# refuse what they cannot keep, with a diagnostic and nothing on standard
# output (stories 131.168, 127.710, 127.711).
#
# THE DEFECT.  Anything was accepted: prose was rewritten and not restorable,
# records with other keys lost data, malformed JSON was packed as prose, and
# input --decompress did not know came back unchanged.  Exit 0 each time.
#
# ASSERTED for every refused input: exit 1, empty stdout, exactly one line on
# stderr, a JSON record with the code (E9039 for --compress, E9040 for
# --decompress), severity error, no `fix`, and the byte offset, line and column
# of the first thing that is wrong.  Then the other error paths: any argument
# beside --diag-json or --diag-text, wherever it stands (E9041, exit 3; most
# were ignored, so `--compress --out f` wrote no f and exited 0); a broken
# tkc.toml, which these modes do not use, does not stop them (it did, with a
# bare string); unreadable input and unwritable output (E9042, exit 2);
# --diag-text; and that --compress-stream, which packed only prose, is gone
# (exit 3, no output).
#
# --help and --version answer beside a mode, but do not excuse another argument:
# `--compress x.toke --out --help` compiled x.toke to a file named --help.
#
# Negative control: TKC=<a tkc built at 613fa47e>: every check fails but
# "--help and --version still answer beside them", which guards what worked.
#
# Story: 131.168, 127.710, 127.711
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
echo "C2771: --compress / --decompress refuse with a record (131.168)"
echo "------------------------------------------------------------"
TK_GUARD="${TK_RUN_SECS}" TKC="${TKC}" python3 - <<'PY'
import json, os, subprocess, sys, tempfile

TKC, GUARD = os.environ["TKC"], int(os.environ["TK_GUARD"])
fails = passes = 0


def run(args, **kw):
    r = subprocess.run([TKC, *args], stderr=subprocess.PIPE, timeout=GUARD,
                       **{"stdout": subprocess.PIPE, **kw})
    return r.returncode, r.stdout, r.stderr


def record(got, rc, code):
    """The one record of a failed run, or a string saying what is wrong."""
    if got[0] != rc or got[1]:
        return f"exit {got[0]} (want {rc}), stdout {(got[1] or b'')[:200]!r}, stderr {got[2][:200]!r}"
    try:
        rec, = [json.loads(line) for line in got[2].decode().splitlines()]
    except ValueError:
        return f"stderr is not one JSON record: {got[2][:300]!r}"
    if (rec.get("error_code"), rec.get("severity"), rec.get("schema_version")) != (code, "error", "1.0"):
        return f"wrong record: {rec}"
    return "a fix is offered" if "fix" in rec else rec


def check(name, probs):
    global fails, passes
    probs = [p for p in probs if p]
    if probs:
        fails += 1
        print(f"  FAIL: {name}: {probs[0][:600]}")
    else:
        passes += 1
        print(f"  PASS: {name}")


def refused(flag, data, at):
    rec = record(run([flag], input=data), 1, "E9039" if flag == "--compress" else "E9040")
    if isinstance(rec, str):
        return f"{data[:80]!r}: {rec}"
    before = data[:at].split(b"\n")
    want = {"offset": at, "line": len(before), "col": len(before[-1]) + 1}
    return None if rec["pos"] == want else f"{data[:80]!r}: at {rec['pos']}, want {want}: {rec['message']}"


def group(name, flag, cases):
    check(f"{flag}: {name}", [refused(flag, d, at) for d, at in cases])


C, D = "--compress", "--decompress"
group("prose, CSV, scalars, nothing", C,
      [(b"", 0), (b" \n", 2), (b"the quick brown fox\n", 0), (b"name,qty\nwidget,3\n", 0),
       (b"1", 0), (b'"a"', 0), (b"null", 0), (b"TK:JSON:1\n\"a\"\n1\n", 0), (b"\xef\xbb\xbf[{\"a\":1}]", 0)])
group("JSON that is not an array of records", C,
      [(b'{"a":1}', 0), (b'{"a":1}\n{"a":2}\n', 0), (b"[]", 1), (b"[ ]", 2), (b"[{}]", 2), (b'[{"a":1},{}]', 10),
       (b"[1,2]", 1), (b'[[{"a":1}]]', 1), (b'[{"a":1},2]', 9)])
group("nested values", C, [(b'[{"a":{}}]', 6), (b'[{"a":1},{"a":[2]}]', 14)])
group("records whose keys differ", C,
      [(b'[{"a":1},{"b":2}]', 10), (b'[{"a":1,"b":2},{"b":3,"a":4}]', 16), (b'[{"a":1,"b":2},{"a":3}]', 21),
       (b'[{"a":1},{"a":2,"b":3}]', 16), (b'[{"a":1},{"\\u0061":2}]', 10)])
group("one key twice in a record, also in two spellings", C,
      [(b'[{"a":1,"a":2}]', 8), (b'[{"a":1,"b":2,"\\u0061":3}]', 14),
       (b'[{"\\ud83d\\ude00":1,"\xf0\x9f\x98\x80":2}]', 19), (b'[{"\\/":1,"/":2}]', 9), (b'[{"\\u000a":1,"\\n":2}]', 13)])
group("malformed JSON", C,
      [(b"[", 1), (b'[{"a":1}', 8), (b'[{"a":1', 7), (b'[{"a":1,}]', 8), (b'[{"a":1},]', 9), (b'[{"a" 1}]', 6),
       (b"[{a:1}]", 2), (b"[{'a':1}]", 2), (b'[{"a":1}] x', 10), (b'[{"a":1}][{"a":2}]', 9), (b'[{"a":1} {"a":2}]', 9),
       (b'[{"a":}]', 6), (b'[{"a":tru}]', 6), (b'[{"a":NaN}]', 6), (b'[{"a":"x}]', 6), (b'[\n{"a":1},\n{"a":x}]', 16),
       (b'[{"a":1}]\0', 9)])
group("malformed numbers", C,
      [(b'[{"a":01}]', 6), (b'[{"a":-}]', 7), (b'[{"a":1.}]', 8), (b'[{"a":.5}]', 6), (b'[{"a":+1}]', 6),
       (b'[{"a":1e}]', 8), (b'[{"a":1e+}]', 9), (b'[{"a":0x1}]', 7)])
group("malformed strings", C,
      [(b'[{"a":"\n"}]', 7), (b'[{"a":"\t"}]', 7), (b'[{"a":"\0"}]', 7), (b'[{"a":"\\x"}]', 7), (b'[{"a":"\\u12g4"}]', 7),
       (b'[{"a":"\xff"}]', 7), (b'[{"a":"\xc0\x80"}]', 7), (b'[{"a":"\xed\xa0\x80"}]', 7),
       (b'[{"a":"\xf4\x90\x80\x80"}]', 7), (b'[{"a":"\xe2\x82', 7)])

ok = b'TK:JSON:2\n"a","b"\n1,"x"\n-2.5,null\n'
check("control: a well-formed text is restored",
      [None if run([D], input=ok) == (0, b'[{"a":1,"b":"x"},{"a":-2.5,"b":null}]', b"") else str(run([D], input=ok))])
check("--decompress: every shorter prefix of a well-formed text",
      [p if isinstance(p, str) else None for p in (record(run([D], input=ok[:n]), 1, "E9040") for n in range(len(ok)))])
group("retired forms, JSON, prose, nothing", D,
      [(b"", 0), (b"hello\n", 0), (b"TK:P~hl ~wrd", 0), (b"TK:CSV:2 a,b\n1\t2\n", 0), (b"TK:RAW:a,b\n", 0),
       (b"TK:JSON:2 a,b\n1\t2\n", 9), (b'[{"a":1}]', 0), (b" " + ok, 0), (b"tk:json:1\n\"a\"\n1\n", 0)])
group("a wrong record count", D,
      [(b'TK:JSON:0\n"a"\n', 8), (b'TK:JSON:\n"a"\n1\n', 8), (b'TK:JSON:01\n"a"\n1\n', 8), (b'TK:JSON:-1\n"a"\n1\n', 8),
       (b'TK:JSON:2\n"a"\n1\n', 16), (b'TK:JSON:1\n"a"\n1\n2\n', 16), (b'TK:JSON:99\n"a"\n1\n', 8),
       (b'TK:JSON:1\r\n"a"\r\n1\r\n', 9)])
group("damaged lines", D,
      [(b"TK:JSON:1\n\n1\n", 10), (b"TK:JSON:1\na\n1\n", 10), (b'TK:JSON:1\n"a",\n1\n', 14), (b'TK:JSON:1\n"a", "b"\n1,2\n', 14),
       (b'TK:JSON:1\n"a","a"\n1,2\n', 14), (b'TK:JSON:1\n"a","b"\n1\n', 19), (b'TK:JSON:1\n"a"\n1,2\n', 15),
       (b'TK:JSON:1\n"a"\n\n', 14), (b'TK:JSON:1\n"a"\n 1\n', 14), (b'TK:JSON:1\n"a"\n1 \n', 15), (b'TK:JSON:1\n"a"\nx\n', 14),
       (b'TK:JSON:1\n"a"\n{}\n', 14), (b'TK:JSON:1\n"a"\n"x\n', 16), (b'TK:JSON:1\n"a"\n1', 15), (b'TK:JSON:1\n"a"\n1\n\n', 16)])


def is_record(got, rc, code):
    rec = record(got, rc, code)
    return rec if isinstance(rec, str) else None


json_in = b'[{"a":1}]'
strays = [["x.json"], ["--diag-sarif"], ["--out", "f.txt"], ["-o", "f.txt"], ["--fmt"], ["--migrate"], ["--check"],
          ["--lint"], ["--companion"], ["--companion-out", "f.txt"], ["--config=x"], ["-O2"], ["--show-limits"],
          ["--allow-net"], ["--bogus"], ["\udcff"], ["--diag-json", "--diag-text"]]
with tempfile.TemporaryDirectory() as empty:
    got = [is_record(run(a, input=json_in, cwd=empty), 3, "E9041")
           for a in [[C, D], [D, C]] + [x for s in strays for x in ([C, *s], [*s, C], [D, *s])]]
    check("E9041, exit 3: any argument beside --diag-json or --diag-text", got + [str(os.listdir(empty)) if os.listdir(empty) else None])
    with open(os.path.join(empty, "tkc.toml"), "w") as f:
        f.write("garbage[[[\n")
    got = [run([C], input=json_in, cwd=empty), run([D], input=b'TK:JSON:1\n"a"\n1\n', cwd=empty)]
    check("a broken tkc.toml, which they do not use, does not stop them",
          [None if got == [(0, b'TK:JSON:1\n"a"\n1\n', b""), (0, json_in, b"")] else str(got)])
with tempfile.TemporaryDirectory() as src:
    with open(os.path.join(src, "x.toke"), "w") as f:
        f.write("m=r;f=main():i64{<0};")
    got = [is_record(run(a, input=json_in, cwd=src), 3, "E9041") for f in (C, D) for a in
           ([f, "x.toke", "--out", "--help"], ["x.toke", "--out", "--version", f], [f, "-I", "--help", "x.toke"],
            [f, "--target", "--help", "x.toke"], [f, "--bogus", "--help"], ["--help", f, "--bogus"],
            [f, "--config=nope", "--help"], [f, "--version", "--json"], [f, "--help", "--version"], [C, D, "--help"])]
    check("E9041: --help or --version does not excuse another argument, and nothing is compiled",
          got + [None if os.listdir(src) == ["x.toke"] else str(os.listdir(src))])
check("--help and --version still answer beside them",
      [None if g[0] == 0 and g[1].startswith(w) and not g[2] else str(g)[:300]
       for g, w in ((run([C, "--help"]), run(["--help"])[1]), (run([D, "--version"]), run(["--version"])[1]))])
dirfd = os.open(".", os.O_RDONLY)
check("E9042, exit 2: standard input that cannot be read (a directory)",
      [is_record(run([f], stdin=dirfd), 2, "E9042") for f in (C, D)])
os.close(dirfd)
closed = [subprocess.run(["/bin/sh", "-c", 'exec "$0" "$1" >&-', TKC, f], input=i, stderr=subprocess.PIPE, timeout=GUARD)
          for f, i in ((C, json_in), (D, ok))]
check("E9042, exit 2: standard output that cannot be written (closed)",
      [is_record((r.returncode, b"", r.stderr), 2, "E9042") for r in closed])
rc, sout, serr = run([C, "--diag-text"], input=b"hello")
check("--diag-text: the same refusal as text",
      [None if rc == 1 and not sout and serr.startswith(b"error[E9039]: --compress accepts only JSON records") else f"{rc} {sout!r} {serr!r}"])
rc, sout, serr = run(["--compress-stream"], input=b"the cat\n")
check("--compress-stream is not a flag",
      [None if rc == 3 and not sout and b"--compress-stream" in serr else f"{rc} {sout!r} {serr!r}"])

print("------------------------------------------------------------")
print(f"C2771: {passes} passed, {fails} failed")
sys.exit(1 if fails else 0)
PY
