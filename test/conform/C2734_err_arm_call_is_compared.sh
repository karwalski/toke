#!/usr/bin/env bash
# C2734_err_arm_call_is_compared.sh -- a call in an `$err` arm is compared with
# the other arm when the match's value is used (story 127.724).
#
# THE DEFECT.  An `$err` arm whose body is a call yielding a scalar was taken
# for one made for its effect and never compared.  With `$ok:v v` a str,
# `let v=mt g(1){$ok:v v;$err:e cnt()};v.len` used cnt's 7 as a pointer
# (exit 139); beside an f64 it was a bit pattern, beside a bool it was false.
#
# NOW it is E4011, as for any other arm.  A match standing as a statement
# discards both values and may mix them; `$err:e <failed(e)` leaves the
# function instead of supplying a value.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- 22 red:
# all but the "stays" rows.  The getor, contains and `!` rows were missed at
# first (review): infer() has no type for them, and an unknown arm was skipped.
#
# Story: 127.724

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
export TKC="${TKC:-${REPO_ROOT}/toke}"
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
i=fl:std.file;
t=$rec{x:i64;y:i64};
t=$sm{$a:i64;$b:$str};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"q"};
f=bm(n:i64):i64!$sm{if(n>0){<$sm{$a:n}};<0};
f=nn(n:i64):i64!$none{if(n>0){<$none{}};<0};
f=ss(n:i64):$str!$str{if(n>0){<$err("x")};<"abc"};
f=rr(n:i64):$rec!$str{if(n>0){<$err("x")};<$rec{x:1;y:2}};
f=bf(n:i64):f64!$rec{if(n>0){<$rec{x:n;y:1}};<1.5};
f=bb(n:i64):bool!$rec{if(n>0){<$rec{x:n;y:1}};<false};
f=cnt():i64{<7};
f=fr(x:$str):bool{<false};
f=ff():f64{<7.5};
f=sf():$str{<"d"};'

# chk <functions> -- "<code>:<expected>:<got>[:fix] ..", or "ok"
chk() {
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
table() { while IFS='|' read -r name want body; do expect "${name}" "$(chk "${body}")" "${want}"; done; }

table <<'L'
an i64 beside a str, let|E4011:str:i64|f=a(n:i64):u64{let v=mt ss(n){$ok:v v;$err:e cnt()};<v.len};
an i64 beside a str, returned|E4011:str:i64|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e cnt()}};
an i64 beside a record|E4011:rec:i64|f=a(n:i64):i64{let v=mt rr(n){$ok:v v;$err:e cnt()};<v.x};
a bool beside a str|E4011:str:bool|f=a(n:i64):$str{let v=mt ss(n){$ok:v v;$err:e fr(e)};<v};
an i64 beside an f64|E4011:f64:i64|f=a(n:i64):f64{<mt bf(n){$ok:v v;$err:e cnt()}};
an i64 beside a bool|E4011:bool:i64|f=a(n:i64):bool{<mt bb(n){$ok:v v;$err:e cnt()}};
a bool beside an i64|E4011:i64:bool|f=a(n:i64):i64{<mt bs(n){$ok:v v;$err:e fr(e)}};
an f64 beside an i64|E4011:i64:f64|f=a(n:i64):i64{<mt bs(n){$ok:v v;$err:e ff()}};
a std call beside a str|E4011:str:u64|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e s.len(e)}};
it stays: a statement|ok|f=a(n:i64):$str{mt ss(n){$ok:v io.println(v);$err:e cnt()};<"d"};
it stays: a statement in parentheses|ok|f=a(n:i64):$str{(mt ss(n){$ok:v 0;$err:e fr(e)});<"d"};
it stays: a call of the arm's type|ok|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e sf()}};
it stays: a returned call|ok|f=a(n:i64):bool{let v=mt ss(n){$ok:v v;$err:e <fr(e)};<v.len>0};
a map's getor|E4011:str:i64|f=a(m:@($str:i64)):$str{<mt ss(1){$ok:v v;$err:e m.getor("k";1)}};
a map's getor beside a record|E4011:rec:i64|f=a(m:@($str:i64)):i64{let v=mt rr(1){$ok:v v;$err:e m.getor("k";1)};<v.x};
a getor written first|E4011:i64:str|f=a(m:@($str:i64)):$str{<mt ss(1){$err:e m.getor("k";1);$ok:v v}};
a getor of records|E4011:str:rec|f=a(m:@($str:$rec)):$str{<mt ss(1){$ok:v v;$err:e m.getor("k";$rec{x:1;y:2})}};
an array's contains|E4011:str:bool|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e @(1;2).contains(1)}};
an array's indexof|E4011:str:i64|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e @(1;2).indexof(1)}};
a str's starts|E4011:str:bool|f=a(n:i64):$str{<mt ss(n){$ok:v v;$err:e e.starts("a")}};
a std call with !|E4011:str:i64|f=a(n:i64):$str!$parseerr{let v=mt ss(n){$ok:v v;$err:e s.toint("7")!$parseerr};<v};
a user call with !|E4011:str:i64|f=a(n:i64):$str!$rec{let v=mt ss(n){$ok:v v;$err:e bad(0)!$rec};<v};
arithmetic on a getor|E4011:str:i64|f=a(m:@($str:i64)):$str{<mt ss(1){$ok:v v;$err:e m.getor("k";1)+1}};
a let of a getor|E4011:str:i64|f=a(m:@($str:i64)):$str{let k=m.getor("k";1);<mt ss(1){$ok:v v;$err:e k}};
a counter|E4011:str:i64|f=a(n:i64):$str{let k=mut.1;k=k+n;<mt ss(n){$ok:v v;$err:e k}};
an if of getors|E4011:str:i64|f=a(m:@($str:i64)):$str{<mt ss(1){$ok:v v;$err:e if(1>0){m.getor("k";1)}el{m.getor("j";2)}}};
an if branch|E4011:str:i64|f=a(m:@($str:i64)):$str{<if(m.len>3){"a"}el{m.getor("k";1)}};
it stays: a getor of the arm's type|ok|f=a(m:@($str:$str)):$str{<mt ss(1){$ok:v v;$err:e m.getor("k";"d")}};
it stays: a getor beside an i64|ok|f=a(m:@($str:i64)):i64{<mt bs(1){$ok:v v;$err:e m.getor("k";1)}};
it stays: a length beside an i64|ok|f=a(n:i64):i64{<mt bs(n){$ok:v v;$err:e s.len(e)}};
it stays: contains beside a bool|ok|f=a(n:i64):bool{<mt bb(n){$ok:v v;$err:e @(1;2).contains(1)}};
it stays: f64 arithmetic on an untyped operand|ok|f=a(m:@($str:$f64)):f64{let t=mut.0.0;t=t+m.getor("k";1.0);<if(m.len>0){t/(m.len as f64)}el{0.0}};
it stays: a statement with a getor|ok|f=a(m:@($str:i64)):$str{mt ss(1){$ok:v io.println(v);$err:e m.getor("k";1)};<"d"};
L

echo
echo "C2734_err_arm_call_is_compared: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
