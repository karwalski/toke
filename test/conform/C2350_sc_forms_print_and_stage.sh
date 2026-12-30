#!/usr/bin/env bash
# C2350_sc_forms_print_and_stage.sh — the ADR-0017 `sc` forms as the parser
# reads them (story 127.569, stage S2): every printer renders them, they
# type-check (127.570, stage S3), and they build and run (127.571, stage S4).
#
# THE CHANGE.  `sc` followed by '{' opens a block; `sc` followed by anything
# else is a task expression NODE_SC_TASK_EXPR (`sc f(x)`), and `sc():T` /
# `sc():T!E` is the handle type NODE_SC_TYPE, in a type position or as a
# typed-empty literal element.  Both kinds are appended to NodeKind, so the
# .tkir format moves to 1.3.
#
# HISTORY.  Until 127.571 a build of these forms stopped with E9036 ("not yet
# implemented") at each one, and check 6 asserted that.  The lowering has
# landed, so check 6 now asserts that the same program builds without a
# diagnostic and returns its result.  C2482-C2485 test the lowering itself.
#
# WHAT THIS CHECKS:
#   1. --dump-ast: exit 0, SC_TASK_EXPR and SC_TYPE nodes, the counts expected;
#   2. --fmt: the canonical text below, which reparses, and is a fixed point;
#   3. --python-view: task(...), Task[int], Task[Result[int, oops]];
#   4. --lint: does not crash (exit 0 or 1, every line a JSON record);
#   5. --check: clean, exit 0 (127.570: the checker accepts the forms);
#   6. build: no error, and the program exits with its result (2+3+2 = 7).
#
# Negative control: on main 0c36c323 every check but --lint fails (sc w(1) is
# E2002); on fddf326b (127.569, before the checker) checks 5 and 6 fail;
# on ebde33c0 (127.570, before the lowering) check 6 fails with E9036.
#
# Story: 127.569, 127.570, 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2350_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2350: sc task expression and sc():T handle type -- printers, check, build (127.569)"
echo "-------------------------------------------------------------------------------------"

cat > p.tk <<'TOKE'
m=p;
t=$oops{code:i64};
f=w(x:i64):i64{<x+1};
f=v(x:i64):i64!$oops{<x};
f=main():i64{
  let total=mut.0;
  sc{
    let h=sc w(1);
    let k:sc():i64!$oops=sc v(2);
    let hs=mut.@(sc():i64);
    let m=@($str:sc():i64);
    hs=hs.append(sc fn():i64{<3}());
    sc w(4);
    let kv=mt k() {$ok:x x;$err:e 0};
    total=total+h()+hs.get(0)()+kv;
  };
  <total
};
TOKE

# 1. --dump-ast
"${TKC}" --dump-ast p.tk >ast.json 2>ast.err
rc=$?
nt=$(grep -c '"kind": "SC_TASK_EXPR"' ast.json)
ny=$(grep -c '"kind": "SC_TYPE"' ast.json)
if [ "${rc}" -eq 0 ] && [ "${nt}" -eq 4 ] && [ "${ny}" -eq 3 ] && [ ! -s ast.err ]; then
  pass "--dump-ast: 4 SC_TASK_EXPR, 3 SC_TYPE"
else fail "--dump-ast: rc=${rc} tasks=${nt} types=${ny} $(head -c 300 ast.err)"; fi

# 2. --fmt (131.157: the optional `;` before `}` and after the last
#    declaration is kept where p.tk writes it -- --fmt changes layout, not tokens)
cat > fmt.want <<'TOKE'
m=p;
t=$oops{
  code:i64
};

f=w(x:i64):i64 {
  <x+1
};

f=v(x:i64):i64!$oops {
  <x
};

f=main():i64 {
  let total=mut.0;
  sc {
    let h=sc w(1);
    let k:sc():i64!$oops=sc v(2);
    let hs=mut.@(sc():i64);
    let m=@($str:sc():i64);
    hs=hs.append(sc fn():i64{
  <3
}());
    sc w(4);
    let kv=mt k() {$ok:x x; $err:e 0};
    total=total+h()+hs.get(0)()+kv;
  };
  <total
};
TOKE
"${TKC}" --fmt p.tk >fmt.out 2>fmt.err
cp fmt.out f.tk
"${TKC}" --dump-ast f.tk >/dev/null 2>&1; frc=$?
"${TKC}" --fmt f.tk >fmt2.out 2>/dev/null
if diff -u fmt.want fmt.out >fmt.diff && [ "${frc}" -eq 0 ] && cmp -s fmt.out fmt2.out; then
  pass "--fmt: canonical sc forms, reparses, fixed point"
else fail "--fmt: reparse rc=${frc}; $(head -c 600 fmt.diff)"; fi

# 3. --python-view
"${TKC}" --python-view p.tk >py.out 2>py.err
rc=$?
if [ "${rc}" -eq 0 ] && grep -q 'h = task(w(1))' py.out &&
   grep -q 'k: Task\[Result\[int, oops\]\] = task(v(2))' py.out &&
   grep -q 'hs = \[Task\[int\]\]  # mut' py.out && grep -q 'm = {str: Task\[int\]}' py.out &&
   grep -q '^        task(w(4))$' py.out; then
  pass "--python-view: task(..), Task[T], Task[Result[T, E]]"
else fail "--python-view: rc=${rc} $(grep -n 'task\|Task' py.out | head -c 400)"; fi

# 4. --lint
"${TKC}" --lint --diag-json p.tk >lint.out 2>&1
rc=$?
nonjson=$(grep -vc '^{' lint.out)
if { [ "${rc}" -eq 0 ] || [ "${rc}" -eq 1 ]; } && [ "${nonjson}" -eq 0 ]; then
  pass "--lint: exit ${rc}, structured output only"
else fail "--lint: rc=${rc}, ${nonjson} non-JSON lines: $(head -c 300 lint.out)"; fi

# 5. --check
"${TKC}" --check --diag-json p.tk >chk.out 2>&1
rc=$?
if [ "${rc}" -eq 0 ] && [ ! -s chk.out ]; then
  pass "--check: the checker accepts every form, exit 0, no diagnostics (127.570)"
else fail "--check: rc=${rc} $(head -c 400 chk.out)"; fi

# 6. build and run
"${TKC}" --diag-json p.tk -o p.bin >bld.out 2>&1
rc=$?
if [ "${rc}" -eq 0 ] && ! grep -q '"severity":"error"' bld.out; then
  ./p.bin >run.out 2>&1; rrc=$?
  if [ "${rrc}" -eq 7 ]; then pass "build: every form compiles, and the program returns 7 (127.571)"
  else fail "run: rc=${rrc}, want 7; $(head -c 300 run.out)"; fi
else fail "build: rc=${rc} $(head -c 400 bld.out)"; fi

echo ""
echo "C2350: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
