#!/usr/bin/env bash
# C2736_mut_holds_one_error_type.sh -- a `mut` begun with a plain value and
# assigned a fallible one holds that one's union, error type and all (story
# 127.725).
#
# THE DEFECT.  `let r=mut.0;r=bad(n)` has no type of its own to the checker, so
# nothing asked which error r held.  `<r` from a function with another error
# type lost the payload (an empty message), trapped (RT010) or made the
# caller's `$err:e e.x` read a nil (RT005); two branches could give r two
# error types; and `$err:e e` of such an r was untyped.
#
# NOW r holds the union of its first assignment that can reach the use.  A
# later assignment, a return or an enclosing `if`/`mt` with another error type
# is refused, as it is for a `let`.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- 13 red:
# all but the "stays" rows.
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
returned, a user record into a str|E4031:i64!$str:i64!$rec|f=a(n:i64):i64!$str{let r=mut.0;r=bad(n);<r};
returned, a user record into another|E4031:i64!$rec2:i64!$rec|f=a(n:i64):i64!$rec2{let r=mut.0;r=bad(n);<r};
returned, a miss into a record|E4031:i64!$rec:i64!$err|f=a(n:i64):i64!$rec{let m=@("a":1);let r=mut.0;r=m.get("z");<r};
returned, a std error|E4031:i64!$rec:i64!$parseerr|f=a(p:$str):i64!$rec{let r=mut.0;r=s.toint(p);<r};
returned from a closure|E4031:i64!$str:i64!$rec|f=a(n:i64):i64!$str{let g=fn(k:i64):i64!$str{let r=mut.0;r=bad(k);<r};<g(n)};
returned above the assignment, in a loop|E4031:i64!$str:i64!$rec|f=a(n:i64):i64!$str{let r=mut.0;lp(let i=0;i<9;i=i+1){if(i>3){<r};r=bad(i)};<0};
assigned two error types|E4031:i64!$rec:i64!$str|f=a(n:i64):i64{let r=mut.0;if(n>3){r=bad(n)}el{r=bs(n)};<mt r{$ok:v v;$err:e 0}};
assigned two error types, one a miss|E4031:i64!$rec:i64!$err|f=a(n:i64):i64{let m=@("a":1);let r=mut.0;r=bad(n);r=m.get("z");<mt r{$ok:v v;$err:e 0}};
two error types from an if|E4011:i64!$rec:i64!$str|f=a(n:i64):i64{let r=mut.0;r=bad(n);let k=mt r{$ok:v v;$err:e 0};let q=mut.0;q=bs(n);let j=mt q{$ok:v v;$err:e 0};<mt (if(n>3){r}el{q}){$ok:v v;$err:e 0}};
the error is typed|E4011:i64:str|f=a(n:i64):i64{let r=mut.0;r=bs(n);let v=mt r{$ok:v 1;$err:e e};<v};
a missing error variant|E4010:an arm for every variant:missing|f=a(n:i64):$str{let r=mut.0;r=bm(n);<mt r{$ok:v "ok";$a:x "a"}};
it stays: the same error|ok|f=a(n:i64):i64!$rec{let r=mut.0;r=bad(n);<r};
it stays: returned plain before the assignment|ok|f=a(n:i64):i64!$str{let r=mut.0;if(n<0){<r};r=bad(n);<mt r{$ok:v v;$err:e 0}};
it stays: itself or a union|ok|f=a(n:i64):i64!$rec{let r=mut.0;lp(let i=0;i<9;i=i+1){r=if(i<n){r}el{bad(i)}};<r};
it stays: a plain value again|ok|f=a(n:i64):i64!$rec{let r=mut.0;r=bad(n);if(n>99){r=0};<r};
L

# Each use of a `mut` asks what its assignments hold; asked anew every time, a
# thousand of them did not finish; asked by a walk of the whole function, 1,200
# took 85 s and 2,400 ran into the guard (127.786).  tk_run is the hang guard.
python3 - > many.tk <<'EOP'
print('m=many;f=q(n:i64):i64!$str{<n};f=main():i64!$str{let r=mut.0;'
      + 'r=mt q(1){$ok:v v;$err:e r};' * 2400 + '<r};')
EOP
expect "it stays: 2400 assignments that read it" \
    "$(tk_run "${TKC}" --check many.tk > many.out 2>&1; echo "rc $?")" "rc 0"

cat > run.tk <<'EOF'
m=run;
i=io:std.io;
i=s:std.str;
t=$rec{x:i64;y:i64};
t=$rs{m:$str};
t=$sm{$a:i64;$b:$str};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bm(n:i64):i64!$sm{if(n>3){<$sm{$b:"bb"}};if(n>0){<$sm{$a:n}};<0};
f=q1(n:i64):i64!$rec{let r=mut.0;lp(let i=0;i<9;i=i+1){r=if(i<n){r}el{bad(i)}};<r};
f=q2(n:i64):$str{let r=mut.0;r=bad(n);<mt r{$ok:v "ok \(v)";$err:e "err \(e.x+100)"}};
f=q3(n:i64):$str{let r=mut.0;r=bm(n);<mt r{$ok:v "ok \(v)";$a:x "a \(x)";$b:x "b \(x)"}};
f=q4(p:$str):i64!$rs{let r=mut.0;r=s.toint(p);<r!$rs};
f=main():i64{
  io.println(mt q1(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  io.println(q2(7));io.println(q2(0));
  io.println(q3(9));io.println(q3(2));io.println(q3(0));
  io.println(mt q4("zz"){$ok:v "ok \(v)";$err:e if(e.m.len>0){"message"}el{"empty"}});
  <0
};
EOF
for o in -O0 -O2; do
    rm -f run; "${TKC}" "${o}" run.tk --out run > run.log 2>&1
    expect "the payload arrives ${o}" "$(./run 2>&1 | tr '\n' '|')" "err 8|err 107|ok 0|b bb|a 2|ok 0|message|"
done

echo
echo "C2736_mut_holds_one_error_type: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
