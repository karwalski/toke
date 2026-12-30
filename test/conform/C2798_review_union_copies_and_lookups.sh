#!/usr/bin/env bash
# C2798_review_union_copies_and_lookups.sh -- what a review of 127.727-127.758
# found: a union copied through several `mut`s, a map of a sum with variants $ok
# and $err, a union replaced on every path, and `mut`s copied to each other.
#
#   1-4: `r=bad(n);a=r;b=a;<b` lost the error and answered ok 0: the emitter gave
#      b no error slot (the checker follows any number of copies).
#   5: `mt d.get(k){$ok:v ..}` matched the stored sum, not the lookup
#      (semantics.md 10.1), so v was its payload and `mt v` read address 5.
#   6: `"\(v)"` of that sum, or of a record a lookup gave, printed an address.
#   7-8: a `mut` whose union is replaced by both branches of an `if`, or by the
#      end of a loop's body, was still taken for the union (E4031).
#   9: 8 `mut`s copied to each other in 400 lines took minutes to check.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.725, 127.736, 127.756, 127.757, 127.758
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2798"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
HEAD='m=main;i=io:std.io;t=$er{msg:$str};t=$e2{k:i64};t=$le{$ok:i64;$err:$str};t=$rr{x:i64};
f=bad(n:i64):i64!$er{if(n<0){<$er{msg:"neg \(n)"}};<n};f=b2(n:i64):i64!$e2{if(n<0){<$e2{k:n}};<n};'
SHOW='f=main():i64{io.println(mt h(1){$ok:v "ok \(v)";$err:e e.msg});io.println(mt h(0-9){$ok:v "ok \(v)";$err:e e.msg});<0};'
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
# runs WHAT WANT SOURCE: at -O0 and -O2, the output's lines joined by |
runs() {
    printf '%s\n%s\n' "${HEAD}" "$3" > p.tk
    local o got
    for o in -O0 -O2; do
        if "${TKC}" ${o} p.tk --out p.bin > p.log 2>&1; then got="$(./p.bin 2>&1 | tr '\n' '|')"
        else got="build failed: $(head -c 300 p.log)"; fi
        if [ "${got}" = "$2" ]; then ok "$1 ${o}"; else bad "$1 ${o}: want '$2', got '${got}'"; fi
    done
}
runs "1 two copies"               "ok 1|neg -9|" 'f=h(n:i64):i64!$er{let r=mut.0;let a=mut.0;let b=mut.0;r=bad(n);a=r;b=a;<b};'"${SHOW}"
runs "2 copies, one per branch"   "ok 1|neg -9|" 'f=h(n:i64):i64!$er{let r=mut.0;let a=mut.0;let b=mut.0;r=bad(n);a=r;b=a;<if(n>0){a}el{b}};'"${SHOW}"
runs "3 a copy of a match"        "ok 1|neg -9|" 'f=h(n:i64):i64!$er{let r=mut.0;r=mt bad(1){$ok:v bad(n);$err:e bad(n)};let z=mut.0;z=r;<z};'"${SHOW}"
runs "4 a copy propagated"        "ok 2|neg -9|" 'f=h(n:i64):i64!$er{let r=mut.0;let a=mut.0;let b=mut.0;r=bad(n);a=r;b=a;let q=b!$er;<q+1};'"${SHOW}"
runs "5 a lookup of a sum with both names" "in 5|er boo|miss|in 5|" 'f=a(k:$str):$str{let d=@("k":$le{$ok:5};"n":$le{$err:"boo"});<mt d.get(k){$ok:v (mt v{$ok:x "in \(x)";$err:y "er \(y)"});$err:e "miss"}};
f=c(k:$str):$str{let d=@("k":$le{$ok:5});let r=d.get(k);<mt r{$ok:v (mt v{$ok:x "in \(x)";$err:y "er \(y)"});$err:e "miss"}};
f=main():i64{io.println(a("k"));io.println(a("n"));io.println(a("z"));io.println(c("k"));<0};'
printf '%s\n%s\n' "${HEAD}" 'f=main():i64{let d=@("k":$le{$ok:5});let h=@("k":$rr{x:5});
io.println(mt d.get("k"){$ok:v "A \(v)";$err:e "B"});
io.println(mt h.get("k"){$ok:v "A \(v)";$err:e "B"});<0};' > i.tk
n="$("${TKC}" --check i.tk 2>&1 | grep -c '"error_code":"E4032"')"
if [ "${n}" -eq 2 ]; then ok "6 a composite a lookup gave is not interpolated"; else bad "6 want 2 E4032, got ${n}"; fi
runs "7 replaced by both branches" "ok 1|" 'f=h(n:i64):i64!$str{let r=mut.0;r=b2(n);let q=mt r{$ok:v v;$err:e e.k};if(q>5){r=1}el{r=2};<r};
f=main():i64{io.println(mt h(9){$ok:v "ok \(v)";$err:e e});<0};'
runs "8 replaced by the end of the body" "ok 11|" 'f=h(n:i64):i64!$str{let r=mut.0;lp(let i=0;i<3;i=i+1){r=b2(n);let q=mt r{$ok:v v;$err:e e.k};r=q+i};<r};
f=main():i64{io.println(mt h(9){$ok:v "ok \(v)";$err:e e});<0};'
printf '%s\n%s\n' "${HEAD}" 'f=h(n:i64):i64!$str{let r=mut.0;r=b2(n);if(n>5){r=1};<r};f=main():i64{<0};' > k.tk
n="$("${TKC}" --check k.tk 2>&1 | grep -c '"error_code":"E4031"')"
if [ "${n}" -eq 1 ]; then ok "8 control: replaced on one path only is still the union"; else bad "8 control: want 1 E4031, got ${n}"; fi
{
    printf '%s\nf=main():i64{' "${HEAD}"
    for i in 0 1 2 3 4 5 6 7; do printf 'let r%d=mut.0;' "${i}"; done
    for ((i = 0; i < 400; i++)); do
        printf 'r%d=if(r0>%d){r%d}el{r%d};let q%d=mt bad(1){$ok:v v;$err:e r%d};\n' \
            $((i % 8)) "${i}" $(((i + 1) % 8)) $(((i + 3) % 8)) "${i}" $((i % 8))
    done
    printf '<0};\n'
} > w.tk
# measured 1.4 s; the old search did not finish 64 of these lines in 60 s
if "${REPO_ROOT}/test/run_test.sh" 60 "${TKC}" --max-locals=4000 --check w.tk > w.log 2>&1; then ok "9 8 muts, 400 lines"
else bad "9 8 muts, 400 lines: rc $? $(head -c 200 w.log)"; fi
echo "C2798: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
