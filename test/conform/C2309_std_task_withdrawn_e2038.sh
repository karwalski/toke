#!/usr/bin/env bash
# C2309_std_task_withdrawn_e2038.sh — std.task and `spawn` are withdrawn, and
# E2038 at each use names what replaces it (story 127.572, ADR-0017 D7).
#
# WHAT THIS CHECKS (tkc --check):
#   1. one program with every withdrawn form gets E2038 at the import, at
#      each of the five task.* calls and at each `spawn X`, all in one run
#      and nothing else -- no follow-on error, no E4081 (retired: the
#      misuses it judged are all E2038 now), no cap at five;
#   2. each call's message names its own replacement; no import or call
#      carries a `fix`: a scope handle has no one rewrite;
#   3. `spawn X` carries `sc X()` only where X is a name, a closure literal, a
#      call or an element (`mk(4)`, `fs.get(0)`: since 127.713 the function
#      they yield can be called where it stands) of a function taking no
#      parameters; none for `&add`, `w()` or a closure with a parameter;
#   4. applying every fix gives a program that checks, runs and prints what
#      the tasks return;
#   5. an alias other than `task` is recognised; a user's own module or
#      binding named `task`, a function named `spawn` and std.process's spawn
#      are untouched;
#   6. std.task is not offered as a "did you mean" for a misspelt import.
#
# Negative control: d33336ae accepts std.task and reports E4081 for the
# operands of 3 without a fix.
#
# Story: 127.549 (as the E4081 test), 127.572
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2309_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2309: std.task and spawn are withdrawn: E2038 names the replacement (127.572)"
echo "-----------------------------------------------------------------------------"

cat > bad.tk <<'TOKE'
m=main;
i=task:std.task;
i=io:std.io;
f=w():i64{<42};
f=add(a:i64):i64{<a};
f=mk(k:i64):():i64{<fn():i64{<k}};
f=main():i64{
  let s=task.scope();
  let a=task.spawn(s;&w);
  let b=task.spawn(s;5);
  let rc=task.awaitall(s);
  io.println("\(task.result(a))");
  let cc=task.cancel(s);
  let g=&w;
  let fs=@(g);
  sc{ let h=spawn &w; };
  sc{ let h=spawn g; };
  sc{ let h=spawn mk(4); };
  sc{ let h=spawn fn():i64{<cc*2}; };
  sc{ let h=spawn fs.get(0); };
  sc{ let h=spawn &add; };
  sc{ let h=spawn w(); };
  sc{ let h=spawn fn(x:i64):i64{<x}; };
  <0
};
TOKE
"${TKC}" --check --diag-json bad.tk >bad.out 2>&1
r=$(python3 - bad.out <<'PY'
import json, sys
ds = []
for l in open(sys.argv[1]):
    try: ds.append(json.loads(l))
    except ValueError: pass
ds = [d for d in ds if d.get("severity") == "error"]
bad = []
if {d["error_code"] for d in ds} != {"E2038"}: bad.append("codes %s" % sorted({d["error_code"] for d in ds}))
want = {2: "sc{..}", 8: "sc{..}", 9: "sc f(x)", 10: "sc f(x)", 11: "delete it", 12: "h()", 13: "no replacement"}
fix = {16: "sc w()", 17: "sc g()", 18: "sc mk(4)()", 19: "sc fn():i64{<cc*2}()", 20: "sc fs.get(0)()",
       21: None, 22: None, 23: None}
got = {}
for d in ds: got.setdefault(d["pos"]["line"], []).append(d)
if sorted(got) != sorted(list(want) + list(fix)): bad.append("lines %s" % sorted(got))
for ln, v in got.items():
    if len(v) != 1: bad.append("line %d: %d reports" % (ln, len(v)))
    d = v[0]
    if d["stage"] != "type_check" or d["expected"] != "sc": bad.append("line %d: %s/%s" % (ln, d["stage"], d["expected"]))
    if ln in want and want[ln] not in d["message"]: bad.append("line %d: message %r" % (ln, d["message"]))
    if d.get("fix") != fix.get(ln): bad.append("line %d: fix %r, want %r" % (ln, d.get("fix"), fix.get(ln)))
print("; ".join(bad) if bad else "OK")
PY
)
[ "$r" = OK ] && pass "E2038 once at the import, 6 calls and 8 spawns, in one run; fixes only where sc X() builds" || fail "bad.tk: $r"

cat > mig.tk <<'TOKE'
m=main;
i=io:std.io;
f=w():i64{<42};
f=main():i64{
  let g=&w;
  let cc=8;
  sc{ let h=spawn &w; io.println("\(h())"); };
  sc{ let h=spawn g; io.println("\(h())"); };
  sc{ let h=spawn fn():i64{<cc*2}; io.println("\(h())"); };
  <0
};
TOKE
"${TKC}" --check --diag-json mig.tk >mig.out 2>&1
python3 - mig.out mig.tk fixed.tk <<'PY'
import json, sys
src = open(sys.argv[2]).read().split("\n")
for l in open(sys.argv[1]):
    try: d = json.loads(l)
    except ValueError: continue
    if d.get("fix"):
        n, c = d["pos"]["line"] - 1, d["pos"]["col"] - 1
        src[n] = src[n][:c] + d["fix"] + src[n][src[n].index(";", c):]
open(sys.argv[3], "w").write("\n".join(src))
PY
if ! grep -q spawn fixed.tk && "${TKC}" --allow-all --out fixed fixed.tk >fixed.err 2>&1 && [ "$(./fixed | tr '\n' ' ')" = "42 42 16 " ]; then
  pass "every fix applied: builds and prints 42 42 16"
else fail "fixed.tk: $(grep spawn fixed.tk | head -1) $(head -c 300 fixed.err) $(./fixed 2>&1 | tr '\n' ' ')"; fi

cat > alias.tk <<'TOKE'
m=main;
i=tk:std.task;
f=main():i64{<tk.scope()};
TOKE
n=$("${TKC}" --check --diag-json alias.tk 2>&1 | grep -c '"error_code":"E2038"')
[ "$n" -eq 2 ] && pass "an alias of another name is recognised" || fail "alias.tk: ${n} E2038, want 2"

mkdir -p u; cat > u/task.tk <<'TOKE'
m=task;
f=scope():i64{<7};
f=result(x:i64):i64{<x+1};
TOKE
cat > u/good.tk <<'TOKE'
m=main;
i=task:task;
i=p:std.process;
i=io:std.io;
t=$bx{cancel:i64};
f=spawn(x:i64):i64{<x*2};
f=other():i64{let task=$bx{cancel:3};<task.cancel};
f=main():i64{
  let q=p.spawn(@("true"));
  let n=mut.0;
  sc{ let y=spawn(4)+1; n=y; };
  io.println("\(task.result(task.scope())) \(other()) \(n)");
  <0
};
TOKE
( cd u && "${TKC}" --emit-interface --check -I . task.tk >/dev/null 2>&1
  "${TKC}" --allow-all -I . --out good good.tk task.tk >good.out 2>&1 && ./good >run.out 2>&1 )
[ "$(cat u/run.out 2>/dev/null)" = "8 3 9" ] && pass "a user module, binding or function of those names is untouched: 8 3 9" \
  || fail "good.tk: $(head -c 400 u/good.out) $(cat u/run.out 2>/dev/null)"

printf 'm=main;\ni=t:std.tasc;\nf=main():i64{<0};\n' > typo.tk
"${TKC}" --check typo.tk >typo.out 2>&1
grep -q '"severity":"error"' typo.out && ! grep -q 'std\.task' typo.out \
  && pass "std.tasc: not offered std.task" || fail "typo.tk: $(head -c 300 typo.out)"

echo ""
echo "C2309: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
