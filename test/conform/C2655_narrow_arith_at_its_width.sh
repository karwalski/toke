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
# Negative control: TKC=<89af5b72's toke> -- 1-5, 7 and 8 red; 6 green.  Case 9
# is red on 9985c0f3 as well.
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

echo "C2655: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
