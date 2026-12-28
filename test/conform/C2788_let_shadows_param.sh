#!/usr/bin/env bash
# C2788_let_shadows_param.sh — a binding that shadows a parameter has its own
# type, and a parameter that shadows its function is what a call names
# (127.751, 127.750).
#
# THE FAULTS.  The checker gave every use of a parameter's name the parameter's
#   type, so `f=g(v:i64)..{if(c){let v="x";v.len}}` was E4036, and a bool that
#   shadowed a str was printed as a str (E9003).  The emitter took `<go(n)` in
#   go for a self tail call though `go` was its own function-typed parameter.
# WHAT IS ASSERTED.  Exact output at -O0 and -O2 for a let, a loop variable and
#   a closure parameter over parameters of other types, with the parameter read
#   again after the block; and that a misuse of the inner binding is refused.
#
# Story: 127.750, 127.751
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_shparam_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
t=$r{n:i64;s:$str};
f=a(v:i64):i64{if(v>0){let v="txt";io.println("a \(v) \(v.len)")};io.println("a \(v+1)");<0};
f=b(v:$str):i64{if(v.len>0){let v=true;io.println("b \(v)")};io.println("b \(v) \(v.len)");<0};
f=c(v:$str):i64{if(v.len>0){let v=2.5;io.println("c \(v+0.25)")};io.println("c \(v)");<0};
f=d(v:i64):i64{if(v>0){let v=@("x";"yy");io.println("d \(v.get(1)) \(v.len)")};io.println("d \(v)");<0};
f=e(v:@($str)):i64{if(v.len>0){let v=$r{n:7;s:"in"};io.println("e \(v.n) \(v.s)")};io.println("e \(v.get(0))");<0};
f=g(v:$r):i64{if(v.n>0){let v=@(4;5);io.println("g \(v.get(1)+1)")};io.println("g \(v.n) \(v.s)");<0};
f=h(v:$str):i64{lp(let v=0;v<2;v=v+1){io.println("h \(v*10)")};io.println("h \(v)");<0};
f=k(v:$str):i64{let q=fn(v:i64):i64{<v*2};io.println("k \(q(21)) \(v)");<0};
f=l(v:i64):i64{let v="same";io.println("l \(v) \(v.len)");<0};
f=go(go:(i64):i64;n:i64):i64{<go(n)};
f=same(same:(i64):i64):i64{<same(5)};
f=main():i64{
  let z=mut.0;
  z=a(1);z=b("str");z=c("str");z=d(1);z=e(@("out"));z=g($r{n:3;s:"rec"});z=h("str");z=k("str");z=l(1);
  io.println("go \(go(fn(x:i64):i64{<x+1};5)) \(same(fn(x:i64):i64{<x*3}))");
  <z
};
TOKE
want='a txt 3
a 2
b true
b str 3
c 2.75
c str
d yy 2
d 1
e 7 in
e out
g 6
g 3 rec
h 0
h 10
h str
k 42 str
l same 4
go 6 15'
for o in -O0 -O2; do
    if "${TKC}" ${o} --out p${o} p.tk > b.log 2>&1; then
        got="$(./p${o} 2>&1)"; rc=$?
        if [ "${rc}" -eq 0 ] && [ "${got}" = "${want}" ]; then ok "${o}: exact output"
        else bad "${o}: rc=${rc}, output differs:"; diff <(printf '%s\n' "${want}") <(printf '%s\n' "${got}") | head -8 | sed 's/^/        /'; fi
    else bad "${o}: p.tk did not build"; grep -v '"warning"' b.log | head -3 | cut -c1-250 | sed 's/^/        /'; fi
done

refused() {  # $1 label, $2 code; source on stdin
    cat > r.tk
    "${TKC}" --check r.tk > r.log 2>&1
    if grep -q "\"error_code\":\"$2\"" r.log; then ok "$1 is $2"
    else bad "$1 is not $2"; fi
}
refused "adding 1 to a str let over an i64 parameter" E4031 <<'TOKE'
m=r;
f=a(v:i64):i64{if(v>0){let v="x";<v+1};<v};
f=main():i64{<a(1)};
TOKE
refused "indexing an i64 let over an array parameter" E4031 <<'TOKE'
m=r;
f=a(v:@(i64)):i64{if(v.len>0){let v=5;<v.get(0)};<0};
f=main():i64{<a(@(1))};
TOKE

echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
