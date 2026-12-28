#!/usr/bin/env bash
# C2735_reraise_keeps_a_payload.sh -- `!` re-raises an error only into an error
# type that can hold it: a std sum or a map lookup's miss into a record, and
# any two of a str, a scalar, `$none` and a named type, are E4076 (story
# 127.696).
#
# THE DEFECT.  127.587 and 127.631 left these: `file.read(p)!$rec` checked
# clean and re-raised a nil, so the caller's `$err:e e.x` trapped RT005; so did
# `m.get(k)!$rec`, and a user function's str, scalar or $none error into a
# record.  A record into a str arrived as "", into a scalar as 0.
#
# `!$none` stays: that error type has no payload to lose.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- 24 red:
# all but the "stays" rows.  A `mut` begun with a plain value and a function
# value read from a container were missed at first (review).
#
# Story: 127.696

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
t=$rec2{p:i64;q:i64};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"q"};
f=bm(n:i64):i64!$sm{if(n>0){<$sm{$a:n}};<0};
f=nn(n:i64):i64!$none{if(n>0){<$none{}};<0};'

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
a std sum into a record|E4076:$rec:$fileerr|f=a(p:$str):i64!$rec{let v=fl.read(p)!$rec;<1};
a std sum, let-bound|E4076:$rec:$fileerr|f=a(p:$str):i64!$rec{let r=fl.read(p);let v=r!$rec;<1};
a std sum into a str|E4076:str:$fileerr|f=a(p:$str):i64!$str{let v=fl.read(p)!$str;<1};
a std sum into a scalar|E4076:i64:$fileerr|f=a(p:$str):$str!i64{let v=fl.read(p)!i64;<v};
a std record into a str|E4076:str:$parseerr|f=a(p:$str):i64!$str{let v=s.toint(p)!$str;<v};
a miss into a record|E4076:$rec:a map lookup's miss|f=a(m:@($str:i64)):i64!$rec{let v=m.get("z")!$rec;<v};
a miss into a str|E4076:str:a map lookup's miss|f=a(m:@($str:i64)):i64!$str{let v=m.get("z")!$str;<v};
a miss into a scalar|E4076:i64:a map lookup's miss|f=a(m:@($str:$str)):$str!i64{let v=m.get("z")!i64;<v};
a user record into a str|E4076:str:$rec|f=a(n:i64):i64!$str{let v=bad(n)!$str;<v};
a user str into a record|E4076:$rec:str|f=a(n:i64):i64!$rec{let v=bs(n)!$rec;<v};
a user scalar into a record|E4076:$rec:i64|f=a(n:i64):$str!$rec{let v=bi(n)!$rec;<v};
a user scalar into a str|E4076:str:i64|f=a(n:i64):$str!$str{let v=bi(n)!$str;<v};
a user $none into a record|E4076:$rec:$none|f=a(n:i64):i64!$rec{let v=nn(n)!$rec;<v};
a user str into a sum|E4076:$sm:str|f=a(n:i64):i64!$sm{let v=bs(n)!$sm;<v};
it stays: a user sum into a record|E4076:$rec:$sm|f=a(n:i64):i64!$rec{let v=bm(n)!$rec;<v};
it stays: a std sum into $none|ok|f=a(p:$str):i64!$none{let v=fl.read(p)!$none;<1};
it stays: a miss into $none|ok|f=a(m:@($str:i64)):i64!$none{let v=m.get("z")!$none;<v};
it stays: a user record into $none|ok|f=a(n:i64):i64!$none{let v=bad(n)!$none;<v};
it stays: a str into a str|ok|f=a(n:i64):i64!$str{let v=bs(n)!$str;<v};
it stays: the same std sum|ok|f=a(p:$str):$str!$fileerr{let v=fl.read(p)!$fileerr;<v};
it stays: a record of the same layout|ok|f=a(n:i64):i64!$rec2{let v=bad(n)!$rec2;<v};
a mut begun with a plain value, a miss|E4076:$rec:a map lookup's miss|f=a(n:i64):i64!$rec{let m=@("a":1);let r=mut.0;r=m.get("z");<r!$rec};
a mut begun with a plain value, a user error|E4076:str:$rec|f=a(n:i64):i64!$str{let r=mut.0;r=bad(n);<r!$str};
a mut assigned in a branch|E4076:str:$rec|f=a(n:i64):i64!$str{let r=mut.0;if(n>3){r=bad(n)};<r!$str};
a mut assigned below, in a loop|E4076:str:$rec|f=a(n:i64):i64!$str{let r=mut.0;lp(let i=0;i<3;i=i+1){let v=r!$str;r=bad(i)};<0};
a mut, interpolated|E4076:str:$rec|f=a(n:i64):i64!$str{let r=mut.0;r=bad(n);io.println("\(r!$str)");<0};
a mut in a closure|E4076:str:$rec|f=a(n:i64):i64!$str{let g=fn(k:i64):i64!$str{let r=mut.0;r=bad(k);<r!$str};<g(n)};
an array element called|E4076:str:$rec|f=a(n:i64):i64!$str{let g=@(&bad);<g.get(0)(n)!$str};
a map value called|E4076:str:$rec|f=a(n:i64):i64!$str{let g=@("k":&bad);<g.getor("k";&bad)(n)!$str};
a closure applied where it stands|E4076:str:$rec|f=a(n:i64):i64!$str{<fn(k:i64):i64!$rec{<bad(k)}(n)!$str};
it stays: a mut of the same error|ok|f=a(n:i64):i64!$rec{let r=mut.0;r=bad(n);<r!$rec};
it stays: a mut into $none|ok|f=a(n:i64):i64!$none{let r=mut.0;r=bad(n);<r!$none};
it stays: a mut of the same layout|ok|f=a(n:i64):i64!$rec2{let r=mut.0;r=bad(n);<r!$rec2};
it stays: an element of the same error|ok|f=a(n:i64):i64!$rec{let g=@(&bad);<g.get(0)(n)!$rec};
it stays: byte is u8|ok|f=q(n:i64):i64!byte{if(n>0){<$err(7 as byte)};<0};f=a(n:i64):i64!u8{<q(n)!u8};
L
chk 'f=a(p:$str):i64!$rec{let v=fl.read(p)!$rec;<1};' > /dev/null
expect "the message says why" "$(python3 -c 'import json; print(json.loads(open("c.out").readline())["message"])')" \
  "'!' re-raises the error of std call 'fl.read', of type '\$fileerr', into this function's error type '\$rec'; a variant of a sum cannot become the record '\$rec'. Declare the function '!\$fileerr', or match the error and return a '\$rec' value"

echo
echo "C2735_reraise_keeps_a_payload: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
