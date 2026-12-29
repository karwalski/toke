#!/usr/bin/env bash
# C2804_held_branches_std_refs_begun_mut.sh -- what an independent review of wave III found.
#
#   - `a=k(0);b=if(c){a}el{1};mt b{$ok:..;$err:..}` was E4031, "got 'i64'": the
#     1 alone decided that b held integers, though a held a union (127.768).
#   - `&zzz.f` of no import, `&q.f` of a local and `&str.upper` of a standard
#     module passed --check and stopped at the linker (127.729).
#   - `let r=mut.0;r=p.get(1)` over a split, or another module's array, printed
#     an address or an f64's bits (127.759); so did a mut begun with `-1`.
#   - `if(true){<n}` was said not to return (127.762).
#   - a guessed module or member, and a note on a foreign keyword, were the `fix`
#     (127.707).
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.774, 127.707
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2804"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > lib.tk <<'TOKE'
m=lib;
f=ss():@($str){<@("a";"b")};
f=fl():@(f64){<@(1.5;2.5)};
f=total(x:i64):i64{<x+1};
TOKE
HEAD='m=p;i=io:std.io;i=str:std.str;i=lib:lib;t=$e{m:$str};t=$r{q:i64};f=k(n:i64):i64!$e{if(n>0){<n};<$e{m:"x"}};f=ap(g:($str):$str):$str{<g("a")};'
build() { printf '%s\n%s\nf=main():i64{%s;<0};\n' "${HEAD}" "${2:-}" "$1" > p.tk; "${TKC}" lib.tk p.tk --out p.bin > p.log 2>&1; }
runs() {
    local got
    if build "$3" "${4:-}"; then got="$(./p.bin 2>&1 | tr '\n' '|')"; else got="build failed: $(head -c 300 p.log)"; fi
    if [ "${got}" = "$2" ]; then ok "$1"; else bad "$1: want '$2', got '${got}'"; fi
}
# refused WHAT CODE MESSAGE-PART BODY: one error, and no `fix`
refused() {
    build "$4"
    if [ "$(grep -c '"severity":"error"' p.log)" = 1 ] && grep "\"error_code\":\"$2\"" p.log | grep -F -- "$3" > /dev/null \
       && ! grep '"severity":"error"' p.log | grep '"fix":"' > /dev/null; then ok "$1"
    else bad "$1: got $(cut -c1-400 p.log)"; fi
}
R='io.println("\(mt b{$ok:v v;$err:e 0-1})")'
runs "an if beside an integer"      '-1|' 'let c=1<2;let a=mut.0;let b=mut.0;a=k(0);b=if(c){a}el{1};'"${R}"
runs "an if beside itself"          '-1|' 'let c=1<2;let a=mut.0;let b=mut.0;a=k(0);b=if(c){a}el{b};'"${R}"
runs "a map lookup"                 '-1|' 'let c=1<2;let d=@("k":1);let a=mut.0;let b=mut.0;a=d.get("z");b=if(c){a}el{1};'"${R}"
runs "a match's arms"               '-1|' 'let a=mut.0;let b=mut.0;a=k(0);b=mt k(1){$ok:v a;$err:e b};'"${R}"
runs "the last one seen, in a loop" '-1|' 'let last=mut.0;let b=mut.0;lp(let i=0;i<3;i=i+1){last=k(i);b=if(i==0){last}el{b}};'"${R}"
refused "integers in every branch still are" E4031 "got 'i64'" 'let c=1<2;let a=mut.0;let b=mut.0;a=4;b=if(c){a}el{1};'"${R}"

refused "&alias.f of no import"     E3011 "identifier 'zzz' is not declared" 'io.println(ap(&zzz.f))'
refused "&local.f"                  E3011 "'q' is not an imported module" 'let q=$r{q:1};io.println(ap(&q.q))'
refused "&str.upper"                E4031 "a function of a standard module cannot be referred to" 'io.println(ap(&str.upper))'
refused "&str.upper to .map"        E4031 "a function of a standard module cannot be referred to" 'io.println(@("a").map(&str.upper).get(0))'
runs "a closure that calls it"      'A|' 'io.println(ap(fn(s:$str):$str{<str.upper(s)}))'

Z='io.println("\(r)")'
refused "an element of a split"     E4031 "got 'str'" 'let p=str.split("a,b";",");let r=mut.0;r=p.get(1);'"${Z}"
refused "a key"                     E4031 "got 'str'" 'let d=@("k":1);let r=mut.0;r=d.keys().get(0);'"${Z}"
refused "another module's str"      E4031 "got 'str'" 'let r=mut.0;r=lib.ss().get(0);'"${Z}"
refused "another module's f64"      E4031 "got 'f64'" 'let r=mut.0;r=lib.fl().get(0);'"${Z}"
refused "a mut f64, and a sum"      E4031 "got 'f64'" 'let a=mut.1.5;let r=mut.0;r=a+1.0;'"${Z}"
refused "begun with -1"             E4031 "got 'str'" 'let r=mut.-1;r="a";'"${Z}"
runs "a record and an array may follow" '6|' 'let a=mut.0;a=@(1;2);let x=mut.0;x=$r{q:4};let r=mut.0;r=a.get(1)+x.q;'"${Z}"

runs "if(true) returns" '4|' 'let r=always(4);'"${Z}" 'f=always(n:i64):i64{if(true){<n}};'

refused "a close member is named, not a fix" E4027 "; the closest one is 'lib.total'" 'let r=lib.totl(1);'"${Z}"
refused "through & too"                      E4027 "; the closest one is 'lib.total'" 'let g=lib.total(1);io.println("\(@(g).map(&lib.totl).get(0))")'
refused "a foreign keyword"                  E3011 "is not declared; in toke 0 stands for a null value" 'let r=null;'"${Z}"
echo "C2804: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
