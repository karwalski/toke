#!/usr/bin/env bash
# C2797_result_on_every_path.sh -- three kinds of program that compiled and
# answered wrongly are refused, and their near neighbours are not.
#
#   127.762: a function with a declared result could reach its end; it returned
#     0, and a null for a str.  E4086.
#   127.760: a record named like a built-in type (`t=$u8{..}`): `e.x` on it read
#     a number as a record.  E3012.
#   127.759: `let r=mut.0;r=xs.get(1);` over strings: "\(r)" printed an address,
#     and an f64 its bits.  E4031.
#
# Negative control: with a compiler from before these stories every "refused"
# case but the E4071 one fails.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.759, 127.760, 127.762
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2797"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
HEAD='m=a;i=io:std.io;i=os:std.os;t=$e{m:$str};t=$s{$p:i64;$q:i64};t=$r{q:i64};'
MAIN='f=main():i64{<0};'
# refused WHAT CODE SOURCE: --check reports CODE and no other error
refused() {
    printf '%s\n' "${HEAD}$3" > r.tk
    local got
    got="$("${TKC}" --check r.tk 2>&1 | grep -oE '"error_code":"E[0-9]+"' | grep -oE 'E[0-9]+' | tr '\n' ' ')"
    if [ "${got% }" = "$2" ]; then echo "  PASS: refused: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: refused: $1 -- want '$2', got '${got% }'"; FAIL=$((FAIL + 1)); fi
}
# runs WHAT OUTPUT SOURCE
runs() {
    printf '%s\n' "${HEAD}$3" > o.tk
    local got
    if "${TKC}" o.tk --out o.bin > o.log 2>&1; then got="$(./o.bin 2>&1)"
    else got="build failed: $(head -c 300 o.log)"; fi
    if [ "${got}" = "$2" ]; then echo "  PASS: runs: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: runs: $1 -- want '$2', got '${got}'"; FAIL=$((FAIL + 1)); fi
}
refused "an if without el"         E4086 'f=h(n:i64):i64{if(n>0){<1}};'"${MAIN}"
refused "two ifs, a str result"    E4086 'f=h(n:i64):str{if(n>0){<"p"};if(n<0){<"n"}};'"${MAIN}"
refused "a loop on a condition"    E4086 'f=h(n:i64):i64{lp(n>1){<2}};'"${MAIN}"
refused "a loop on true with a br" E4086 'f=h(n:i64):i64{lp(true){if(n>3){br}}};'"${MAIN}"
refused "one arm of an mt"         E4086 'f=h(n:$s):i64{mt n{$p:x io.println("x");$q:z <3}};'"${MAIN}"
refused "a fallible function"      E4086 'f=h(n:i64):i64!$e{if(n>0){<1}};'"${MAIN}"
refused "main"                     E4086 'f=main():i64{io.println("a")};'
refused "one report beside E4071"  E4071 'f=h(n:i64):i64{n+1};'"${MAIN}"
runs "every way to end a path" "1 2 1 3 4 5 6 0" 'f=a(n:i64):i64{if(n>0){<1}el if(n<0){<2}el{<3}};
f=b(n:i64):i64{lp(true){if(n>3){<2};lp(let i=0;i<3;i=i+1){br}}};
f=c(n:$s):i64{mt n{$p:x <1;$q:z <3}};
f=d(n:i64):i64{lp(1==1){if(n>3){<3}}};
f=g(n:i64):i64{{arena<4}};
f=h(n:i64):i64{if(n>0){<5}el{os.exit(1)}};
f=k(n:i64):i64!$e{if(n>0){<6};<$e{m:"x"}};
f=v(n:i64):void!$e{if(n>9){<$e{m:"x"}}};
f=main():i64{let z=mt k(1){$ok:w w;$err:e 0};let y=mt v(1){$ok:w 0;$err:e 1};
io.println("\(a(1)) \(b(4)) \(c($s{$p:1})) \(d(4)) \(g(1)) \(h(1)) \(z) \(y)");<0};'
for n in u8 i64 bool str byte f64; do
    refused "a type named ${n}"    E3012 't=$'"${n}"'{x:i64};'"${MAIN}"
done
refused "a str into mut.0"         E4031 'f=main():i64{let xs=@("aa";"bb");let r=mut.0;r=xs.get(1);io.println("\(r)");<0};'
refused "a str literal into mut.0" E4031 'f=main():i64{let r=mut.0;r="a";io.println(r);<0};'
refused "an f64 into mut.0"        E4031 'f=main():i64{let r=mut.0;r=1.5;io.println("\(r)");<0};'
runs "a bool into mut.0 is 1" "1" 'f=main():i64{let r=mut.0;r=1<2;io.println("\(r)");<0};'
refused "an i64 into mut.false"    E4031 'f=main():i64{let r=mut.false;r=5;io.println("\(r)");<0};'
runs "a record, array, map and number after mut.0" "4 2 7 3 zz" 'f=main():i64{let xs=@($r{q:4});let a=mut.0;a=xs.get(0);
let b=mut.0;b=@(1;2);let c=mut.0;c=@("k":7);let d=mut.0;d=2+1;let e=mut."";e="zz";
io.println("\(a.q) \(b.len) \(c.getor("k";0)) \(d) \(e)");<0};'
echo "C2797: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
