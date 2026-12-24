#!/usr/bin/env bash
# C2655_narrow_arith_at_its_width.sh -- arithmetic on a narrow integer is done
# at that integer's width wherever the value came from (story 127.632, review).
#
# THE DEFECT.  A u8/i8/../i32 value that a cast, a match arm or an `if` tail
# yields is held in an i64, and `+ - * / %` on it was computed and kept at 64
# bits: `let r=mt e{$x:n n;$y:m 200}; r+100` was 300 (a u8 holding 300), while
# the same sum on `let r:u8=mt ...` or on a u8 parameter was 44.  127.632 made
# the plain-literal spelling of that match legal, so it reached this.  With the
# held value or a literal on the LEFT of a real u8, the build failed (E9003).
# The binding itself had no type: only identical arm (tail) types gave it one.
#
# NOW both are computed at the checker's width: sized integers wrap (ADR-0012
# (c)), `/` by zero and the most negative value over -1 trap (RT004).
#
# A narrow operand beside an i64 one is i64 arithmetic (127.230), and a literal
# that does not fit the narrow type is an i64, not that type: `b.get(i)*65536`
# is the big-endian read it says it is (case 6), `y<300` is true, and
# `let v:u8=y+300` is E4031 (case 8).  On a real u8 those were cut to 8 bits.
#
# `!` in a function whose result is a narrow integer (case 9, 127.722) returned
# `i8* null` on the failure path, which clang refused (E9003).
#
# Cases 10 to 12 hold "wherever the value came from" to its word: `!`, a closure
# call, a map's getor, a std or imported byte array, another module's function
# and a negation left the value with no type, so it was computed at 64 bits
# (300 for 44) and an unsigned one read as negative (-56 for 200).  Case 13: a
# u8 standing where an i64 is wanted was sign-extended.  Case 16 (127.721 (a)):
# an `$err:e` binding had no type, so `e+100` was 300 and `e.b+k(1 as u8)` did
# not build; 127.702 gave it the error's declared type.
#
# Negative control: TKC=<89af5b72's toke> -- 1-5, 7 and 8 red; 6 green.  Case 9
# is red on 9985c0f3 as well, and 10 to 15 on d33336ae, 16 on
# 613fa47e.
#
# Story: 127.632, 127.722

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
# run <opt> <src> -- stdout and stderr with newlines as '|', or build-failed
run() {
    printf '%s\n' "$2" > r.tk; rm -f b
    if tk_build "${TKC}" --allow-all "$1" --out b r.tk >/dev/null 2>&1; then
        tk_run ./b 2>&1 | tr '\n' '|'
    else printf 'build-failed'; fi
}

H='m=a;
i=io:std.io;
t=$e{$x:u8;$y:i64};
t=$f{$x:i32;$y:i64};'

for o in -O0 -O2; do
expect "1 a match with a literal arm: bound, annotated and in place agree ${o}" "$(run "${o}" "${H}
f=lit(e:\$e):u8{let r=mt e{\$x:n n;\$y:m 200};let s=r+100;io.println(\"\\(r) \\(s)\");<s};
f=ann(e:\$e):u8{let r:u8=mt e{\$x:n n;\$y:m 200};let s=r+100;io.println(\"\\(r) \\(s)\");<s};
f=inl(e:\$e):u8{let s=(mt e{\$x:n n;\$y:m 200})+100;io.println(\"\\(s)\");<s};
f=big(e:\$f):i32{let r=mt e{\$x:n n;\$y:m 2147483647};let s=r+1;io.println(\"\\(s)\");<s};
f=main():i64{let e=\$e{\$y:1};io.println(\"\\(lit(e)) \\(ann(e)) \\(inl(e)) \\(big(\$f{\$y:1}))\");<0};")" \
  "200 44|200 44|44|-2147483648|44 44 44 -2147483648|"

expect "2 an if tail and a cast ${o}" "$(run "${o}" "${H}
f=g(b:bool;y:u8;w:i64):i64{let r=if(b){200}el{y};let c=w as u8;let j=w as i8;let u=w as u32;
  io.println(\"\\(r+100) \\(c+100) \\(c-201) \\(c*2) \\(j-100) \\(j*j) \\(u-201) \\((c+100)/2)\");<(c+100) as i64};
f=main():i64{io.println(\"\\(g(true;1 as u8;200))\");<0};")" "44 44 255 144 100 64 4294967295 22|44|"

expect "3 the held value or a literal on the left of a u8 ${o}" "$(run "${o}" "${H}
f=g(e:\$e;y:u8):u8{let r=mt e{\$x:n n;\$y:m 200};let s=r+y;let t=100+y;let q=250/y;io.println(\"\\(s) \\(t) \\(q)\");<s};
f=main():i64{io.println(\"\\(g(\$e{\$y:1};200 as u8))\");<0};")" "144 44 1|144|"

expect "4 division: a wrapped divisor of zero traps ${o}" "$(run "${o}" "${H}
f=g(w:i64):u8{let r=w as u8;let d=r+56;<r/d};
f=main():i64{io.println(\"\\(g(200))\");<0};")" "RT004: division by zero|"

expect "5 division: the most negative i8 over -1 traps ${o}" "$(run "${o}" "${H}
f=g(w:i64;n:i64):i8{let r=w as i8;let d=n as i8;<r/d};
f=main():i64{io.println(\"\\(g(128;-1))\");<0};")" \
  "RT004: invalid division: overflow (most negative value by -1)|"

expect "6 control: i64 arithmetic, a wide divisor and in-range results are unchanged ${o}" "$(run "${o}" "${H}
f=g(w:i64):i64{let c=w as u8;let j=w as i8;
  io.println(\"\\(w+100) \\(c*65536) \\(c/256) \\(c%256) \\(c/3) \\(c%7) \\(j/3) \\(c+5) \\(c>>1) \\(c<<1)\");<c+w};
f=main():i64{io.println(\"\\(g(200))\");<0};")" "300 13107200 0 200 66 4 -18 205 100 400|400|"

expect "7 a narrow operand beside an i64 or a literal that does not fit ${o}" "$(run "${o}" "${H}
f=g(y:u8;k:i8;w:i64):i64{
  io.println(\"\\(y+w) \\(w+y) \\(y+300) \\(y-300) \\(300/y) \\(y%256) \\(y*65536) \\(k+w) \\(k-200)\");
  io.println(\"\\(y<300) \\(300>y) \\(k<w) \\(y==w) \\(y<<1) \\(~y) \\(~k)\");<y+w};
f=main():i64{io.println(\"\\(g(200 as u8;-100 as i8;200))\");<0};")" \
  "400 400 500 -100 1 200 13107200 100 -300|true true true true 400 55 99|400|"

expect "9 \`!\` in a function with a narrow result ${o}" "$(run "${o}" 'm=a;
i=io:std.io;
t=$rec{b:u8;n:i64};
f=r(x:i64):u8!$rec{if(x>3){<$rec{b:200 as u8;n:x}};<(x+249) as u8};
f=p8(x:i64):u8!$rec{let q=r(x)!$rec;<q+5};
f=p16(x:i64):i16!$rec{let q=r(x)!$rec;<(q as i16)+5};
f=p32(x:i64):i32!$rec{let q=r(x)!$rec;<(q as i32)+5};
f=main():i64{
  io.println(mt p8(2){$ok:v "\(v)";$err:e "err \(e.n)"});io.println(mt p8(5){$ok:v "\(v)";$err:e "err \(e.n)"});
  io.println(mt p16(2){$ok:v "\(v)";$err:e "err \(e.n)"});io.println(mt p16(6){$ok:v "\(v)";$err:e "err \(e.n)"});
  io.println(mt p32(2){$ok:v "\(v)";$err:e "err \(e.n)"});io.println(mt p32(7){$ok:v "\(v)";$err:e "err \(e.n)"});
  <0};')" "0|err 5|256|err 6|256|err 7|"
done

printf '%s\n' 'm=a;' 'f=g(y:u8):u8{let v:u8=y+300;<v};' 'f=h(y:u8):u8{let v:u8=y+255;<v%128};' 'f=main():i64{<0};' > c.tk
expect "8 an unfit literal makes an i64, which a u8 slot refuses; a fitting one does not" \
  "$("${TKC}" --check c.tk 2>&1 | python3 -c '
import json,sys
print(" ".join("%s:%s:%s:%s" % (j["pos"]["line"], j["error_code"], j["expected"], j["got"]) for j in map(json.loads, sys.stdin)))')" \
  "2:E4031:u8:i64"

# run2 <opt> <ty.tk> <mk.tk> <main.tk> -- as run, for three modules
run2() {
    printf '%s\n' "$2" > ty.tk; printf '%s\n' "$3" > mk.tk; printf '%s\n' "$4" > main.tk; rm -f b
    if tk_build "${TKC}" --allow-all "$1" --out b ty.tk mk.tk main.tk >/dev/null 2>&1; then
        tk_run ./b 2>&1 | tr '\n' '|'
    else printf 'build-failed'; fi
}
# each line of 10 and 11: v, v+K, v/3, v as i64
S='io.println("\(v) \(v+K) \(v/3) \(v as i64)");'
for o in -O0 -O2; do for w in "u8 200 100 44 66" "u16 60000 30000 24464 20000" "u32 4000000000 3000000000 2705032704 1333333333" \
                              "i8 100 100 -56 33" "i32 2000000000 2000000000 -294967296 666666666"; do
set -- ${w}; A="($2 as $1)"; s="${S//K/$3}"; L="$2 $4 $5 $2|"
expect "10 $1 from \`!\`, a closure, a map ${o}" "$(run "${o}" "m=a;
i=io:std.io;
t=\$p{x:i64;b:$1};
f=e(n:i64):$1!\$str{if(n>3){<\$err(\"x\")};<${A}};
f=pe(n:i64):\$p!\$str{if(n>3){<\$err(\"x\")};<\$p{x:n;b:${A}}};
f=a(v:$1):i64{${s}<0};
f=b1():i64!\$str{let v=e(1)!\$str;${s}<0};
f=b2():i64!\$str{let q=e(1);let v=q!\$str;${s}<0};
f=b3():i64!\$str{let r=pe(1)!\$str;let q=pe(1);let t=q!\$str;let c=a(r.b);let v=t.b;${s}io.println(\"\\(r.b+$3)\");<0};
f=c():i64{let k=fn(x:i64):$1{<${A}};let v=k(1);${s}<0};
f=d():i64{let k=fn(x:i64):$1!\$str{<${A}};let q=mt k(1){\$ok:v a(v);\$err:e 1};let v=mt k(1){\$ok:v v;\$err:e 0};${s}<0};
f=g():i64{let m=@(\"a\":${A});let v=m.getor(\"a\";1 as $1);${s}<0};
f=main():i64{let x=mt b1(){\$ok:v 0;\$err:e 1};let y=mt b2(){\$ok:v 0;\$err:e 1};let z=mt b3(){\$ok:v 0;\$err:e 1};<c()+d()+g()};")" \
  "${L}${L}${L}${L}$4|${L}${L}${L}${L}"
expect "11 $1 from another module ${o}" "$(run2 "${o}" "m=a.ty;
t=\$p{x:i64;b:$1};" "m=a.mk;
i=ty:a.ty;
f=s():$1{<${A}};
f=e(n:i64):$1!\$str{if(n>3){<\$err(\"x\")};<${A}};
f=pe(n:i64):\$p!\$str{if(n>3){<\$err(\"x\")};<\$p{x:n;b:${A}}};
f=ar():@($1){<@(${A};${A})};" "m=main;
i=ty:a.ty;
i=mk:a.mk;
i=io:std.io;
f=t():i64!\$str{let v=mk.e(1)!\$str;${s}let p=mk.pe(1)!\$str;let r=mk.ar();io.println(\"\\(p.b+$3) \\(r.get(1)+$3) \\(mk.s()+$3)\");<0};
f=main():i64{let v=mk.s();${s}<mt t(){\$ok:v 0;\$err:e 1}};")" "${L}${L}$4 $4 $4|"
done
expect "12 bytes, and a negated or inverted value ${o}" "$(run "${o}" 'm=a;
i=io:std.io;
i=str:std.str;
i=enc:std.encoding;
f=u(p:$str):i64!$encodingerr{let b=enc.b64decode(p)!$encodingerr;io.println("\(b.get(0)+100)");<0};
f=main():i64{
  let b=str.bytes("\xC8a");let v=b.get(0);io.println("\(b.get(0)+100) \(v+100) \(v) \(b.get(0)*65536)");
  let q=mt u("yGE="){$ok:v v;$err:e 1};
  io.println(mt enc.b64decode("yGE="){$ok:d "\(d.get(0)+100)";$err:e "e"});
  let k=-100 as i8;let j=k-100;let r:i8=k-100;io.println("\(j) \(r) \(r==j) \(-128 as i8)");
  let n=-k;let i=~v;io.println("\(n+100) \(i+250)");
  <q};')" "44 44 200 13107200|44|44|56 56 true -128|-56 49|"
expect "13 a u8 where an i64 is wanted, and as an error ${o}" "$(run "${o}" 'm=a;
i=io:std.io;
t=$p{n:i64};
f=id(n:i64):i64{<n};
f=ret(y:u8):i64{<y};
f=ann(y:u8):i64{let n:i64=y;let m=mut.0;m=y;let p=$p{n:y};<n+m+p.n};
f=mp(y:u8):i64{let m=@("a":y);<m.getor("a";1 as u8)};
f=er(y:u8):i64!u8{if(y>3){<$err(y)};<1};
f=er2(y:u8):u8!u8{<mt er(y){$ok:v 1 as u8;$err:e $err(e)}};
f=main():i64{let y=200 as u8;let g=fn(n:i64):i64{<n};
  io.println("\(id(y)) \(g(y)) \(ret(y)) \(ann(y)) \(mp(y)) \(mt er(y){$ok:v 0;$err:e e}) \(mt er2(y){$ok:v 0;$err:e e})");<0};')" \
  "200 200 200 600 200 200 200|"
expect "16 an \$err binding and its narrow fields, from this module and another ${o}" "$(run2 "${o}" 'm=a.ty;
t=$er{b:u8;s:i16};' 'm=a.mk;
i=ty:a.ty;
f=pe(n:i64):i64!$er{if(n>3){<$er{b:200 as u8;s:-32768 as i16}};<n};
f=pb(n:i64):i64!u8{if(n>3){<$err(200 as u8)};<n};' 'm=main;
i=ty:a.ty;
i=mk:a.mk;
i=io:std.io;
t=$rec{b:u8;n:i64};
f=r(x:i64):i64!$rec{if(x>3){<$rec{b:200 as u8;n:x}};<x};
f=s(x:i64):i64!u8{if(x>3){<$err(200 as u8)};<x};
f=k(x:u8):u8{<x};
f=main():i64{
  io.println(mt r(5){$ok:v "ok";$err:e "\(e.b+100) \(~e.b) \(e.b) \(e.b+k(1 as u8)) \(e.n+100)"});
  io.println(mt s(5){$ok:v "ok";$err:e "\(e+100) \(~e) \(e) \(e+300)"});
  let u=s(6);io.println(mt u{$ok:v "ok";$err:e "\(e+100)"});
  io.println(mt mk.pe(5){$ok:v "ok";$err:e "\(e.b+100) \(e.s-1)"});
  io.println(mt mk.pb(5){$ok:v "ok";$err:e "\(e+100) \(e)"});
  <0};')" "44 55 200 201 105|44 55 200 500|44|44 32767|44 200|"
done

echo 'm=a.ty;t=$p{x:i64;b:u8};t=$q{z:i64};' > ty.tk
echo 'm=a.mk;i=ty:a.ty;f=pe(n:i64):$p!$str{<$p{x:n;b:200 as u8}};' > mk.tk
printf '%s\n' 'm=main;' 'i=ty:a.ty;' 'i=mk:a.mk;' 'f=t():i64!$str{let p=mk.pe(1)!$str;<p.z};' 'f=main():i64{<0};' > main.tk
expect "14 a record taken with ! from another module has its type: \$p has no field z" \
  "$("${TKC}" ty.tk mk.tk main.tk -o b14 2>&1 | grep -o '"error_code":"[^"]*"' | tr '\n' ' ')" '"error_code":"E4025" '

# with a type on the bound value, an operand that is still a T!E is refused as
# it is beside the unbound `r!$e`
printf '%s\n' 'm=a;' 'f=u(n:i64):i64!$str{if(n<0){<$err("x")};<n};' \
    'f=b(n:i64):i64!$str{let r=u(n);let z=u(5);let q=r!$str;<q+z};' 'f=main():i64{<0};' > c15.tk
expect "15 a fallible operand beside a value bound with !" \
  "$("${TKC}" --check c15.tk 2>&1 | grep -o '"got":"[^"]*"' | tr '\n' ' ')" '"got":"i64!$str" '

echo "C2655: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
