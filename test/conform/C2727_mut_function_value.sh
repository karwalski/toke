#!/usr/bin/env bash
# C2727_mut_function_value.sh -- a `mut` binding assigned another kind of
# function value is called as the value it holds (story 127.713).
#
# THE DEFECT.  A function value is a closure (its environment) or the address
# of a module function, and a call of a local bound to a literal of either was
# lowered by that literal.  After `let g=mut.&inc; g=fn(n:i64):i64{..};` the
# call jumped into the closure's environment (SIGBUS); the other way round it
# read an environment out of the function's code (SIGSEGV).  A `mut` binding
# that is assigned now takes the path that tests the value it holds.
#
# Negative control: TKC=<main 613fa47e's toke>.
#
# Story: 127.713

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
want() {   # <label> <expected> <statements of main>
    local o rc got
    cat > t.tk <<E
m=t;
i=io:std.io;
t=\$e{c:i64};
f=inc(n:i64):i64{<n+1};
f=dbl(n:i64):i64{<n*2};
f=fi(x:f64):f64{<x+1.0};
f=fl(n:i64):i64!\$e{if(n>2){<\$e{c:n}};<n};
f=hi():\$str{<"hi"};
f=main():i64{$3;<0};
E
    for o in -O0 -O2; do
        rm -f prog
        if "${TKC}" --allow-all "${o}" t.tk --out prog > c.out 2>&1; then
            got="$(./prog 2>&1; echo "rc=$?")"
        else got="build: $(grep '"error"' c.out | head -c 300)"; fi
        if [ "${got}" = "$2
rc=0" ]; then echo "PASS $1 ${o}"; PASS=$((PASS + 1))
        else echo "FAIL $1 ${o}: ${got}"; FAIL=$((FAIL + 1)); fi
    done
}
want "a function, then a closure" 6 \
    'let g=mut.&inc;g=fn(n:i64):i64{<n*2};io.println("\(g(3))")'
want "a closure, then a function" "6 4" \
    'let g=mut.fn(n:i64):i64{<n*2};let a=g(3);g=&inc;io.println("\(a) \(g(3))")'
want "assigned on one path only" "4 6" \
    'let g=mut.&inc;let h=mut.&inc;if(1<2){h=fn(n:i64):i64{<n*2}}el{g=&dbl};io.println("\(g(3)) \(h(3))")'
want "a capture, a copy and back" "15 15 4" \
    'let g=mut.&inc;let k=5;g=fn(n:i64):i64{<n*k};let a=g(3);let h=g;g=&inc;io.println("\(a) \(h(3)) \(g(3))")'
want "by turns in a loop" "4 3 4 5 " \
    'let s=mut."";let g=mut.&inc;lp(let i=0;i<4;i=i+1){s="\(s)\(g(3)) ";if(i==1){g=&inc};let k=i;g=fn(n:i64):i64{<n+k}};io.println(s)'
want "f64" 3 \
    'let g=mut.&fi;g=fn(x:f64):f64{<x*2.0};io.println("\(g(1.5))")'
want "str" "hi yo" \
    'let g=mut.&hi;let a=g();g=fn():$str{<"yo"};io.println("\(a) \(g())")'
want "fallible" "2 9 3 7" \
    'let g=mut.&fl;let a=mt g(2){$ok:v v;$err:e e.c};let b=mt g(9){$ok:v 0;$err:e e.c};g=fn(n:i64):i64!$e{if(n>5){<$e{c:n}};<n+1};io.println("\(a) \(b) \(mt g(2){$ok:v v;$err:e 0}) \(mt g(7){$ok:v 0;$err:e e.c})")'
want "never assigned" "4 6" \
    'let g=mut.&inc;let h=mut.fn(n:i64):i64{<n*2};io.println("\(g(3)) \(h(3))")'
echo
echo "C2727_mut_function_value: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
