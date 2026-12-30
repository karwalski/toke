#!/usr/bin/env bash
# C2802_one_expression_order_and_refs.sh -- an interpolation is one expression; arrays, maps,
# records and sums have no order; `&alias.f` is the other module's function.
#
# THE DEFECTS, all after a clean --check:
#   127.708  "\(k;x)" printed k and dropped the rest, x undeclared or not;
#            "\()" printed nothing.
#   127.698  `@(1;2)<@(1;3)` compared addresses; `==` of two equal maps was false.
#   127.729  `&lib.one` was E3011 unless this module declared a `one` too.
#   127.761  `mt lib.gf(2){$ok:g g(5);..}`, gf returning a function, answered 5.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.698, 127.708, 127.729, 127.761
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2802"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > lib.tk <<'TOKE'
m=lib;
f=one():i64{<1};
f=two(x:i64):i64{<x*2};
f=gf(k:i64):(i64):i64!$str{if(k<0){<$err("neg")};<fn(x:i64):i64{<x*3}};
TOKE
HEAD='m=p;i=io:std.io;i=lib:lib;t=$pt{x:i64};f=ap(g:():i64):i64{<g()};f=a2(g:(i64):i64):i64{<g(4)};'
# refused CODE:COLUMN-IN-BODY WHAT BODY: said once, at that column
refused() {
    printf '%s\nf=main():i64{%s;<0};\n' "${HEAD}" "$3" > p.tk
    "${TKC}" lib.tk p.tk --out p.bin > p.log 2>&1
    local n col="${1#*:}" code="${1%%:*}"
    n="$(grep -c '"severity":"error"' p.log)"
    if [ "${n}" = 1 ] && grep "\"error_code\":\"${code}\"" p.log | grep "\"line\":2,\"col\":$((col + 13))}" > /dev/null; then ok "$2"
    else bad "$2: want ${code} at $((col + 13)); got $(cut -c1-420 p.log)"; fi
}
runs() {
    printf '%s\n%s\nf=main():i64{%s;<0};\n' "${HEAD}" "${4:-}" "$3" > p.tk
    local o got
    for o in -O0 -O2; do
        if "${TKC}" ${o} lib.tk p.tk --out p.bin > p.log 2>&1; then got="$(./p.bin 2>&1 | tr '\n' '|')"; else got="build failed: $(head -c 300 p.log)"; fi
        if [ "${got}" = "$2" ]; then ok "$1 ${o}"; else bad "$1 ${o}: want '$2', got '${got}'"; fi
    done
}
refused E2002:25 'a ; ends the expression early'      'let k=1;io.println("a\(k;x)b")'
refused E2002:25 'a } ends the wrapper early'         'let k=1;io.println("[\(k} ;f=g():i64{<1)]")'
refused E2002:14 'an empty segment'                   'io.println("a\()b")'
refused E2002:14 'a blank segment'                    'io.println("a\( )b")'
refused E2002:14 'a string not closed in the segment' 'io.println("a\("z)b")'
runs 'expressions that hold a ; still work' 'p 1 3 4 4|' 'let k=1;io.println("\(if(k>0){"p"}el{"n"}) \(mt @(1;2).get(0){$ok:v v;$err:e 0}) \(@(1;2;3).len) \((k+1)*2) \(fn(x:i64):i64{let y=x;<y+1}(3))")'
refused E4031:31 'arrays have no order'               'let a=@(1;2);let b=@(1;3);if(a<b){io.println("lt")}'
refused E4031:20 'nor records'                        'let a=$pt{x:1};if(a>=a){io.println("ge")}'
refused E4031:35 'maps have no equality'              'let a=@("k":1);let b=@("k":1);if(a==b){io.println("eq")}'
runs 'str and numbers do' 'lt lt|' 'let a=if("a"<"b"){"lt"}el{"ge"};let b=if(1.0<2.0){"lt"}el{"ge"};io.println("\(a) \(b)")'
runs "another module's function" '1 8 10 4|' 'let h=&lib.two;io.println("\(ap(&lib.one)) \(a2(&lib.two)) \(h(5)) \(@(1;2).map(&lib.two).get(1))")'
runs 'not this one of the same name' '1 7|' 'io.println("\(ap(&lib.one)) \(ap(&one))")' 'f=one():i64{<7};'
refused E4027:19 'a member it does not export'        'io.println("\(ap(&lib.on))")'
refused E4031:19 'its signature is judged'            'io.println("\(ap(&lib.two))")'
runs 'a function in a T!E, from another module' '15 -1|' 'io.println("\(mt lib.gf(2){$ok:g g(5);$err:e 0-1}) \(mt lib.gf(0-2){$ok:g g(5);$err:e 0-1})")'
echo "C2802: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
