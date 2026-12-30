#!/usr/bin/env bash
# C2801_match_on_array_element.sh -- `mt xs.get(i){$ok:v ..;$err:e ..}` takes $ok
# for an element that is 0.
#
# THE DEFECT.  semantics.md 10 says such a match tests the lookup, not the
# element.  The emitter tested the element, so 0 and 0.0 took $err: `mt
# xs.get(1){$ok:v v;$err:e 0-1}` of @(4;0) was -1, in place, through a `let` and
# through both branches of an `if`.  A `.get` past the end stops with RT003, so
# an array's match never has a miss to report; a map's still does.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.773
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2801"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
cat > p.tk <<'TOKE'
m=a;i=io:std.io;t=$pt{x:i64;v:@(i64)};
f=mk():@(i64){<@(0;3)};
f=p(xs:@(i64);i:i64):i64{<mt xs.get(i){$ok:v v;$err:e 0-1}};
f=q(xs:@(f64)):f64{<mt xs.get(0){$ok:v v;$err:e 9.5}};
f=nar(xs:@(u8)):u8{<mt xs.get(0){$ok:v v;$err:e 9 as u8}};
f=main():i64{let xs=@(4;0);let fs=@(0.0;1.5);let pp=$pt{x:1;v:@(0;1)};let nn=@(@(0;1);@(2));
let b=xs.get(1);let c=if(xs.len>1){xs.get(1)}el{xs.get(0)};
io.println("1 \(mt xs.get(1){$ok:v v;$err:e 0-1}) \(mt b{$ok:v v;$err:e 0-1}) \(mt c{$ok:v v;$err:e 0-1})");
io.println("2 \(p(xs;1)) \(p(xs;0)) \(q(fs))");
io.println("3 \(mt pp.v.get(0){$ok:v v;$err:e 0-1}) \(mt mk().get(0){$ok:v v;$err:e 0-1}) \(mt nn.get(0).get(0){$ok:v v;$err:e 0-1})");
let g=mut.@();g=g.push(0);io.println("4 \(mt g.get(0){$ok:v v+1;$err:e 0-1})");
let d=@("k":0);io.println("5 \(mt d.get("k"){$ok:v v;$err:e 0-1}) \(mt d.get("z"){$ok:v v;$err:e 0-1})");
io.println("6 \(nar(@(0 as u8)))");
let dd=@(@("k":0));io.println("7 \(mt dd.get(0).get("k"){$ok:v v;$err:e 0-1}) \(mt dd.get(0).get("z"){$ok:v v;$err:e 0-1})");
<0};
TOKE
cat > want <<'WANT'
1 0 0 0
2 0 4 0
3 0 0 0
4 1
5 0 -1
6 0
7 0 -1
WANT
for o in -O0 -O2; do
    if "${TKC}" ${o} p.tk --out p.bin > p.log 2>&1; then ./p.bin > got 2>&1; else head -c 400 p.log > got; fi
    if cmp -s got want; then echo "  PASS: exact output ${o}"; PASS=$((PASS + 1))
    else echo "  FAIL: exact output ${o}"; diff want got; FAIL=$((FAIL + 1)); fi
done
printf '%s' 'm=e;i=io:std.io;f=main():i64{let xs=@(4;0);io.println("\(mt xs.get(7){$ok:v v;$err:e 0-1})");<0};' > e.tk
"${TKC}" e.tk --out e.bin > e.log 2>&1 && ./e.bin > got 2>&1
if [ $? -ne 0 ] && grep RT003 got > /dev/null; then echo "  PASS: past the end is RT003"; PASS=$((PASS + 1))
else echo "  FAIL: past the end is RT003"; head -c 400 e.log; cat got; FAIL=$((FAIL + 1)); fi
echo "C2801: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
