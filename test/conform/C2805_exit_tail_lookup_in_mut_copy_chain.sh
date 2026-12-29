#!/usr/bin/env bash
# C2805_exit_tail_lookup_in_mut_copy_chain.sh -- three things v3.2.0 did and wave III did not.
#
#   127.779  a body ending in os.exit(..), itself or in a match arm, was E4071,
#            "the value is computed and discarded" (v3.2.0 refused the first).
#   127.780  `let r=mut.0;r=d.get("k");mt r{..}` over a map of records was
#            E4031, expected 'r', got 'r!$err'.
#   127.771  a chain of copied `mut`s took seconds to check: 100 took over 40.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.771, 127.779, 127.780
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2805"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
HEAD='m=p;i=io:std.io;i=os:std.os;t=$e{m:$str};t=$r{q:i64};t=$o{$p:i64;$s:i64};f=k(n:i64):i64!$e{if(n>0){<n};<$e{m:"x"}};'
# runs WHAT OUTPUT STATUS DECLARATIONS
runs() {
    local got rc
    printf '%s\n%s\n' "${HEAD}" "$4" > p.tk
    if "${TKC}" p.tk --out p.bin > p.log 2>&1; then ./p.bin > p.out 2>&1; rc=$?; got="$(tr '\n' '|' < p.out)"
    else rc=build; got="$(head -c 300 p.log)"; fi
    if [ "${got}/${rc}" = "$2/$3" ]; then ok "$1"; else bad "$1: want '$2/$3', got '${got}/${rc}'"; fi
}
refused() {
    printf '%s\n%s\n' "${HEAD}" "$3" > p.tk
    if "${TKC}" p.tk --out p.bin > p.log 2>&1; then bad "$1: accepted"
    elif grep "\"error_code\":\"$2\"" p.log > /dev/null; then ok "$1"; else bad "$1: want $2, got $(head -c 300 p.log)"; fi
}
runs "a body ending in os.exit"      '' 5 'f=main():i64{let x=4;os.exit(x+1)};'
runs "both branches exit"            '' 4 'f=main():i64{let c=1>2;if(c){os.exit(5)}el{os.exit(4)}};'
runs "an arm exits, the other returns" '4|' 0 'f=h(n:i64):i64{mt k(n){$ok:v <v;$err:e os.exit(3)}};f=main():i64{io.println("\(h(4))");<0};'
runs "and the arm that exits"        '' 3 'f=h(n:i64):i64{mt k(n){$ok:v <v;$err:e os.exit(3)}};f=main():i64{let q=h(0);<q};'
refused "an arm that drops its value" E4071 'f=h(n:i64):i64{mt k(n){$ok:v v;$err:e os.exit(3)}};f=main():i64{<h(4)};'

D='let d=@("k":$r{q:7});let r=mut.0;'
M='io.println("\(mt r{$ok:v v.q;$err:e 0-1})");<0};'
runs "a record found"    '7|'   0 "f=main():i64{${D}r=d.get(\"k\");${M}"
runs "a record missed"   '-1|'  0 "f=main():i64{${D}r=d.get(\"z\");${M}"
runs "in a loop"         '7|'   0 "f=main():i64{${D}lp(let i=0;i<2;i=i+1){r=d.get(\"z\");r=d.get(\"k\")};${M}"
runs "a sum found"       '107|' 0 'f=main():i64{let d=@("k":$o{$s:7});let r=mut.0;r=d.get("k");io.println("\(mt r{$ok:v mt v{$p:a a;$s:b 100+b};$err:e 0})");<0};'
refused "a plain record, then a lookup" E4031 "f=main():i64{${D}r=\$r{q:1};r=d.get(\"k\");io.println(\"\\(r.q)\");<0};"
refused "a lookup read as a record"     E4031 "f=main():i64{${D}r=d.get(\"k\");io.println(\"\\(r.q)\");<0};"

b='f=main():i64{'; n=100
for ((i = 0; i < n; i++)); do b+="let a${i}=mut.0;"; done
for ((i = 0; i < n - 1; i++)); do b+="a${i}=a$((i + 1));"; done
b+="a$((n - 1))=k(1);let s=mut.0;"
for ((i = 0; i < n; i++)); do b+="s=s+(mt a${i}{\$ok:v v;\$err:e 1});"; done
SECONDS=0
# each is copied before the call: 99 hold the 0 they began with, one the 1
runs "100 copied muts" '1|' 0 "${b}io.println(\"\\(s)\");<0};"
# well under a second alone; the bound allows for a busy machine
if [ "${SECONDS}" -lt 30 ]; then ok "within 30 s"; else bad "100 copied muts took ${SECONDS} s"; fi
echo "C2805: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
