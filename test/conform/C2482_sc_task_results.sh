#!/usr/bin/env bash
# C2482_sc_task_results.sh — `sc E` runs its call as a task and `h()` reads
# the call's result with the call's type, for results of every kind, on any
# number of pool threads (story 127.571, ADR-0017 stage S4).
#
# WHAT THIS CHECKS: each program is built once and run with the default pool,
# TK_SC_WORKERS=0 (every task inline at its read), 1 and 3, and must print the
# same expected text each time:
#   1. results: i64, narrow ints, bool, f64, str, record, array, map, void,
#      function value; a handle through a copy, an array, a map (`getor`), an
#      `mt` and an `if`; a task that is a closure or a function value called;
#      receiver methods and std functions;
#   2. errors: `mt h()` and `h()!$e` see the task's own payload, 300 fallible
#      tasks at once, a std error's payload and message, an error raised on
#      the reader while tasks run inline, and an `$err:e` binding passed to a
#      task, which the starting thread's later errors must not change;
#   3. sharing (O1/O2): the parent appends to and stores into an array and a
#      map that running tasks read; each task sees the value it was given;
#   4. a task of a function in another module: record, f64, bool and `T!$e`
#      results, typed from the interface;
#   5. a user program imports nothing: the pool links implicitly, and
#      --emit-deps names it.
#
# Negative control: on ebde33c0 every build stops with E9036.
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
STDLIB_DIR="${STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2482_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2482: sc task results, errors and sharing (127.571)"
echo "----------------------------------------------------"
# judge <label> <src> [flags..]: ./want is the expected text
judge() {
  local label="$1" src="$2" n rc; shift 2
  if ! "${TKC}" --allow-all "${src}" "$@" -o prog >bld.out 2>&1; then
    fail "${label}: build: $(grep -v '"warning"' bld.out | head -c 400)"; return; fi
  for n in "" 0 1 3; do
    TK_SC_WORKERS="${n}" ./prog >got 2>&1; rc=$?
    if [ "${rc}" -ne 0 ] || ! cmp -s want got; then
      fail "${label}: TK_SC_WORKERS='${n}' rc=${rc}: $(diff want got | head -c 400)"; return; fi
  done
  pass "${label}"
}

cat > a.tk <<'TOKE'
m=a;
i=io:std.io;
t=$pt{x:i64;s:str};
f=fi(x:i64):i64{<x*2};
f=fn8(x:i64):u8{<200 as u8};
f=f32i(x:i64):i32{<(0-x) as i32};
f=fb(x:i64):bool{<x>1};
f=ff(x:f64):f64{<x/2.0};
f=fs(s:str;n:i64):str{<"\(s)-\(n)"};
f=fp(x:i64):$pt{<$pt{x:x;s:"p\(x)"}};
f=fa(n:i64):@i64{let a=mut.@();lp(let i=0;i<n;i=i+1){a=a.append(i*i)};<a};
f=fm(n:i64):@(str:i64){let m=mut.@("k":n);<m};
f=fv(n:i64):void{let q=n+1};
f=mk(n:i64):():i64{<fn():i64{<n+100}};
f=go(g:(i64):i64;x:i64):i64{<g(x)};
f=main():i64{
  sc{
    let a=sc fi(21);let b=sc fn8(1);let c=sc f32i(7);let d=sc fb(2);let e=sc ff(3.0);
    let g=sc fs("s";4);let p=sc fp(9);let r=sc fa(5);let m=sc fm(6);let v=sc fv(1);let k=sc mk(1);
    v();let kg=k();
    io.println("\(a()) \(b()) \(c()) \(d()) \(e()) \(g()) \(p().x)\(p().s) \(r().len) \(r().get(4)) \(m().getor("k";0)) \(kg())");
    let n=5;
    let sq=fn(q:i64):i64{<q*q+n};
    let x=sc sq(3);let y=sc go(sq;2);let z=sc fn():i64{<n*3}();
    let x2=x;
    io.println("\(x()) \(x2()) \(y()) \(z())");
    let hs=mut.@(sc():i64);
    lp(let i=0;i<3;i=i+1){hs=hs.append(sc fi(i))};
    let t=mut.0;
    lp(let i=0;i<hs.len;i=i+1){t=t*10+hs.get(i)()};
    let hm=@("a":sc fi(1);"b":sc fi(2));
    let dd=sc fi(50);
    io.println("\(t) \(hm.getor("a";dd)()) \(hm.getor("zz";dd)())");
    let w=if(n>3){sc fi(8)}el{sc fi(9)};
    io.println("\(w())");
  };
  <0
};
TOKE
printf '42 200 -7 true 1.5 s-4 9p9 5 16 6 101\n14 14 9 15\n24 2 100\n16\n' > want
judge "results of every kind; handles by copy, array, map, if" a.tk

cat > r.tk <<'TOKE'
m=r;
i=io:std.io;
i=s:std.str;
f=main():i64{
  let xs=@(3;1;2);let t=" ab ";let m=@("k":7;"j":8);
  sc{
    let a=sc m.contains("z");let b=sc m.contains("k");let k=sc m.keys();let c=sc xs.contains(3);
    let d=sc xs.indexof(2);let e=sc xs.set(0;9);let g=sc m.set("k";1);let h=sc t.contains("a");
    let l=sc t.trim();let q=sc xs.get(1);let u=sc s.toupper("abc");let w=sc s.split("a,b";",");
    let y=sc xs.map(fn(z:i64):i64{<z*2});
    io.println("\(a()) \(b()) \(k().len)\(k().get(0)) \(c()) \(d()) \(e().get(0)) \(g().getor("k";0))");
    io.println("\(h()) [\(l())] \(q()) \(u()) \(w().get(1)) \(y().get(0)) \(xs.get(0)) \(m.getor("k";0))");
  };
  <0
};
TOKE
printf 'false true 2k true 2 9 1\ntrue [ab] 1 ABC b 6 3 7\n' > want
judge "receiver methods and std functions as tasks" r.tk

cat > b.tk <<'TOKE'
m=b;
i=io:std.io;
i=s:std.str;
i=fl:std.file;
t=$e{code:i64;why:str};
f=bad(i:i64):i64!$e{if(i%2==1){<$e{code:i;why:"odd \(i)"}};<i};
f=two(x:i64):i64!$e{let r=mut.0;sc{let a=sc bad(x);let b=sc bad(x+1);let bv=mt b(){$ok:v v;$err:e e.code};r=a()!$e+bv};<r};
f=noise(x:i64):i64{let n=mut.0;lp(let i=0;i<20;i=i+1){n=n+(mt bad(1000+i){$ok:v 0;$err:e 1});n=n+(mt s.toint("q"){$ok:v 0;$err:e 1})};<n};
f=show(e:$e):str{let n=noise(1);<"\(e.code)/\(e.why)/\(n)"};
f=main():i64{
  io.println(mt two(4){$ok:v "ok \(v)";$err:e "err \(e.code) \(e.why)"});
  io.println(mt two(7){$ok:v "ok \(v)";$err:e "err \(e.code) \(e.why)"});
  sc{
    let hs=mut.@(sc():i64!$e);
    lp(let i=0;i<300;i=i+1){hs=hs.append(sc bad(i))};
    let t=mut.0;let er=mut.0;
    lp(let i=0;i<hs.len;i=i+1){t=t+(mt hs.get(i)(){$ok:v v;$err:e 0});er=er+(mt hs.get(i)(){$ok:v 0;$err:e e.code})};
    io.println("\(t) \(er)");
  };
  sc{
    let f1=sc fl.read("/nonexist/a");let n=sc noise(1);let f2=sc fl.read("/nonexist/b");
    let m1=mt f1(){$ok:v v;$err:e mt e{$notfound:x x;$permission:x "p";$io:x "i";$invalid:x "v";$isdir:x "d";$notregular:x "r";$symlink:x "l";$toolarge:x "g";$nomem:x "m";$badarg:x "b"}};
    let q=n();
    let m2=mt f2(){$ok:v v;$err:e mt e{$notfound:x x;$permission:x "p";$io:x "i";$invalid:x "v";$isdir:x "d";$notregular:x "r";$symlink:x "l";$toolarge:x "g";$nomem:x "m";$badarg:x "b"}};
    io.println(m1);io.println(m2);
  };
  let j=mut."";
  sc{
    let xs=mut.@(sc():str);
    lp(let i=1;i<40;i=i+2){let h=mt bad(i){$ok:v sc show($e{code:0;why:""});$err:e sc show(e)};xs=xs.append(h)};
    lp(let i=0;i<xs.len;i=i+1){if(!(xs.get(i)()==show($e{code:i*2+1;why:"odd \(i*2+1)"}))){j=s.concat(j;"\(i) ")}};
  };
  io.println("wrong: \(j)");
  io.println(mt bad(5){$ok:v "";$err:e keep(e)});
  <0
};
f=keep(e:$e):str{sc{let a=sc noise(2);let b=sc noise(3)};<"\(e.code) \(e.why)"};
TOKE
cat > want <<'T'
ok 9
err 7 odd 7
22350 22500
file.read: file not found: /nonexist/a
file.read: file not found: /nonexist/b
wrong: 
5 odd 5
T
judge "errors: payloads, 300 fallible tasks, std errors, \$err:e passed to a task" b.tk

cat > c.tk <<'TOKE'
m=c;
i=io:std.io;
f=sum(a:@i64):i64{let t=mut.0;lp(let k=0;k<200;k=k+1){lp(let i=0;i<a.len;i=i+1){t=t+a.get(i)}};<t};
f=msum(a:@(str:i64)):i64{let t=mut.0;lp(let k=0;k<2000;k=k+1){t=t+a.getor("a";0)+a.len};<t};
f=grow(a:@i64):@i64{let b=mut.a;lp(let i=0;i<100;i=i+1){b=b.append(i)};<b};
f=main():i64{
  let a=mut.@();lp(let i=0;i<50;i=i+1){a=a.append(i)};
  let m=mut.@("a":1;"b":2);
  lp(let r=0;r<20;r=r+1){
    let b=mut.@();lp(let i=0;i<50;i=i+1){b=b.append(i)};
    let n=mut.@("a":1;"b":2);
    sc{
      let h=sc sum(b);let hm=sc msum(n);let g=sc grow(b);let g2=sc grow(b);
      lp(let i=0;i<50;i=i+1){b=b.append(i);b=b.set(0;77);n=n.set("a";i);n=n.set("k\(i)";i)};
      if(!(h()==245000)||!(hm()==6000)||!(g().len==150)||!(g2().get(0)==0)||!(b.len==100)||!(n.len==52)){io.println("round \(r) \(h()) \(hm()) \(g().len) \(g2().get(0)) \(b.len) \(n.len)")};
    };
  };
  io.println("done");
  <0
};
TOKE
echo done > want
judge "a task sees the array and map it was given while the parent stores into them" c.tk

cat > lib.tk <<'TOKE'
m=lib;
t=$rb{a:i64;b:str};
t=$ea{n:i64};
f=chk(x:i64):str!$ea{if(x==0){<$ea{n:77}};<"v\(x)"};
f=half(x:f64):f64{<x/2.0};
f=pos(x:i64):bool{<x>0};
f=rec(x:i64):$rb{<$rb{a:x;b:"r\(x)"}};
f=neg(x:f64):f64!$ea{if(x<0.0){<$ea{n:3}};<x*2.0};
TOKE
cat > d.tk <<'TOKE'
m=d;
i=io:std.io;
i=lib:lib;
f=main():i64{
  sc{
    let a=sc lib.chk(0);let b=sc lib.chk(4);let c=sc lib.half(3.0);let d=sc lib.pos(0-1);
    let e=sc lib.rec(5);let g=sc lib.neg(1.25);let h=sc lib.neg(0.0-1.0);
    io.println(mt a(){$ok:v v;$err:e "err\(e.n)"});
    io.println(mt b(){$ok:v v;$err:e "err\(e.n)"});
    io.println("\(c()) \(d()) \(e().a)\(e().b)");
    io.println(mt g(){$ok:v "\(v)";$err:e "err\(e.n)"});
    io.println(mt h(){$ok:v "\(v)";$err:e "err\(e.n)"});
  };
  <0
};
TOKE
printf 'err77\nv4\n1.5 false 5r5\n2.5\nerr3\n' > want
judge "tasks of another module's functions, typed from its interface" lib.tk -I . d.tk

cat > e.tk <<'TOKE'
m=e;
f=w(x:i64):i64{<x+1};
f=main():i64{let r=mut.0;sc{let h=sc w(6);r=h()};<r};
TOKE
"${TKC}" e.tk -o e.bin >e.out 2>&1; brc=$?
./e.bin; rc=$?
"${TKC}" --emit-deps e.tk >deps.out 2>&1
if [ "${brc}" -eq 0 ] && [ "${rc}" -eq 7 ] && grep -q 'task\.c' deps.out && grep -q 'lpthread' deps.out; then
  pass "no import: the pool links implicitly and --emit-deps names task.c and -lpthread"
else fail "implicit link: build=${brc} run=${rc} $(head -c 300 e.out) deps: $(head -c 300 deps.out)"; fi

echo ""
echo "C2482: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
