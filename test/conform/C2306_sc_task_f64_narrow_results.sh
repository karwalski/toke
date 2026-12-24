#!/usr/bin/env bash
# C2306_sc_task_f64_narrow_results.sh — the result of an f64, a narrow int
# and a str task crosses the pool as a defined i64 and is read back with the
# function's own type (stories 127.549, 127.572).
#
# THE DEFECT (127.549, in std.task, which 127.572 withdrew): the pool thread
# stored the integer return register of a function that returns in d0/xmm0,
# so an f64 result was lost on every target, and a narrow int's upper bits
# were whatever the callee left.
#
# The adapter widens as the 127.548 combinator adapters do: the bits of a
# double, sext of a signed narrow int, zext of an unsigned one; a str is the
# pointer it is.  `h()` converts back.
#
# WHAT THIS CHECKS:
#   1. IR (host and x86_64): the adapter of the f64 task calls the thunk
#      `fastcc double` and bitcasts it to i64; the i32 one sexts, the u16 one
#      zexts; the str one calls `fastcc i64` and returns it;
#   2. runs, on a worker and inline: 1.5, -5, 65000, hello and a closure's
#      0.25, each printed with its own type.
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2306_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2306: f64 / narrow int / str task results through the C-ABI adapter (127.549, 127.572)"
echo "-------------------------------------------------------------------------------"

cat > ir.tk <<'TOKE'
m=p;
f=half():f64{<1.5};
f=n32():i32{<-5};
f=u16v():u16{<65000};
f=nm():str{<"hello"};
f=main():i64{
  sc{
    let a=sc half();
    let b=sc n32();
    let c=sc u16v();
    let d=sc nm()
  };
  <0
};
TOKE

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
f=half():f64{<1.5};
f=n32():i32{<-5};
f=u16v():u16{<65000};
f=nm():str{<"hello"};
f=main():i64{
  sc{
    let a=sc half();
    let b=sc n32();
    let c=sc u16v();
    let d=sc nm();
    let e=sc fn():f64{<0.25}();
    io.println("\(a()) \(b()) \(c()) \(d()) \(e())")
  };
  <0
};
TOKE

check_ir() {   # $1 = .ll
  python3 - "$1" <<'PY'
import re, sys
ir = open(sys.argv[1]).read()
bad = []
calls = re.findall(r"call i64 @tk_sc_start\(([^)]*)\)", ir)
if len(calls) != 4:
    bad.append("expected 4 tk_sc_start calls, found %d" % len(calls))
want = {"half": ("double", r"bitcast double %c\w+ to i64"),
        "n32": ("i32", r"sext i32 %c\w+ to i64"),
        "u16v": ("i16", r"zext i16 %c\w+ to i64"),
        "nm": ("i64", r"ret i64 %c\w+")}
seen = set()
for cargs in calls:
    a = [x.strip().split()[-1] for x in cargs.split(",")]
    if len(a) != 4: bad.append("call with %d args" % len(a)); continue
    m = re.search(re.escape(a[1]) + r" = ptrtoint i64 \(i64\)\* @(__tk_fvc_\w+) to i64", ir)
    box = re.search(re.escape(a[2]) + r" = add i64 (%\w+), 17", ir)
    box = box and re.search(re.escape(box.group(1)) + r" = ptrtoint i8\* (%\w+) to i64", ir)
    f = box and re.search(re.escape(box.group(1)) + r" = call i8\* @malloc.*?@(__tk_sct_\d+) to i64", ir, re.S)
    f = f and re.search(r"^define internal fastcc \S+ @" + f.group(1) + r"\([^}]*?call fastcc \S+ @p_(\w+)\(", ir, re.M)
    if not m or not f: bad.append("call args are not (adapter, thunk)"); continue
    fn = f.group(1); seen.add(fn)
    d = re.search(r"^define ([^\n]*?) @" + m.group(1) + r"\(i64 %fv\)[^{\n]*\{(.*?)^\}", ir, re.M | re.S)
    if not d: bad.append("adapter for %s not defined (i64 %%fv)" % fn); continue
    head, body = d.groups()
    if "fastcc" in head: bad.append("adapter for %s is fastcc" % fn)
    rty, widen = want[fn]
    if not re.search(r"call fastcc %s %%\w+\(" % re.escape(rty), body):
        bad.append("adapter for %s does not call the thunk fastcc %s" % (fn, rty))
    if len(re.findall(widen, body)) < 2:
        bad.append("adapter for %s does not widen with %r on both branches" % (fn, widen))
if seen != set(want): bad.append("functions handed over: %s" % sorted(seen))
print("\n".join(bad) if bad else "OK")
PY
}

if "${TKC}" --emit-llvm --out host.ll ir.tk >host.err 2>&1; then
  r=$(check_ir host.ll); [ "$r" = OK ] && pass "host IR: f64 bitcast, i32 sext, u16 zext, str as i64" || fail "host IR: $r"
else fail "emit-llvm (host) failed: $(head -c 300 host.err)"; fi

if "${TKC}" --target x86_64-unknown-linux-gnu --emit-llvm --out x86.ll ir.tk >x86.err 2>&1; then
  r=$(check_ir x86.ll); [ "$r" = OK ] && pass "x86_64 IR: f64 bitcast, i32 sext, u16 zext, str as i64" || fail "x86_64 IR: $r"
else fail "emit-llvm (x86_64) failed: $(head -c 300 x86.err)"; fi

if "${TKC}" --allow-all --out p p.tk >build.err 2>&1; then
  out=$(./p 2>&1); rc=$?; in=$(TK_SC_WORKERS=0 ./p 2>&1)
  want="1.5 -5 65000 hello 0.25"
  [ "$rc" -eq 0 ] && [ "$out" = "$want" ] && [ "$in" = "$want" ] && pass "runs: $want" || fail "runs: rc=$rc out=$out inline=$in (want $want)"
else fail "build failed: $(head -c 300 build.err)"; fi

echo ""
echo "C2306: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
