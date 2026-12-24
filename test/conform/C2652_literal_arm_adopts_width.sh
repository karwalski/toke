#!/usr/bin/env bash
# C2652_literal_arm_adopts_width.sh -- an integer literal match arm adopts its
# siblings' narrow integer type when it fits (story 127.632).
#
# THE DEFECT.  `mt e{$signaled:n n;$badhandle:m 0}` with n:i32 was E4011
# 'i32' vs 'i64', although `let a:i32=0`, an argument, and the tails of an
# expression-`if` all let the literal narrow (lit_narrows, 127.230).
#
# DECISION (design.md, one rule per construct): the literal rule is the same
# in every slot.  It is a LITERAL's rule: `-1` is one, `0-1` is i64 arithmetic
# here as in `let a:i32=0-1`.  A literal that does not fit stays E4011, no fix.
#
# Negative control: TKC=<a48914e2's toke> -- case 1 build-failed; 2-6 green on
# both.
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

# chk <src> -- "rc=<rc> <line>:<code>:<expected>:<got>... fix=<0|1>"
chk() {
    printf '%s\n' "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1; local rc=$?
    python3 - "${rc}" <<'PY'
import json, sys
rc = sys.argv[1]; parts = []; fix = 0
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") != "error": continue
    parts.append("%s:%s:%s:%s" % (j["pos"]["line"], j["error_code"], j.get("expected", ""), j.get("got", "")))
    if "fix" in j: fix = 1
print(" ".join(["rc=" + rc] + parts + ["fix=%d" % fix]))
PY
}
msg() { python3 -c 'import json; print(json.loads(open("c.out").readline())["message"])' 2>/dev/null; }
# run <opt> <src> -- stdout with newlines as '|', or build-failed
run() {
    printf '%s\n' "$2" > r.tk; rm -f b
    if tk_build "${TKC}" --allow-all "$1" --out b r.tk >/dev/null 2>&1; then
        tk_run ./b 2>/dev/null | tr '\n' '|'
    else printf 'build-failed'; fi
}

H='m=a;
i=io:std.io;
t=$we{$signaled:i32;$badhandle:$str};
t=$b{$x:u8;$y:i64};
t=$ar{$p:@(i32);$q:i64};
t=$tr{$i:i64;$j:i64;$k:i8};'

for o in -O0 -O2; do
expect "1 a literal arm first or last, negative, u8, bound, nested and an array ${o}" "$(run "${o}" "${H}
f=a(e:\$we):i32{<mt e{\$signaled:n n;\$badhandle:m 0}};
f=bb(e:\$we):i32{<mt e{\$badhandle:m -7;\$signaled:n n}};
f=c(e:\$b):u8{<mt e{\$y:m 200;\$x:n n}};
f=d(e:\$we):i64{let r=mt e{\$badhandle:m -7;\$signaled:n n};<(r as i64)*2};
f=g(e:\$tr):i8{<mt e{\$i:x 1;\$j:x -128;\$k:x x}};
f=h(e:\$ar):@(i32){<mt e{\$p:n n;\$q:m @(4;-5)}};
f=j(e:\$we):i32{<mt e{\$badhandle:m mt e{\$badhandle:z 5;\$signaled:n n};\$signaled:n 6}};
f=main():i64{
  let s=\$we{\$signaled:0-5 as i32};let t=\$we{\$badhandle:\"x\"};
  io.println(\"\\(a(s)) \\(a(t)) \\(bb(s)) \\(bb(t)) \\(c(\$b{\$x:250 as u8})) \\(c(\$b{\$y:1}))\");
  io.println(\"\\(d(s)) \\(d(t)) \\(g(\$tr{\$j:1})) \\(g(\$tr{\$k:9 as i8}))\");
  io.println(\"\\(h(\$ar{\$p:@(9;8)}).get(1)) \\(h(\$ar{\$q:1}).get(1)) \\(j(s)) \\(j(t))\");
  <0};")" "-5 0 -5 -7 250 200|-10 -14 -128 9|8 -5 6 5|"
done

expect "2 a literal that does not fit is E4011, no fix" \
  "$(chk "${H}
f=a(e:\$we):i32{<mt e{\$signaled:n n;\$badhandle:m 3000000000}};
f=main():i64{<0};")" "rc=1 7:E4011:i32:i64 fix=0"

expect "3 one of two leading literals does not fit" \
  "$(chk "${H}
f=a(e:\$tr):void{let v=mt e{\$i:x 1;\$j:x 300;\$k:x x};io.println(\"\\(v)\")};
f=main():i64{<0};")" "rc=1 7:E4011:i64:i8 fix=0"

expect "4 a constant expression is not a literal, as in a let" \
  "$(chk "${H}
f=a(e:\$we):i32{<mt e{\$signaled:n n;\$badhandle:m 0-1}};
f=c():i64{let v:i32=0-1;<0};
f=main():i64{<0};")" "rc=1 7:E4011:i32:i64 8:E4031:i32:i64 fix=0"

expect "5 a wide i64 value beside a narrow arm is still E4011" \
  "$(chk "${H}
f=a(e:\$tr):void{let v=mt e{\$i:x x;\$j:x 3;\$k:x x};io.println(\"\\(v)\")};
f=main():i64{<0};")" "rc=1 7:E4011:i64:i8 fix=0"

expect "6 an integer literal is not an f64" \
  "$(chk "${H}
t=\$ff{\$u:f64;\$v:i64};
f=a(e:\$ff):f64{<mt e{\$u:x x;\$v:x 0}};
f=main():i64{<0};")" "rc=1 8:E4011:f64:i64 fix=0"

echo "C2652: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
