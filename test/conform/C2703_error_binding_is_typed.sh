#!/usr/bin/env bash
# C2703_error_binding_is_typed.sh -- the `$err:e` binding has the matched
# call's error type, so an error value never comes back as an ok value
# (story 127.702).
#
# THE DEFECT.  Only a SUM error was typed (127.585); a record, str or scalar
# one left `e` unknown, and an unknown passes every check.  An error value in
# a nested match or `if` arm, in a let-bound yield, or of another error type
# than the function's was returned as an ok value: the caller printed
# `OK 4341930752`, the error's address, at exit 0.
#
# NOW: `e` is typed.  Where it stands beside an ok value it is E4011, as the
# literal `$err:e $rec{..}` already was; returned from a function with
# another error type it is E4031.  What raises still raises: `$err:e e` in a
# returned match, `$err:e <e`, and a match whose value arms are all the
# error.  A call that yields a record, str, array or map in an `$err` arm is
# judged too; a scalar one stays a filler (127.340).
#
# Negative control: TKC=<integrate/wave-ii-1224 d33336ae's toke> -- the
# refusals are "ok" there, and the first three raises print an address.
#
# Story: 127.702

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

H='m=a;
i=io:std.io;
i=s:std.str;
t=$rec{x:i64;y:i64};
t=$oth{q:i64};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<5};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<5};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"five"};
f=t(r:$rec):$rec{<r};'
chk() {   # the errors of one function (line 10) as "code:expected:got"
    printf '%s\n%s\nf=main():i64{<0};\n' "${H}" "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1
    python3 - <<'PY'
import json
out = []
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error":
        out.append("%s:%s:%s%s" % (j["error_code"], j.get("expected", ""), j.get("got", ""),
                                   ":fix" if "fix" in j else ""))
print(" ".join(out) or "ok")
PY
}
expect "a nested match" "$(chk 'f=a(n:i64):i64!$rec{<mt bad(n){$ok:v v;$err:e mt bad(n+1){$ok:v v;$err:z z}}};')" "E4011:i64:rec"
expect "a nested if" "$(chk 'f=a(n:i64):i64!$rec{<mt bad(n){$ok:v v;$err:e if(n>3){e}el{0}}};')" "E4011:rec:i64"
expect "a match in an if" "$(chk 'f=a(n:i64):i64!$rec{<if(n>3){mt bad(n){$ok:v v;$err:e e}}el{0}};')" "E4011:i64:rec"
expect "a let-bound yield" "$(chk 'f=a(n:i64):i64!$rec{let q=mt bad(n){$ok:v v;$err:e e};<q};')" "E4011:i64:rec"
expect "a let-bound yield beside 0" "$(chk 'f=a(n:i64):i64!$rec{let q=mt bad(n){$ok:v 0;$err:e e};<q};')" "E4011:i64:rec"
expect "a let-bound str error" "$(chk 'f=a(n:i64):i64!$str{let q=mt bs(n){$ok:v <v;$err:e e};<q};')" 'E4031:i64!$str:str'
expect "another error type, yielded" "$(chk 'f=a(n:i64):i64!$rec{<mt bs(n){$ok:v v;$err:e e}};')" "E4011:i64:str"
expect "another record, yielded" "$(chk 'f=a(n:i64):i64!$oth{<mt bad(n){$ok:v v;$err:e e}};')" "E4011:i64:rec"
expect "another error type, returned" "$(chk 'f=a(n:i64):i64!$rec{let v=mt bs(n){$ok:v v;$err:e <e};<v};')" 'E4031:i64!$rec:str'
expect "a std error, yielded" "$(chk 'f=a(x:$str):i64!$rec{<mt s.toint(x){$ok:v v;$err:e e}};')" "E4011:i64:parseerr"
expect "a call that yields the error" "$(chk 'f=a(n:i64):i64!$rec{let q=mt bad(n){$ok:v v;$err:e t(e)};<q};')" "E4011:i64:rec"

# what raises, raises
raise() {   # <name> <function a(n)>: the caller of a(8) and a(0)
    printf '%s\n%s\n' "${H}" "$2" > r.tk
    printf '%s\n' 'f=main():i64{io.println(mt a(8){$ok:v "OK \(v)";$err:e "err"});io.println(mt a(0){$ok:v "OK \(v)";$err:e "err"});<0};' >> r.tk
    rm -f r
    "${TKC}" -O0 r.tk --out r > r.out 2>&1
    expect "raises: $1" "$(if [ -x r ]; then ./r 2>&1 | tr '\n' ' '; else head -c 300 r.out; fi)" "$3"
}
raise "let-bound, only the error yielded" 'f=a(n:i64):i64!$rec{let q=mt bad(n){$ok:v <v;$err:e e};<q};' "err OK 5 "
raise "nested, only the error yielded" 'f=a(n:i64):i64!$rec{<mt bad(n){$ok:v <v;$err:e mt bad(n+1){$ok:v <v;$err:z z}}};' "err OK 5 "
raise "an if of errors" 'f=a(n:i64):i64!$rec{<mt bad(n){$ok:v <v;$err:e if(n>3){e}el{$rec{x:1;y:2}}}};' "err OK 5 "
raise "a record in a returned match" 'f=a(n:i64):i64!$rec{<mt bad(n){$ok:v v;$err:e e}};' "err OK 5 "
raise "a str in a returned match" 'f=a(n:i64):i64!$str{<mt bs(n){$ok:v v;$err:e e}};' "err OK 5 "
raise "a scalar in a returned match" 'f=a(n:i64):$str!i64{<mt bi(n){$ok:v v;$err:e e}};' "err OK five "
raise "a returned str" 'f=a(n:i64):i64!$str{let v=mt bs(n){$ok:v v;$err:e <e};<v};' "err OK 5 "
raise "a returned scalar" 'f=a(n:i64):$str!i64{let v=mt bi(n){$ok:v v;$err:e <e};<v};' "err OK five "
raise "a returned str from a nested arm" 'f=a(n:i64):i64!$str{mt bs(n){$ok:v <v;$err:e mt bs(n){$ok:z <z;$err:g <e}};<0};' "err OK 5 "
raise "the literal it is wrapped in" 'f=a(n:i64):i64!$oth{let v=mt bad(n){$ok:v v;$err:e <$oth{q:e.x}};<v};' "err OK 5 "
raise "a scalar filler stays an ok value" 'f=a(n:i64):i64!$rec{let v=mt bad(n){$ok:v v;$err:e 0-1};<v};' "OK -1 OK 5 "

echo
echo "C2703_error_binding_is_typed: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
