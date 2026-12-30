#!/usr/bin/env bash
# C2738_byte_error_is_u8.sh -- a `byte` error and a `u8` error are one type, so
# it passes between the two with its payload (story 127.725).
#
# THE DEFECT.  `byte` is u8 (semantics.md), and the checker accepted
# `f=a(n:i64):i64!u8{<q(n)}` of a `q():i64!byte`.  Codegen compared the two by
# spelling, took them for different types and re-raised the error with no
# payload: the caller's `$err:e` was 0.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- every row
# but the two "itself" ones red.
#
# Story: 127.725

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
export TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

cat > lib.tk <<'EOF'
m=lib;
f=q(n:i64):i64!byte{if(n>0){<$err(7 as byte)};<0};
f=u(n:i64):i64!u8{if(n>0){<$err(7 as u8)};<0};
EOF
cat > head.tk <<'EOF'
i=io:std.io;
i=l:lib;
f=q(n:i64):i64!byte{if(n>0){<$err(7 as byte)};<0};
f=u(n:i64):i64!u8{if(n>0){<$err(7 as u8)};<0};
EOF
cat > rows.txt <<'EOF'
byte into u8|err 7|ok 0|f=a(n:i64):i64!u8{<q(n)};
byte into u8, !|err 7|ok 0|f=a(n:i64):i64!u8{<q(n)!u8};
byte into u8, let|err 7|ok 0|f=a(n:i64):i64!u8{let r=q(n);<r};
byte into u8, mut|err 7|ok 0|f=a(n:i64):i64!u8{let r=mut.0;r=q(n);<r!u8};
u8 into byte|err 7|ok 0|f=a(n:i64):i64!byte{<u(n)};
u8 into byte, !|err 7|ok 0|f=a(n:i64):i64!byte{<u(n)!byte};
either from an if|err 7|ok 0|f=a(n:i64):i64!byte{<if(n>3){u(n)}el{q(n)}};
another module's byte|err 7|ok 0|f=a(n:i64):i64!u8{<l.q(n)};
another module's u8, !|err 7|ok 0|f=a(n:i64):i64!byte{<l.u(n)!byte};
a closure's|err 7|ok 0|f=a(n:i64):i64!u8{let g=fn(k:i64):i64!byte{<q(k)};<g(n)};
a task's|err 7|ok 0|f=a(n:i64):i64!u8{sc{let h=sc q(n);<h()}};
byte!u8 returns its value as ok|err 7|ok 3|f=a(n:i64):byte!u8{if(n>0){<$err(7 as u8)};<3 as byte};
byte itself|err 7|ok 0|f=a(n:i64):i64!byte{<q(n)!byte};
u8 itself|err 7|ok 0|f=a(n:i64):i64!u8{<u(n)!u8};
EOF
cat > run.py <<'PY'
import os, re, subprocess, sys
SHOW, OK = os.environ["SHOW"], os.environ["OKS"]
rows = [l.rstrip("\n").split("|", 3) for l in open("rows.txt")]
bad = good = 0
# one program a row: a row that does not build must not hide the others
for opt in ("-O0", "-O2"):
    for name, e8, e0, body in rows:
        open("r.tk", "w").write("m=r;\n" + open("head.tk").read() + body
            + "\nf=main():i64{io.println(mt a(8){$ok:v %s;$err:e %s});io.println(mt a(0){$ok:v %s;$err:e %s});<0};\n"
            % (OK, SHOW, OK, SHOW))
        if os.path.exists("r"): os.remove("r")
        p = subprocess.run([os.environ["TKC"], opt, "lib.tk", "r.tk", "--out", "r"], capture_output=True, text=True)
        got = "|".join(subprocess.run(["./r"], capture_output=True, text=True, timeout=300).stdout.split("\n")[:-1]
                       ) if os.path.exists("r") else "no build: " + (p.stdout + p.stderr)[:300]
        if got == e8 + "|" + e0: good += 1; print("PASS %s %s" % (name, opt))
        else: bad += 1; print("FAIL %s %s: expected %s|%s, got %s" % (name, opt, e8, e0, got))
print("\n%s: %d passed, %d failed" % (os.environ["TNAME"], good, bad))
sys.exit(1 if bad else 0)
PY
SHOW='"err \(e)"' OKS='"ok \(v)"' TNAME=C2738_byte_error_is_u8 python3 run.py
