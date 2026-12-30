#!/usr/bin/env bash
# C2305_sc_task_bool_c_adapter.sh — the result of a bool task reaches the pool
# thread through a C-ABI adapter that returns a well-defined i64 (stories
# 127.549, 127.572).
#
# THE DEFECT (127.549, in std.task, which 127.572 withdrew): the pool thread
# ran a toke bool function as `int64_t (*)(void)`.  Such a function is
# `define fastcc i1`, and x86-64 defines only bit 0 of the i1 return
# register, so the result read undefined upper bits on linux/amd64.  arm64
# happens to clear the register, so this Mac reads the IR for the x86-64 half.
#
# `sc pos()` hands tk_sc_start(scope, adapter, thunk, flags).  The adapter,
# `define internal i64 @__tk_fvc_<key>(i64 %fv)`, is C convention, calls the
# thunk as a toke call does (fastcc) and zero-extends the i1.
#
# WHAT THIS CHECKS (host IR, and IR for --target x86_64-unknown-linux-gnu):
#   1. tk_sc_start is declared (i64, i64, i64, i64) and called once with 4 args;
#   2. its 2nd argument is `ptrtoint i64 (i64)* @__tk_fvc_*`;
#   3. the adapter is not fastcc, returns i64, takes (i64 %fv), calls the
#      thunk `fastcc i1` and zexts the result on both of its branches; the
#      thunk is `fastcc i1` and calls `@p_pos` with that type;
#   4. the program runs on the host and reads true and false, on a worker and
#      inline (TK_SC_WORKERS=0).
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2305_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2305: a bool task goes through a C-ABI i64 adapter (127.549, 127.572)"
echo "---------------------------------------------------------------------"

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
f=pos():bool{<3>0};
f=neg():bool{<3<0};
f=main():i64{
  sc{
    let a=sc pos();
    let b=sc neg();
    io.println("\(a()) \(b())")
  };
  <0
};
TOKE

cat > ir.tk <<'TOKE'
m=p;
f=pos():bool{<3>0};
f=main():i64{
  let r=mut.false;
  sc{let a=sc pos();r=a()};
  <if(r){1}el{0}
};
TOKE

check_ir() {   # $1 = .ll
  python3 - "$1" <<'PY'
import re, sys
ir = open(sys.argv[1]).read()
bad = []
if "declare i64 @tk_sc_start(i64, i64, i64, i64)" not in ir:
    bad.append("tk_sc_start not declared (i64, i64, i64, i64)")
calls = re.findall(r"call i64 @tk_sc_start\(([^)]*)\)", ir)
if len(calls) != 1:
    bad.append("expected one tk_sc_start call, found %d" % len(calls))
else:
    args = [a.strip() for a in calls[0].split(",")]
    if len(args) != 4:
        bad.append("tk_sc_start called with %d args" % len(args))
    else:
        reg = args[1].split()[-1]
        m = re.search(re.escape(reg) + r" = ptrtoint (.*?) to i64", ir)
        if not m:
            bad.append("2nd argument %s is not a ptrtoint" % reg)
        elif not re.fullmatch(r"i64 \(i64\)\* @__tk_fvc_\w+", m.group(1)):
            bad.append("2nd argument is %r, not a C-ABI adapter" % m.group(1))
        else:
            sym = m.group(1).split("@")[1]
            d = re.search(r"^define ([^\n]*?) @" + sym + r"\(([^\n]*?)\)[^{\n]*\{(.*?)^\}", ir, re.M | re.S)
            if not d:
                bad.append("adapter %s not defined" % sym)
            else:
                head, params, body = d.groups()
                if "fastcc" in head: bad.append("adapter is fastcc: " + head)
                if not head.endswith("i64"): bad.append("adapter does not return i64: " + head)
                if params != "i64 %fv": bad.append("adapter params: " + params)
                if not re.search(r"call fastcc i1 %\w+\(", body):
                    bad.append("adapter does not call the thunk fastcc i1")
                if len(re.findall(r"zext i1 %\w+ to i64", body)) < 2:
                    bad.append("adapter does not zext the i1 on both branches")
        if not re.search(r"^define internal fastcc i1 @__tk_sct_0\(i8\* %__env\)[^}]*call fastcc i1 @p_pos\(\)", ir, re.M):
            bad.append("the thunk is not a fastcc i1 call of @p_pos")
print("\n".join(bad) if bad else "OK")
PY
}

if "${TKC}" --emit-llvm --out host.ll ir.tk >host.err 2>&1; then
  r=$(check_ir host.ll); [ "$r" = OK ] && pass "host IR: sc pos() gets a C-ABI zext adapter" || fail "host IR: $r"
else fail "emit-llvm (host) failed: $(head -c 300 host.err)"; fi

if "${TKC}" --target x86_64-unknown-linux-gnu --emit-llvm --out x86.ll ir.tk >x86.err 2>&1; then
  r=$(check_ir x86.ll); [ "$r" = OK ] && pass "x86_64 IR: sc pos() gets a C-ABI zext adapter" || fail "x86_64 IR: $r"
else fail "emit-llvm (x86_64) failed: $(head -c 300 x86.err)"; fi

if "${TKC}" --allow-all --out p p.tk >build.err 2>&1; then
  out=$(./p 2>&1); rc=$?; in=$(TK_SC_WORKERS=0 ./p 2>&1)
  [ "$rc" -eq 0 ] && [ "$out" = "true false" ] && [ "$in" = "$out" ] && pass "runs: bool tasks read true false" || fail "runs: rc=$rc out=$out inline=$in"
else fail "build failed: $(head -c 300 build.err)"; fi

echo ""
echo "C2305: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
