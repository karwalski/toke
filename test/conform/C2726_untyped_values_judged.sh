#!/usr/bin/env bash
# C2726_untyped_values_judged.sh -- a record the checker leaves untyped is
# still judged by its type (story 127.714).
#
# THE DEFECT.  infer() gives no type to a record of a module the file does not
# import, to an element of an array or map of another module's records, or to
# the `$ok` value of a map-literal lookup.  127.714 judged those by their
# declared `.tki` spelling only where a call or a binding of one produced the
# value.  Out of an `if`, a match, an array or map literal, a receiver method,
# an accumulator or a call through a function value nothing judged them:
#   - a field was read from whichever record in scope has a field of that name
#     (900 for 500, or a SIGSEGV where it is a str there);
#   - `p.arr().map(f)` took an f over this module's own `$res`, and .filter,
#     .reduce and .sort did too;
#   - `mt d.get("k"){$ok:v mine(v)}` took any record;
#   - a function value took any record as its argument.
# And `.map` / `.reduce` over an array of another module's records had no
# type, so an f64 result printed its bits and a str its address.
#
# Negative control: TKC=<main 613fa47e's toke>, or 1617a97a's.
#
# Story: 127.714

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

# build <opt> <files...> -- the program's output and exit status, or the
# errors as "line:code:expected:got", with ":fix" where one carries a fix.
build() {
    local opt="$1" rc; shift
    rm -f prog
    if "${TKC}" --allow-all "${opt}" "$@" --out prog > c.out 2>&1; then
        ./prog 2>&1; rc=$?; echo "rc=${rc}"
    else
        python3 - <<'PY'
import json
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error":
        print(j["pos"]["line"] if "pos" in j else j.get("line"), j.get("error_code"),
              j.get("expected"), str(j.get("got")) + (":fix" if "fix" in j else ""), sep=":")
PY
    fi
}

cat > pr.tk <<'E'
m=pr;
t=$res{x:i64;y:i64;n:i64;r:f64;s:$str};
t=$sh{$ot:i64;$ci:$res;$sq:i64};
f=mk(n:i64):$res{<$res{x:n;y:900;n:n*100;r:1.5;s:"s\(n)"}};
f=arr():@($res){<@(mk(5);mk(6))};
f=mks(n:i64):$sh{if(n==1){<$sh{$ci:mk(5)}};<$sh{$sq:6}};
f=gv():($res):i64{<fn(r:$res):i64{<r.n}};
E
cat > mid.tk <<'E'
m=mid;
i=p:pr;
f=mk(n:i64):p.$res{<p.mk(n)};
f=arr():@(p.$res){<p.arr()};
f=may(n:i64):p.$res!$str{if(n<0){<$err("no")};<p.mk(n)};
f=mks(n:i64):p.$sh{<p.mks(n)};
f=gv():(p.$res):i64{<p.gv()};
f=gm():(i64):p.$res{<fn(n:i64):p.$res{<p.mk(n)}};
f=take(r:p.$res):i64{<r.n};
f=cnt(a:@(p.$res)):i64{<a.len as i64};
f=ar(s:p.$sh):i64{<mt s{$ot:o 1;$ci:c c.n;$sq:q q}};
E

# 1. a field of a record whose module is not imported: $box has an `n` at
# another offset and a str `s` where pr's is.
{
echo 'm=fr; i=q:mid; t=$box{s:$str;n:i64};'
while IFS= read -r l; do
    i=$((${i:-1} + 1)); echo "f=c${i}():i64{${l}};"
done <<'E'
let v=if(1<2){q.mk(5)}el{q.mk(6)};<v.n
let v=mt q.may(5){$ok:v v;$err:e q.mk(6)};<v.n
<(if(1<2){q.mk(5)}el{q.mk(6)}).n
let a=@(q.mk(7));<a.get(0).n
let d=@("k":q.mk(7));<mt d.get("k"){$ok:v v.n;$err:e 0}
let d=@("k":@("j":q.mk(7)));<mt d.get("k"){$ok:m m.get("j").n;$err:e 0}
let d=@("k":q.arr());<mt d.get("k"){$ok:v v.get(0).n;$err:e 0}
let g=q.gm();<g(7).n
let g=q.gm();let r=g(7);<r.n
let a=q.arr()+q.arr();<a.get(0).n
let a=q.arr().slice(0;1);<a.get(0).n
let l=mut.@();l=l.push(q.mk(7));<l.get(0).n
let v=mut.0;v=q.mk(7);<v.n
let v=mut.0;let t=mut.0;lp(let i=0;i<2;i=i+1){if(i>0){t=v.n};v=q.mk(i)};<t
let s=if(1<2){q.mks(1)}el{q.mks(2)};<mt s{$ci:c 1;$sq:x x}
E
echo 'f=main():i64{<0};'
} > fr.tk
WANT="$(for l in 2 3 4 5 6 7 8 9 10 11 12 13 14 15; do echo "${l}:E4034:a value of an established struct type:pr.\$res"; done
echo '16:E4034:a value of an established type:pr.$sh')"
expect "a field of an unimported type is E4034" "$(build -O0 pr.tk mid.tk fr.tk | sed 's/:\$res$/:pr.$res/;s/:\$sh$/:pr.$sh/')" "${WANT}"

# 2. the function a combinator calls, over another module's array; and
# 3. a record out of a map literal; and
# 4. the argument of a function value
{
echo 'm=co; i=p:pr; i=q:mid; t=$res{n:i64;z:i64}; t=$x{a:i64;b:i64}; t=$y{b:i64;a:i64}; f=mine(r:$res):i64{<r.n}; f=my(r:$y):i64{<r.b};'
i=1
while IFS= read -r l; do
    i=$((i + 1)); echo "f=c${i}():i64{${l}};"
done <<'E'
let m=p.arr().map(fn(r:$res):i64{<r.n});<0
let m=p.arr().map(&mine);<0
let c=fn(r:$res):i64{<r.n};let m=p.arr().map(c);<0
<p.arr().filter(fn(r:$res):bool{<r.n==7}).len as i64
<p.arr().reduce(0;fn(s:i64;r:$res):i64{<s+r.n})
<p.arr().sort(fn(a:$res;b:$res):i64{<a.n-b.n}).len as i64
let xs=p.arr();<xs.filter(fn(r:p.$res):bool{<true}).map(&mine).get(0)
let d=@("k":p.mk(4));<mt d.get("k"){$ok:v mine(v);$err:e 0}
let d=@("k":p.arr());<mt d.get("k"){$ok:v mine(v.get(0));$err:e 0}
let d=@("k":$x{a:7;b:1});<mt d.get("k"){$ok:v my(v);$err:e 0}
let d=@("k":p.mk(4)).set("j";$res{n:1;z:2});<0
let d=@("k":p.mk(4));<p.gv()(d.getor("j";$res{n:1;z:2}))
let g=q.gv();<g($res{n:1;z:2})
let g=p.gv();<g($res{n:1;z:2})
let g:($res):i64=q.gv();<0
let l=mut.@();l=l.push(p.mk(1));<mine(l.get(0))
let v=mut.0;v=$x{a:7;b:1};<my(v)
let h=q.gv();let m=@($res{n:1;z:2}).map(h);<0
<p.arr().map(fn(r:p.$res):i64{<r.nosuch}).get(0)
let v=@(p.mk(1)).get(0);<v.z
let a=if(1<2){p.mk(1)}el{p.mk(2)};let b=a;let c=b;let d=c;let e=d;let g=e;let h=g;let i=h;let j=i;let k=j;let l=if(1<2){k}el{k};<mine(l)
E
echo 'f=main():i64{<0};'
} > co.tk
WANT='2:E4031:(p.res):R:(res):i64
3:E4031:(p.res):R:(res):i64
4:E4031:(p.res):R:(res):i64
5:E4031:(p.res):bool:(res):bool
6:E4031:(i64;p.res):i64:(i64;res):i64
7:E4031:(p.res;p.res):i64:(res;res):i64
8:E4031:(p.res):R:(res):i64
9:E4031:res:p.res
10:E4031:res:p.res
11:E4031:y:x
12:E4031:p.res:res
13:E4031:p.res:res
14:E4031:p.res:res
15:E4031:p.res:res
16:E4031:(res):i64:(p.res):i64
17:E4031:res:p.res
18:E4031:y:x
19:E4031:(res):R:(p.res):i64
20:E4025:a valid field name:nosuch
21:E4025:a valid field name:z
22:E4031:res:p.res'
expect "another type where one is required is E4031" "$(build -O0 pr.tk mid.tk co.tk)" "${WANT}"

# 5. the same shapes with the right types, and a .map / .reduce whose result
# is an f64 or a str
cat > ok.tk <<'E'
m=ok;
i=p:pr;
i=q:mid;
i=io:std.io;
t=$x{a:i64;b:i64};
f=code(r:p.$res):i64{<r.n};
f=main():i64{
  let xs=p.arr();
  io.println("\(xs.map(&code).get(1)) \(xs.map(fn(r:p.$res):i64{<r.x}).get(0)) \(xs.filter(fn(r:p.$res):bool{<r.n>550}).len)");
  io.println("\(xs.reduce(0;fn(s:i64;r:p.$res):i64{<s+r.n})) \(xs.sort(fn(a:p.$res;b:p.$res):i64{<b.n-a.n}).get(0).n)");
  let fs=xs.map(fn(r:p.$res):f64{<r.r});
  io.println("\(fs.get(0)) \(xs.map(fn(r:p.$res):$str{<r.s}).get(1)) \(xs.reduce(0.0;fn(s:f64;r:p.$res):f64{<s+r.r}))");
  let g=q.gv();let m=q.gm();
  io.println("\(g(p.mk(2))) \(g(m(3))) \(q.arr().map(g).get(1)) \(q.take(m(4)))");
  let d=@("k":q.mk(7));
  mt d.get("k"){$ok:v io.println("\(q.take(v)) \(code(v))");$err:e io.println("miss")};
  let l=mut.@();l=l.push(q.mk(7));l=l.push(q.mk(8));
  io.println("\(q.take(l.get(1))) \(q.cnt(l)) \(q.take(if(1<2){q.mk(1)}el{q.mk(2)}))");
  let s=if(1<2){q.mks(1)}el{q.mks(2)};
  let e=@("k":$x{a:7;b:1});
  io.println("\(q.ar(s)) \(mt e.get("k"){$ok:v v.b;$err:e 0}) \(@(p.mk(3)).get(0).n)");
  <0};
E
WANT='600 5 1
1100 600
1.5 s6 3
200 300 600 400
700 700
800 2 100
500 1 300
rc=0'
expect "the right types, -O0" "$(build -O0 pr.tk mid.tk ok.tk)" "${WANT}"
expect "the right types, -O2" "$(build -O2 pr.tk mid.tk ok.tk)" "${WANT}"

echo
echo "C2726_untyped_values_judged: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
