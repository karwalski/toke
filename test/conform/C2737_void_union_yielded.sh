#!/usr/bin/env bash
# C2737_void_union_yielded.sh -- a `void!$E` result yielded by an `mt` arm, or
# returned through a closure, keeps its error (story 127.725).
#
# THE DEFECT.  The match's result slot was `alloca void`, and a call of a
# closure returning void gave its result a name: clang refused both (E9003)
# after --check had passed them.  The `if` form was already right.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- every row
# red (the plain ones for 127.725's first half).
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
t=$rec{x:i64;y:i64};
f=bv(n:i64):void!$rec{if(n>0){<$rec{x:n;y:1}};<};
EOF
cat > head.tk <<'EOF'
i=io:std.io;
i=l:lib;
t=$rec{x:i64;y:i64};
t=$sm{$a:i64;$b:$str};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=bv(n:i64):void!$rec{if(n>0){<$rec{x:n;y:1}};<};
EOF
cat > rows.txt <<'EOF'
an mt arm|err 8|ok|f=a(n:i64):void!$rec{<mt bs(0){$ok:v bv(n);$err:e bv(0)}};
an mt arm, let|err 8|ok|f=a(n:i64):void!$rec{let r=mt bs(0){$ok:v bv(n);$err:e bv(0)};let k=mt bv(99){$ok:v 0;$err:e e.x};<r};
the $err arm|err 8|ok|f=a(n:i64):void!$rec{<mt bs(1){$ok:v bv(0);$err:e bv(n)}};
a sum's arm|err 8|ok|f=a(n:i64):void!$rec{let q=$sm{$a:n};<mt q{$a:z bv(z);$b:z bv(0)}};
a match of a match|err 8|ok|f=a(n:i64):void!$rec{<mt (mt bs(0){$ok:v bv(n);$err:e bv(0)}){$ok:v v;$err:e <e}};
a match in an if|err 8|ok|f=a(n:i64):void!$rec{<if(n>3){mt bs(0){$ok:v bv(n);$err:e bv(0)}}el{bv(0)}};
a match with !|err 8|ok|f=a(n:i64):void!$rec{(mt bs(0){$ok:v bv(n);$err:e bv(0)})!$rec;<};
another module's|err 8|ok|f=a(n:i64):void!$rec{<mt l.bv(n){$ok:v v;$err:e $rec{x:e.x;y:1}}};
a closure|err 8|ok|f=a(n:i64):void!$rec{let g=fn(k:i64):void!$rec{<bv(k)};<g(n)};
a closure, matched|err 8|ok|f=a(n:i64):void!$rec{let g=fn(k:i64):void!$rec{<bv(k)};<mt g(n){$ok:v v;$err:e e}};
a closure applied where it stands|err 8|ok|f=a(n:i64):void!$rec{<fn(k:i64):void!$rec{<bv(k)}(n)};
a function value|err 8|ok|f=a(n:i64):void!$rec{let g=&bv;<g(n)};
a plain void closure|err 8|ok|f=a(n:i64):void!$rec{let g=fn(k:i64):void{let z=k+1};g(n);<bv(n)};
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
SHOW='"err \(e.x)"' OKS='"ok"' TNAME=C2737_void_union_yielded python3 run.py
