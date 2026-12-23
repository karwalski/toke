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
# Not covered (127.699): a literal that does not fit beside a narrow operand,
# and a narrow operand beside an i64 one.
#
# Negative control: TKC=<89af5b72's toke> -- 1, 2, 3, 4 and 5 red; 6 green.
#
# Story: 127.632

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
  io.println(\"\\(w+100) \\(c/256) \\(c%256) \\(c/3) \\(c%7) \\(j/3) \\(c+5) \\(c>>1) \\(c<<1)\");<c+w};
f=main():i64{io.println(\"\\(g(200))\");<0};")" "300 0 200 66 4 -18 205 100 400|400|"
done

echo "C2655: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
