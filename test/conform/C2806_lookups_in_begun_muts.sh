#!/usr/bin/env bash
# C2806_lookups_in_begun_muts.sh -- what the second review of wave III found.
#
#   - `let r=mut.0;r=d.get("k");mt r{..}` over a map of strs, right on v3.2.0,
#     was E4031 once begun `mut`s were judged at settling (127.759, 127.774).
#   - one `mut` could hold lookups of two record types; `$ok:v v.q` read the
#     field of the first out of the second (127.780).
#   - `u=mt d.get("k"){$ok:v v;$err:e 1}` no longer counted as an integer, and
#     a "no" given early was kept, so `mt u{$ok:..}` took a 0 for a failure
#     (127.768).
#   - `r=(a+a)*(a+a)` of an f64, another module's integer in a `mut.0.0`, a bool
#     of another module in `x+1`, and `&nosuch`, were accepted.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.774
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2806"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > lib.tk <<'TOKE'
m=lib;
f=mp():@($str:$str){<@("k":"v")};
f=xs():@(i64){<@(3;4)};
f=bs():@(bool){<@(true;false)};
f=one():i64{<1};
TOKE
HEAD='m=p;i=io:std.io;i=lib:lib;t=$r{q:i64};t=$w{z:i64;q:i64};t=$u{one:i64};f=ap(g:():i64):i64{<g()};f=two():i64{<3};'
build() { printf '%s\n%s\nf=main():i64{%s;<0};\n' "${HEAD}" "${2:-}" "$1" > p.tk; "${TKC}" lib.tk p.tk --out p.bin > p.log 2>&1; }
runs() {
    local got
    if build "$3" "${4:-}"; then got="$(./p.bin 2>&1 | tr '\n' '|')"; else got="build failed: $(head -c 300 p.log)"; fi
    if [ "${got}" = "$2" ]; then ok "$1"; else bad "$1: want '$2', got '${got}'"; fi
}
refused() {
    if build "$4" "${5:-}"; then bad "$1: accepted, prints $(./p.bin 2>&1 | head -c 80)"
    elif grep "\"error_code\":\"$2\"" p.log | grep -F -- "$3" > /dev/null; then ok "$1"
    else bad "$1: got $(cut -c1-400 p.log)"; fi
}
D='let d=@("k":"v");let r=mut.0;'; S='io.println(mt r{$ok:v v;$err:e "none"})'
N='io.println("\(mt r{$ok:v v;$err:e 0-1})")'; Q='io.println("\(mt r{$ok:v v.q;$err:e 0-1})")'
runs "a str found"            'v|'    "${D}r=d.get(\"k\");${S}"
runs "a str missed"           'none|' "${D}r=d.get(\"z\");${S}"
runs "through an if"          'v|'    "${D}let c=1<2;r=if(c){d.get(\"k\")}el{d.get(\"z\")};${S}"
runs "through a let"          'v|'    "${D}let q=d.get(\"k\");r=q;${S}"
runs "of another module"      'v|'    "let r=mut.0;r=lib.mp().get(\"k\");${S}"
runs "in a loop"              'v|'    "${D}lp(let i=0;i<2;i=i+1){r=d.get(\"z\");r=d.get(\"k\")};${S}"
refused "an integer found, in a mut begun with a bool" E4031 "got 'i64'" "let d=@(\"k\":3);let r=mut.false;r=d.get(\"k\");${N}"
refused "or with an f64" E4031 "got 'i64'" 'let d=@("k":3);let r=mut.0.0;r=d.get("k");io.println("\(mt r{$ok:v v;$err:e 0.5})")'
runs "an f64 found in one" '2.5|' 'let d=@("k":2.5);let r=mut.0.0;r=d.get("k");io.println("\(mt r{$ok:v v;$err:e 0.5})")'

R='let d=@("k":$r{q:7});let g=@("k":$w{z:1;q:8});let r=mut.0;'
refused "two record types in one mut" E4031 "got 'w!" "${R}r=d.get(\"k\");r=g.get(\"k\");${Q}"
runs "one, and a plain record after"  '1|' "${R}r=d.get(\"k\");r=\$r{q:1};${Q}"
runs "or before"                      '7|' "${R}r=\$r{q:1};r=d.get(\"k\");${Q}"

refused "an integer out of a map match" E4031 "got 'i64'" "let d=@(\"k\":0);let r=mut.0;r=mt d.get(\"k\"){\$ok:v v;\$err:e 1};${N}"
refused "a field out of a map match"    E4031 "got 'i64'" "${R}r=mt d.get(\"k\"){\$ok:v v.q;\$err:e 1};${N}"
refused "asked before it was assigned"  E4031 "got 'i64'" "let xs=@(0;2);let r=mut.0;${N};r=if(1<2){r}el{xs.get(0)};${N}"

# third review: an arm's name beside a 0 filler is not an integer for that
U='let d=@("k":$u{one:7});let r=mut.0;'; O='io.println("\(mt r{$ok:v v.one;$err:e 0-1})")'
runs "a record out of a lookup, or 0"  '7|' "${U}r=mt d.get(\"k\"){\$ok:v v;\$err:e 0};${O}"
runs "an array out of one"             '2|' 'let d=@("k":@(5;6));let r=mut.0;r=mt d.get("k"){$ok:v v;$err:e 0};io.println("\(mt r{$ok:v v.len;$err:e 0-1})")'
runs "kept from a loop"                '7|' "${U}lp(let i=0;i<2;i=i+1){if(i==0){r=mt d.get(\"k\"){\$ok:v v;\$err:e 0}}};${O}"
refused "an f64 lookup in a mut begun with 0" E4031 "got 'f64'" 'let d=@("k":2.5);let r=mut.0;r=d.get("k");io.println("\(mt r{$ok:v v;$err:e 0.5})")'
refused "& of a local"                 E3011 "'q' is not a function of this module" 'let q=3;io.println("\(ap(&q))")'
runs "& of a function a local hides"   '3|' 'let two=5;io.println("\(ap(&two))")'
refused "& of a type"                  E3011 "'r' is not a function of this module" 'io.println("\(ap(&r))")'

refused "an f64 of nested sums"         E4031 "got 'f64'" 'let a=mut.1.5;let r=mut.0;r=(a+a)*(a+a);io.println("\(r)")'
refused "another module's i64 in an f64" E4031 "got 'i64'" 'let r=mut.0.0;r=lib.xs().get(0);io.println("\(r)")'
refused "another module's bool, plus 1" E4031 "is 'bool'"  'let x=lib.bs().get(0);io.println("\(x+1)")'
runs "another module's integers"        '6 7|' 'let x=lib.xs().get(0);let r=mut.0;r=lib.xs().get(1);io.println("\(x+x) \(r+x)")'
refused "&nosuch"                       E3011 "identifier 'nosuch' is not declared" 'io.println("\(ap(&nosuch))")'
refused "a parameter over an alias"     E3011 "shadows the import alias 'lib'" 'io.println("\(h(2))")' 'f=h(lib:i64):i64{<ap(&lib.one)+lib};'
runs "&lib.one and &own"                '1 5|' 'io.println("\(ap(&lib.one)) \(ap(&own))")' 'f=own():i64{<5};'
echo "C2806: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
