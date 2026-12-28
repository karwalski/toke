#!/usr/bin/env bash
# C2731_union_where_it_cannot_go.sh -- a fallible value is refused where only
# its value could be kept: in a literal's element, a constructor's payload and
# a closure's capture, a closure with no return type, a `.map` and a
# module-level binding, and in a return of another error type; and the `e` of a
# map lookup's miss is a `$none`, not an untyped 0 (story 127.725).
#
# THE DEFECT.  `@(bad(n))`, `<$ok(bad(n))` and a closure that captured
# `let r=bad(n)` kept the zero filler and lost the error, and
# `let q=mt m.get("z"){$ok:v v;$err:e e}` gave ok 0 on a miss.  A lookup
# returned as `T!$rec` was not judged; its miss has no $rec to give.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- 23 red:
# all but the "stays" rows, "a later array element" and "another error type".
#
# Story: 127.725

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
an array element|E4031:i64:i64!$rec|f=a(n:i64):i64{let x=@(bad(n));<x.len as i64};
a later array element|E4031:i64:i64!$rec|f=a(n:i64):i64{let x=@(1;bad(n));<x.len as i64};
an array element, let-bound|E4031:i64:i64!$rec|f=a(n:i64):i64{let r=bad(n);let x=@(r);<x.len as i64};
a map value|E4031:i64:i64!$rec|f=a(n:i64):i64{let x=@("k":bad(n));<x.len as i64};
a std array element|E4031:i64:i64!$parseerr|f=a(x:$str):i64{let q=@(s.toint(x));<q.len as i64};
an $ok payload|E4031:i64:i64!$rec|f=a(n:i64):i64!$rec{<$ok(bad(n))};
a capture|E4031:i64:i64!$rec|f=a(n:i64):i64!$rec{let r=bad(n);let g=fn():i64!$rec{<r};<g()};
a capture, matched|E4031:i64:i64!$rec|f=a(n:i64):i64{let r=bad(n);let g=fn():i64{<mt r{$ok:v v;$err:e e.x}};<g()};
a closure with no return type|E4031:i64:i64!$rec|f=a(n:i64):i64{let g=fn(k:i64){<bad(k)};<g(n)};
.map of a fallible function|E4031:(i64):R:(i64):i64!$rec|f=a(n:i64):i64{let x=@(1;2);let y=x.map(&bad);<y.get(0)};
another error type|E4031:i64!$rec:i64!$str|f=a(n:i64):i64!$rec{<bs(n)};
a lookup returned as T!$rec|E4031:i64!$rec:i64!$err|f=a(m:@($str:i64)):i64!$rec{<m.get("z")};
a lookup returned as T!$str|E4031:i64!$str:i64!$err|f=a(m:@($str:i64)):i64!$str{<m.get("z")};
a lookup beside another error|E4011:i64!$err:i64!$rec E4031:i64!$rec:i64!$err|f=a(m:@($str:i64);n:i64):i64!$rec{<if(n>3){m.get("z")}el{bad(0)}};
an arm yielding one beside a value|E4011:i64:i64!$rec|f=a(n:i64):i64!$rec{<mt bs(n){$ok:v 5;$err:e bad(n)}};
the e of a miss, let-bound|E4031:i64!$rec:none|f=a(m:@($str:i64)):i64!$rec{let q=mt m.get("z"){$ok:v v;$err:e e};<q};
the e of a miss, yielded|E4031:i64!$rec:none|f=a(m:@($str:i64)):i64!$rec{<mt m.get("z"){$ok:v v;$err:e e}};
the e of a miss, returned|E4031:i64!$rec:none|f=a(m:@($str:i64)):i64!$rec{<mt m.get("z"){$ok:v v;$err:e <e}};
the e of a $none error, let-bound|E4011:i64:none|f=a(n:i64):i64!$none{let q=mt nn(n){$ok:v v;$err:e e};<q};
it stays: an unwrapped element|ok|f=a(n:i64):i64!$rec{let x=@(bad(n)!$rec);<x.get(0)};
it stays: a closure over the unwrapped value|ok|f=a(n:i64):i64!$rec{let r=bad(n)!$rec;let g=fn():i64{<r};<g()};
it stays: a closure's own union|ok|f=a(n:i64):i64!$rec{let g=fn(k:i64):i64!$rec{let r=bad(k);<r};<g(n)!$rec};
it stays: a match that ignores e|ok|f=a(m:@($str:i64)):i64{<mt m.get("z"){$ok:v v;$err:e 0}};
it stays: a miss raised as $none|ok|f=a(m:@($str:i64)):i64!$none{<m.get("z")!$none};
it stays: a miss turned into a $rec|ok|f=a(m:@($str:i64)):i64!$rec{<mt m.get("z"){$ok:v v;$err:e <$rec{x:1;y:1}}};
L

# the first line of each program is a module-level `let`, which comes before
# the functions
HF="${H}"
while IFS='|' read -r name want glob body; do
    H="${HF%%f=bad*}${glob}
f=bad${HF#*f=bad}"
    expect "${name}" "$(chk "${body}")" "${want}"
done <<'L'
a module-level let|E4031:i64:i64!$rec|let g=bad(3);|f=a(n:i64):i64!$rec{<5};
a module-level let of a std call|E4031:i64:i64!$parseerr|let g=s.toint("zz");|f=a(n:i64):i64!$rec{<5};
a module-level mut, assigned and returned|E4031:i64:i64!$rec|let g=mut.0;|f=a(n:i64):i64!$rec{g=bad(n);<g};
a module-level mut, assigned and matched|E4031:i64:i64!$rec|let g=mut.0;|f=a(n:i64):i64{g=bad(n);<mt g{$ok:v v;$err:e 0}};
a module-level mut, assigned from an if|E4031:i64:i64!$rec|let g=mut.0;|f=a(n:i64):i64{g=if(n>1){bad(n)}el{bad(0)};<g};
a module-level mut, assigned a lookup|E4031:i64:i64!$err|let g=mut.0;|f=a(n:i64):i64{let m=@("a":1);g=m.get("z");<g};
it stays: a module-level mut assigned the value|ok|let g=mut.0;|f=a(n:i64):i64!$rec{g=bad(n)!$rec;<g};
it stays: a module-level let of a match|ok|let g=mt bad(3){$ok:v v;$err:e 0};|f=a(n:i64):i64{<g};
it stays: a local of that name|ok|let g=mut.0;|f=a(n:i64):i64!$rec{let g=mut.0;g=bad(n);<g};
L

echo
echo "C2731_union_where_it_cannot_go: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
