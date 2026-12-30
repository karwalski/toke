#!/usr/bin/env bash
# C2799_f64_of_another_modules_arrays.sh -- an f64 out of an array or map another
# module's function returned is read as an f64.
#
# THE DEFECT.  `l.fl().get(1)+1.0` printed 4.61281e+18, and `let q=l.fl().get(i)`
# the element's bits: the checker left the value untyped and the emitter took it
# for an integer.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.767
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2799"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
cat > lib.tk <<'TOKE'
m=lib;
f=fl():@(f64){<@(1.5;2.5)};
f=ffl():@(@(f64)){<@(@(1.5;2.5);@(3.5))};
f=mf():@($str:f64){<@("k":2.5)};
TOKE
cat > one.tk <<'TOKE'
m=main;i=io:std.io;i=l:lib;
f=main():i64{
io.println("1 \(l.fl().get(1)+1.0)");
let v=mut.0;v=l.fl();io.println("2 \(v.get(1))");
let w=mut.@();w=w+l.fl();io.println("3 \(w.get(1))");
io.println("4 \(l.ffl().get(0).get(1))");
let u=l.fl();io.println("5 \(u.get(1)) \(u.get(0)+u.get(1))");
io.println("6 \(l.fl().get(0)*2.0) \(l.mf().getor("k";0.0))");
let z=l.ffl();io.println("7 \(z.get(0).get(1)+1.0)");
lp(let i=0;i<2;i=i+1){let q=l.fl().get(i);io.println("8 \(q) \(q+1.0)")};
io.println("9 \(if(l.fl().get(1)>2.0){"gt"}el{"le"})");
<0};
TOKE
cat > two.tk <<'TOKE'
m=main;i=io:std.io;i=l:lib;
f=g(c:i64):i64{let v=mut.0;if(c>0){v=l.fl()};if(c>0){io.println("a \(v.get(1)) \(v.len)")}el{io.println("none")};<0};
f=h():f64{let s=mut.0.0;let v=l.fl();lp(let i=0;i<v.len;i=i+1){s=s+l.fl().get(i)};<s};
f=k():f64{<l.fl().get(1)};
f=main():i64{g(1);g(0);io.println("\(h()) \(k())");let a=if(h()>1.0){l.fl().get(0)}el{0.5};io.println("\(a)");
let m=l.fl().map(fn(x:f64):f64{<x*2.0});io.println("\(m.get(0))");
let x=mt l.mf().get("k"){$ok:v v+1.0;$err:e 0.0};io.println("\(x)");<0};
TOKE
cat > one.want <<'WANT'
1 3.5
2 2.5
3 2.5
4 2.5
5 2.5 4
6 3 2.5
7 3.5
8 1.5 2.5
8 2.5 3.5
9 gt
WANT
cat > two.want <<'WANT'
a 2.5 2
none
4 2.5
1.5
3
3.5
WANT
for p in one two; do for o in -O0 -O2; do
    if "${TKC}" ${o} lib.tk ${p}.tk --out p.bin > p.log 2>&1; then ./p.bin > p.out 2>&1; else head -c 400 p.log > p.out; fi
    if cmp -s p.out ${p}.want; then echo "  PASS: ${p} ${o}"; PASS=$((PASS + 1))
    else echo "  FAIL: ${p} ${o}"; diff ${p}.want p.out | head -12; FAIL=$((FAIL + 1)); fi
done; done
echo "C2799: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
