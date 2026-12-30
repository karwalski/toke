#!/usr/bin/env bash
# C2307_sc_task_closure_lifetime.sh — a closure called by a task is called as
# a closure on the pool thread, and the task holds a reference to its
# environment until it has run (stories 127.549, 127.572).
#
# THE DEFECT (127.549, in std.task, which 127.572 withdrew): a closure value
# is its env box + 1 (124.0c), and the pool thread jumped to it as if it were
# a function address; and nothing tied a closure's lifetime to a task that
# runs after the starting statement, on another thread.
#
# The task OWNS its thunk, and the thunk one reference to each function value
# its call uses (its count of function-valued operands, the word after the
# reference count).  A literal, or a call returning a closure, is handed over
# owned; a closure-bound local or a parameter is retained at the start.
# task.c releases the thunk once the call has returned; C2308 checks that
# half in C.
#
# WHAT THIS CHECKS:
#   1. IR: both thunks count one function-valued operand; the closure literal
#      is not released by the starting thread; the closure-bound local is
#      retained before tk_sc_start;
#   2. runs, on workers and inline: literal, capturing literal, closure-bound
#      local (twice, then still callable here), a closure parameter started
#      in a function that returns, a closure returned by a function, a local
#      rebound while its old closure's task may still be queued, and 300
#      capturing closure tasks over three blocks.
#
# Negative control: d33336ae stops at E9036 (`sc` is not lowered there).
#
# Story: 127.549, moved from task.spawn to `sc` by 127.572
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2307_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2307: closures run by sc tasks: called as closures, kept alive by the task (127.549, 127.572)"
echo "----------------------------------------------------------------------------------------"

cat > ir.tk <<'TOKE'
m=q;
f=main():i64{
  let k=4;
  let cl=fn():bool{<k>2};
  sc{
    let a=sc fn():i64{<k+1}();
    let b=sc cl()
  };
  <0
};
TOKE

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
f=mk(k:i64):():i64{<fn():i64{<k*3}};
f=viaparam(g:():bool):bool{let r=mut.true;sc{let h=sc g();r=h()};<r};
f=batch(base:i64):i64{
  let tot=mut.0;
  sc{
    let hs=mut.@(sc():i64);
    lp(let i=0;i<100;i=i+1){
      let v=base+i;
      hs=hs.append(sc fn():i64{<v*2}())
    };
    lp(let i=0;i<100;i=i+1){tot=tot+hs.get(i)()}
  };
  <tot
};
f=main():i64{
  let k=7;
  let cl=fn():bool{<k>5};
  sc{
    let a=sc fn():i64{<41}();
    let b=sc fn():i64{<k+1}();
    let c=sc cl();
    let d=sc cl();
    let gf=mk(10);
    let g=sc gf();
    let m=mut.mk(1);
    let h=sc m();
    m=mk(2);
    let j=sc m();
    m=mk(3);
    io.println("\(a()) \(b()) \(c()) \(d()) \(viaparam(fn():bool{<k<5})) \(g()) \(h()) \(j()) \(m()) \(cl())")
  };
  io.println("\(batch(0)+batch(1000)+batch(2000))");
  <0
};
TOKE

if "${TKC}" --emit-llvm --out ir.ll ir.tk >emit.err 2>&1; then
  r=$(python3 - ir.ll <<'PY'
import re, sys
ir = open(sys.argv[1]).read()
main = re.search(r"^define [^\n]*@tk_main\([^\n]*\{(.*?)^\}", ir, re.M | re.S)
bad = []
if not main: bad.append("no tk_main")
else:
    body = main.group(1)
    parts = body.split("call i64 @tk_sc_start(")
    if len(parts) != 3: bad.append("expected 2 tk_sc_start calls, found %d" % (len(parts) - 1))
    else:
        for i, what in ((0, "literal"), (1, "local")):
            if not re.search(r"store i64 1, i64\* %t\d+ ; function-valued operands", parts[i]):
                bad.append("the %s's thunk does not count one function value" % what)
        lit = re.findall(r"(%t\d+) = ptrtoint i8\* %t\d+ to i64\n[^\n]*; 127\.571 task thunk", parts[0])
        if len(lit) != 1: bad.append("the literal's closure box is not the thunk's operand")
        elif "@tk_clos_release(i64 " + lit[0] + ")" in body:
            bad.append("the starting thread releases the literal it handed to the task")
        if "call void @tk_clos_retain" not in parts[1]:
            bad.append("the closure-bound local is not retained for the task")
print("\n".join(bad) if bad else "OK")
PY
)
  [ "$r" = OK ] && pass "IR: literal handed over owned, local retained for the task" || fail "IR: $r"
else fail "emit-llvm failed: $(head -c 300 emit.err)"; fi

if "${TKC}" --allow-all --out p p.tk >build.err 2>&1; then
  out=$(./p 2>&1); rc=$?; in=$(TK_SC_WORKERS=0 ./p 2>&1)
  want=$'41 8 true true false 30 3 6 9 true\n629700'
  [ "$rc" -eq 0 ] && [ "$out" = "$want" ] && [ "$in" = "$want" ] && pass "runs: literal, capture, local x2, param, returned, rebound, 300 tasks" || fail "runs: rc=$rc out=$(echo $out) inline=$(echo $in)"
else fail "build failed: $(head -c 300 build.err)"; fi

echo ""
echo "C2307: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
