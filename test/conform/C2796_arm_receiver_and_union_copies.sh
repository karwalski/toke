#!/usr/bin/env bash
# C2796_arm_receiver_and_union_copies.sh -- a receiver bound by a match arm is judged
# (127.733), and a union copied to a binding that is consumed is not refused
# (127.736).
#
#   127.733: `mt mk(n){$ok:r r.h(n);..}` passed --check and failed the build with
#     E9003; the receiver check knew only parameters and `let`s.  Now E4036, as
#     for `let r=mk(n);r.h(n)`.
#   127.736: `let r=mut.0;r=bad(n);let z=r;<z` was E4031, though z carries the
#     error (127.725).  A copy counts when what receives it is matched,
#     propagated or returned as a union, through any number of copies.
#
# Negative control: at 50109fc0 1 and 2 fail; 3 passes.
#
# Story: 127.733, 127.736
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_armrecv_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > a.tk <<'TOKE'
m=a;
i=io:std.io;
t=$fr{h:(i64):i64;q:i64};
t=$er{msg:$str};
f=dbl(x:i64):i64{<x*2};
f=mk(n:i64):$fr!$er{if(n<0){<$er{msg:"neg"}};<$fr{h:&dbl;q:1}};
f=a(n:i64):i64{<mt mk(n){$ok:r r.h(n);$err:z 0}};
f=main():i64{io.println("\(a(4))");<0};
TOKE
cat > b.tk <<'TOKE'
m=d;
i=io:std.io;
t=$er{msg:$str};
f=bad(n:i64):i64!$er{if(n<0){<$er{msg:"neg \(n)"}};<n};
f=a(n:i64):i64!$er{let r=mut.0;r=bad(n);let z=mut.0;z=r;let w=if(n<5){z}el{r};<w};
f=b(n:i64):$str{let r=mut.0;r=bad(n);let z=r;<mt z{$ok:v "ok \(v)";$err:e "err \(e.msg)"}};
f=c(n:i64):i64!$er{let r=mut.0;lp(let i=0;i<3;i=i+1){r=bad(n-i)};let z=r;let q=z!$er;<q+100};
f=main():i64{
io.println(mt a(1){$ok:v "ok \(v)";$err:e "err \(e.msg)"});
io.println(mt a(0-1){$ok:v "ok \(v)";$err:e "err \(e.msg)"});
io.println(mt a(9){$ok:v "ok \(v)";$err:e "err \(e.msg)"});
io.println(b(3));io.println(b(0-3));
io.println(mt c(5){$ok:v "ok \(v)";$err:e "err \(e.msg)"});
io.println(mt c(1){$ok:v "ok \(v)";$err:e "err \(e.msg)"});<0};
TOKE
cat > c.tk <<'TOKE'
m=n;
i=io:std.io;
t=$er{msg:$str};
f=bad(n:i64):i64!$er{if(n<0){<$er{msg:"neg \(n)"}};<n};
f=a(n:i64):i64{let r=mut.0;r=bad(n);let z=r;<z};
f=b(n:i64):i64{let r=mut.0;r=bad(n);let z=r;let y=mut.z;y=z;z;<y+1};
f=main():i64{io.println("\(a(1)) \(b(1))");<0};
TOKE
got="$("${TKC}" --check a.tk 2>&1 | grep -o '"error_code":"[^"]*"' | sort | uniq -c | tr -s ' ')"
if [ "${got}" = ' 1 "error_code":"E4036"' ]; then ok "1 an arm binding's unknown member is E4036"
else bad "1 want one E4036, got '${got}'"; fi
if "${TKC}" b.tk --out b > b.log 2>&1 && [ "$(./b | tr '\n' ',')" = "ok 1,err neg -1,ok 9,ok 3,err neg -3,ok 103,err neg -1," ]; then
    ok "2 a copied union arrives with its error"
else bad "2 $(head -c 300 b.log) $(./b 2>/dev/null | tr '\n' ',')"; fi
got="$("${TKC}" --check c.tk 2>&1 | grep -c '"error_code":"E4031"')"
if [ "${got}" = 2 ]; then ok "3 a copy that is only read as a value is still E4031"
else bad "3 want two E4031, got ${got}"; fi
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
