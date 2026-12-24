#!/usr/bin/env bash
# C2702_call_a_calls_result.sh -- a call whose callee is an expression calls
# the function value that expression yields (story 127.713).
#
# THE DEFECT.  `mk(2)()` passed --check and did not build: the emitter took
# the callee's token for a name and wrote `call @(` (E9003).  With one
# argument it was worse: `mk(2)(5)`, `fs.get(0)(4)` and `(if(c){f}el{g})(3)`
# fell into the variant-constructor path and answered the ARGUMENT, and a call
# of a value that is no function (`let x=3;x(2)`, `n(1)(2)`) did the same.
#
# NOW: the callee is typed; a function value is called through, its arguments
# judged (E4026, E4031) as for a named one, and a closure made for that call
# is released after it.  Any other value is E4031, "not a function value".
#
# Negative control: TKC=<integrate/wave-ii-1224 d33336ae's toke>.
#
# Story: 127.713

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

cat > a.tk <<'E'
m=a;
i=io:std.io;
t=$pt{x:i64;s:$str};
f=mk(k:i64):(i64):i64{<fn(x:i64):i64{<x+k}};
f=mkf(k:f64):(f64):f64{<fn(x:f64):f64{<x*k}};
f=mks(k:$str):():$str{<fn():$str{<k}};
f=mk2(k:i64):(i64):(i64):i64{<fn(x:i64):(i64):i64{<fn(y:i64):i64{<x*100+y*10+k}}};
f=dbl(x:i64):i64{<x*2};
f=ref():(i64):i64{<&dbl};
f=bad(x:i64):i64!$str{if(x>3){<$err("big")};<x};
f=pr(x:i64):i64!$str{let q=@(&bad);let v=q.get(0)(x)!$str;<v+1};
f=mkp():(i64):$pt{<fn(x:i64):$pt{<$pt{x:x;s:"s\(x)"}}};
f=mka():(i64):@(i64){<fn(x:i64):@(i64){<@(x;x+1)}};
f=mkb():(i64):bool{<fn(x:i64):bool{<x>2}};
f=main():i64{
  io.println("\(mk(2)(5)) \(mkf(2.5)(2.0)) \(mks("yo")())");
  let s=mks("hey")();io.println(s);
  io.println("\(mk2(3)(4)(5)) \(ref()(21)) \(mk(1)(mk(2)(3)))");
  let me=@(&bad);
  io.println("\(mt me.get(0)(9){$ok:v v;$err:e 0-1}) \(mt me.get(0)(2){$ok:v v;$err:e 0-1})");
  io.println("\(mt pr(9){$ok:v "ok";$err:e e}) \(mt pr(1){$ok:v "ok";$err:e e})");
  io.println("\(mkp()(3).x) \(mkp()(4).s)");let p=mkp()(5);io.println("\(p.x)\(p.s)");
  io.println("\(mka()(3).get(1)) \(mka()(3).len)");
  if(mkb()(3)){io.println("t")};
  let fs=@(mk(1);mk(2));let z=6;
  io.println("\(fs.get(1)(5)) \(fs.get(0)(5)) \((if(z>0){mk(10)}el{mk(20)})(1))");
  mk(1)(1);
  let t=mut.0;
  lp(let j=0;j<200000;j=j+1){t=t+mk(j)(1)-j};
  io.println("\(t)");
  <0};
E
WANT='7 5 yo
hey
453 42 6
-1 2
big ok
3 s4
5s5
4 2
t
7 6 11
200000
rc=0'
for o in -O0 -O2; do
    rm -f a
    "${TKC}" "${o}" a.tk --out a > a.out 2>&1
    expect "calls through a call's result, ${o}" \
        "$(if [ -x a ]; then ./a 2>&1; echo "rc=$?"; else head -c 300 a.out; fi)" "${WANT}"
done

# a closure made for one call is released after it: 3,000,000 would hold ~140 MB
cat > m.tk <<'E'
m=m;
f=mk(k:i64):(i64):i64{<fn(x:i64):i64{<x+k}};
f=main():i64{let t=mut.0;lp(let j=0;j<3000000;j=j+1){t=t+mk(j)(1)-j};<t-3000000};
E
maxrss_kb() {   # BIN -> peak RSS in KiB, or empty
    if [ "$(uname)" = "Darwin" ]; then
        /usr/bin/time -l "$1" 2>&1 >/dev/null | awk '/maximum resident set size/{print int($1/1024)}'
    elif [ -x /usr/bin/time ]; then
        /usr/bin/time -v "$1" 2>&1 >/dev/null | awk -F': ' '/Maximum resident set size/{print $2}'
    fi
}
"${TKC}" -O0 m.tk --out mb > m.out 2>&1
if [ -x mb ]; then ./mb; rc=$?; kb="$(maxrss_kb ./mb)"; else rc=nobuild; kb=0; fi
expect "the called closure is released" \
    "$([ "${rc}" = 0 ] && [ "${kb:-0}" -lt 20480 ] && echo ok || echo "rc=${rc} ${kb} KiB")" "ok"

chk() {   # the errors as "line:code:expected:got", a space between
    printf '%s\n' "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1
    python3 - <<'PY'
import json
out = []
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error":
        out.append("%s:%s:%s:%s%s" % (j["pos"]["line"], j["error_code"], j.get("expected", ""),
                                      j.get("got", ""), ":fix" if "fix" in j else ""))
print(" ".join(out) or "ok")
PY
}
expect "arguments are judged; a value that is no function is refused" "$(chk 'm=a;
f=mk(k:i64):(i64):i64{<fn(x:i64):i64{<x+k}};
f=n(k:i64):i64{<k};
f=main():i64{let x=3;
let a=mk(2)();
let b=mk(2)("x");
let c=n(1)(2);
let d=x(2);
<0};')" "5:E4026:1:0 6:E4031:i64:str 7:E4031:a function value:i64 8:E4031:a function value:i64"

echo
echo "C2702_call_a_calls_result: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
