#!/usr/bin/env bash
# C2689_mt_unimported_type_layout.sh -- an `mt` that needs the layout of a type
# whose module the file does not import is E4034 (story 139.15).
#
# THE DEFECT.  138.40/138.58 refuse a FIELD READ on such a value.  Three `mt`
# forms passed --check and built a program with no diagnostic:
#   mt mk.rk(3) {$ok:v v;$err:e 7}       $rk is a sum with variants $ok, $err:
#                                        lowered as a result match, v = address
#   mt mk.scx(3) {$i64:v v;$str:e 7}     the same with type-named variants
#   mt mk.opt(9) {$ok:v v;$err:e mk.usep(e)}   e bound to 0: RT005 in usep
# Lint's re-check relies on --check, so it advised deleting the import that
# makes each of them right (C2687).
#
# Negative control: TKC=<a48914e2's toke> -- the seven "without" cases and
# the nested-match control fail.  "a nested arm binds the same name" is red
# (E4034) on d33336ae, which took the inner binder for a use.
#
# Story: 139.15, 127.763

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2689_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo 'm=a.ty; t=$pt{x:i64;y:i64}; t=$rk{$ok:i64;$err:i64}; t=$scx{$i64:i64;$str:str}; t=$sh{$sq:i64;$ci:i64}; t=$es{$aa:i64;$bb:i64};' > ty.tk
cat > mk.tk <<'TK'
m=a.mk;
i=ty:a.ty;
f=usep(p:$pt):i64{<p.x};
f=rk(v:i64):$rk{if(v>3){<$rk{$err:v}};<$rk{$ok:v}};
f=scx(v:i64):$scx{<$scx{$i64:v}};
f=sh(v:i64):$sh{<$sh{$ci:v}};
f=many(v:i64):@$rk{<@($rk{$err:v})};
f=mp(v:i64):@(i64:$rk){<@(1:$rk{$err:v})};
f=opt(v:i64):i64!$pt{if(v>3){<$pt{x:v;y:v}};<v};
f=okp(v:i64):$pt!i64{<$pt{x:v;y:v}};
f=es(v:i64):i64!$es{if(v>3){<$es{$bb:v}};<v};
f=ec(v:i64):i64!i64{if(v>3){<$err(v*2)};<v};
TK
# build WITH|WITHOUT BODY: the exit code of the program, or the codes that
# stopped its build
build() {
    { echo 'm=main;'; [ "$1" = with ] && echo 'i=ty:a.ty;'; echo 'i=mk:a.mk;'
      printf 'f=main():i64{%s};\n' "$2"; } > main.tk
    rm -f p
    if "${TKC}" ty.tk mk.tk main.tk -o p > out 2>&1; then ./p >/dev/null 2>&1; echo "rc $?"
    else grep -o '"error_code":"[^"]*"' out | cut -d'"' -f4 | tr '\n' ' '; fi
}
both() {   # LABEL BODY RC
    expect "$1, with the import" "$(build with "$2")" "rc $3"
    expect "$1, without" "$(build without "$2")" "E4034 "
}
both "a sum whose variants are \$ok and \$err" '<mt mk.rk(3) {$ok:v v;$err:e 7}' 3
both "a sum whose variants are type names" '<mt mk.scx(3) {$i64:v v;$str:e 7}' 3
both "a sum with its own labels" '<mt mk.sh(5) {$sq:v 1;$ci:v v}' 5
both "a let-bound sum" 'let r=mk.rk(8);<mt r {$ok:v 1;$err:v v}' 8
both "a sum taken from an array" '<mt mk.many(5).get(0) {$ok:v 1;$err:v v}' 5
both "a record \$err payload passed on" '<mt mk.opt(9) {$ok:v v;$err:e mk.usep(e)}' 9
both "a let-bound result's \$err payload" 'let r=mk.opt(9);<mt r {$ok:v v;$err:e mk.usep(e)}' 9
# controls: these need no layout, and stay accepted without the import
expect "control: an \$err payload the arm does not use" "$(build without '<mt mk.opt(9) {$ok:v v;$err:e 4}')" "rc 4"
expect "control: an \$ok record passed on" "$(build without '<mt mk.okp(3) {$ok:v mk.usep(v);$err:e 7}')" "rc 3"
expect "control: a scalar \$err payload" "$(build without '<mt mk.okp(3) {$ok:v 1;$err:e e}')" "rc 1"
expect "control: a field read is reported once" "$(build without '<mt mk.opt(9) {$ok:v v;$err:e e.x}')" "E4034 "
expect "control: a nested match on the payload once" "$(build without '<mt mk.es(9) {$ok:v v;$err:e mt e {$ok:q 1;$err:q 2}}')" "E4034 "
# review: a nested arm that binds the same name does not use the outer payload
expect "control: a nested arm binds the same name" "$(build without '<mt mk.opt(9) {$ok:v v;$err:e (mt mk.ec(5) {$ok:q 1;$err:e e})}')" "rc 10"
expect "control: so does a closure's parameter" "$(build without '<mt mk.opt(9) {$ok:v v;$err:e (fn(e:i64):i64{<e+1})(5)}')" "rc 6"
expect "a nested arm that does use it" "$(build without '<mt mk.opt(9) {$ok:v v;$err:e (mt mk.ec(5) {$ok:q 1;$err:z mk.usep(e)})}')" "E4034 "

# 127.763: an element of an array built here is judged as one a call returned
# (it answered $ok for a stored $err); a map's lookup needs no layout at all.
both "a sum in an array literal" 'let d=@(mk.rk(8));<mt d.get(0) {$ok:v 1;$err:v 5}' 5
both "a sum pushed onto an array" 'let d=mut.@();d=d.push(mk.rk(8));<mt d.get(0) {$ok:v 1;$err:v 5}' 5
both "a let-bound element" 'let d=@(mk.rk(8));let e=d.get(0);<mt e {$ok:v 1;$err:v 5}' 5
same() {   # LABEL BODY RC
    expect "$1, with the import" "$(build with "$2")" "rc $3"
    expect "$1, without" "$(build without "$2")" "rc $3"
}
same "a lookup in a map literal" 'let d=@(1:mk.rk(8));<mt d.get(1) {$ok:v 1;$err:v 5}' 1
same "a miss in a map literal" 'let d=@(1:mk.rk(8));<mt d.get(2) {$ok:v 1;$err:v 5}' 5
same "a lookup in a map a call returned" '<mt mk.mp(8).get(1) {$ok:v 1;$err:v 5}' 1
same "a let-bound lookup" 'let d=mk.mp(8);let e=d.get(1);<mt e {$ok:v 1;$err:v 5}' 1
same "a lookup through an if" 'let d=mk.mp(8);let e=if(d.len>0){d.get(7)}el{d.get(1)};<mt e {$ok:v 1;$err:v 5}' 5
expect "the found sum is matched: needs the import" "$(build without 'let d=mk.mp(8);<mt d.get(1) {$ok:v (mt v{$ok:a 1;$err:b b});$err:v 5}')" "E4034 "

echo "C2689: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
