#!/usr/bin/env bash
# C2732_arm_bound_function_value.sh -- a function value an `mt` arm binds is
# called, and the call is judged (story 127.726).
#
# THE DEFECT.  `mt m.get("k"){$ok:g g(n);$err:z 0}` answered n: the checker
# did not know the signature of an arm's binding, so the emitter lowered the
# call as its argument.  With a str result the program read that argument as a
# pointer (exit 139).  `g("x")` on an (i64):i64, and `g(n)` on an i64, checked
# clean.  A name an outer closure or function also had was called instead.
#
# Negative control: TKC=<integrate/wave-iii-1224 1617a97a's toke> -- all red.
#
# Story: 127.726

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
t=$op{$bin:(i64;i64):i64;$un:(i64):f64;$nm:$str};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("boom")};<0};
f=bi(n:i64):$str!i64{if(n>0){<$err(7)};<"q"};
f=bm(n:i64):i64!$sm{if(n>0){<$sm{$a:n}};<0};
f=nn(n:i64):i64!$none{if(n>0){<$none{}};<0};
f=dbl(n:i64):i64{<n*2+1};
f=nm(n:i64):f64{<1.5};
f=bl(n:i64):bool{<n>3};
f=ms(n:i64):$str{<"s\(n)"};
f=add(a:i64;b:i64):i64{<a+b};
f=g(n:i64):$str{<"module g"};
f=ap(o:$op):f64{<mt o{$bin:h h(2;3) as f64;$un:h h(1);$nm:s 0.25}};
f=fin(o:$op):(i64;i64):i64!$str{<mt o{$bin:h h;$nm:s $err("no");$un:h $err("un")}};'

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

# run <-O> <functions> <statements of main> -- its output, space separated
run() {
    printf '%s\n%s\nf=main():i64{%s;<0};\n' "${H}" "$2" "$3" > r.tk; rm -f r
    tk_build "${TKC}" --allow-all "$1" r.tk --out r > r.out 2>&1
    if [ -x r ]; then tk_run ./r 2>&1 | tr '\n' ' '; else printf 'build-failed '; head -c 300 r.out; fi
}

for O in -O0 -O2; do
while IFS='|' read -r name want fns main; do expect "${name} ${O}" "$(run "${O}" "${fns}" "${main}")" "${want} "; done <<'L'
from a map|17||let m=@("k":&dbl);io.println("\(mt m.get("k"){$ok:q q(8);$err:z 0})")
a lookup bound first|17||let m=@("k":&dbl);let r=m.get("k");let v=mt r{$ok:q q(8);$err:z 0};io.println("\(v)")
a str result|s8||let m=@("k":&ms);io.println(mt m.get("k"){$ok:q q(8);$err:z ""})
an f64 result|1.5||let m=@("k":&nm);let v=mt m.get("k"){$ok:q q(8);$err:z 0.0};io.println("\(v)")
a bool result|true||let m=@("k":&bl);let v=mt m.get("k"){$ok:q q(8);$err:z false};io.println("\(v)")
a closure|13||let k=5;let m=@("k":fn(x:i64):i64{<x+k});io.println("\(mt m.get("k"){$ok:q q(8);$err:z 0})")
in an interpolation|v s8||let m=@("k":&ms);io.println(mt m.get("k"){$ok:q "v \(q(8))";$err:z ""})
yielded, and called|17||let m=@("k":&dbl);let w=mt m.get("k"){$ok:q q;$err:z &dbl};io.println("\(w(8))")
captured|s8||let m=@("k":&ms);let b=mt m.get("k"){$ok:w fn(x:i64):$str{<w(x)};$err:z fn(x:i64):$str{<"no"}};io.println(b(8))
a module function has the name|17||let m=@("k":&dbl);io.println("\(mt m.get("k"){$ok:g g(8);$err:z 0})")
a closure in force has the name|1.5 1008||let m=@("k":&nm);let g=fn(x:i64):i64{<x+1000};let v=mt m.get("k"){$ok:g g(8);$err:z 0.0};io.println("\(v) \(g(8))")
a reference in force has the name|1.5 17||let m=@("k":&nm);let h=&dbl;let v=mt m.get("k"){$ok:h h(8);$err:z 0.0};io.println("\(v) \(h(8))")
a sum's payload|5 1.5 0.25||io.println("\(ap($op{$bin:&add})) \(ap($op{$un:&nm})) \(ap($op{$nm:"x"}))")
the value of T!E|7||io.println("\(mt fin($op{$bin:&add}){$ok:q q(2;5);$err:e 0})")
a fallible one, its error|0-8 0|f=a(n:i64):i64{let m=@("k":&bad);<mt m.get("k"){$ok:q mt q(n){$ok:v v;$err:e e.x};$err:z 1}};|io.println("0-\(a(8)) \(a(0))")
L
done
table <<'L'
a wrong argument|E4031:i64:str|f=a(n:i64):i64{let m=@("k":&dbl);<mt m.get("k"){$ok:q q("x");$err:z 0}};
an argument too many|E4026:1:2|f=a(n:i64):i64{let m=@("k":&dbl);<mt m.get("k"){$ok:q q(n;n);$err:z 0}};
not a function value|E4031:a function value:a value of unknown type|f=a(n:i64):i64{let m=@("k":3);<mt m.get("k"){$ok:q q(n);$err:z 0}};
L

echo
echo "C2732_arm_bound_function_value: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
