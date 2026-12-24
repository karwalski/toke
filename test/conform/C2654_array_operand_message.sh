#!/usr/bin/env bash
# C2654_array_operand_message.sh -- arithmetic on an array names the array as
# the bad operand (story 127.671).
#
# THE DEFECT.  `a+1` with a:@i64 was E4031 "type mismatch: expected '@(i64)',
# got 'i64'", which blames the integer, while a str operand gets "'+' requires
# numeric operands: the left side is 'str'".  `%` and the bitwise operators
# did the same to every operand of no numeric type.
#
# NOW each is the numeric-operand message, naming the side, `expected` what
# the operator requires and `got` the operand that is not that.  Still E4031,
# still no `fix`.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1-7 red; 8-10 green on both.
#
# Story: 127.671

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

# m1 <expr> -- "<code>:<expected>:<got> fix=<n>|<message>" of `let x=<expr>`
m1() {
    local r; r="$(chk "m=a;
f=g(a:@(i64);b:@(\$str);s:\$str;m:@(\$str:i64);n:i64;d:f64):i64{let x=$1;<0};
f=main():i64{<0};")"
    printf '%s|%s' "${r#rc=1 2:}" "$(msg)"
}
expect "1 array + scalar" "$(m1 'a+1')" \
  "E4031:a numeric type:@(i64) fix=0|'+' requires numeric operands: the left side is '@(i64)' ('+' joins an array only to another array)"
expect "2 scalar + array" "$(m1 'n+a')" \
  "E4031:a numeric type:@(i64) fix=0|'+' requires numeric operands: the right side is '@(i64)' ('+' joins an array only to another array)"
expect "3 a method result" "$(m1 'a.append(2)+1')" \
  "E4031:a numeric type:@(i64) fix=0|'+' requires numeric operands: the left side is '@(i64)' ('+' joins an array only to another array)"
expect "4 array + str names both" "$(m1 'a+s')" \
  "E4031:a numeric type:@(i64) fix=0|'+' requires numeric operands: the left side is '@(i64)' and the right side is 'str'"
expect "5 array % integer" "$(m1 'a%2')" \
  "E4031:a numeric type:@(i64) fix=0|'%' requires numeric operands: the left side is '@(i64)'"
expect "6 integer << array" "$(m1 '1<<a')" \
  "E4031:an integer type:@(i64) fix=0|'<<' requires integer operands: the right side is '@(i64)'"
expect "7 f64 & integer" "$(m1 'd&1')" \
  "E4031:an integer type:f64 fix=0|'&' requires integer operands: the left side is 'f64'"

expect "8 control: a map operand" "$(m1 'm+1')" \
  "E4031:a numeric type:@(str:i64) fix=0|'+' requires numeric operands: the left side is '@(str:i64)'"
expect "9 control: arrays of different elements are still an element mismatch" "$(m1 'a+b')" \
  "E4031:@(i64):@(str) fix=0|type mismatch: expected '@(i64)', got '@(str)'"
expect "10 control: concatenation, and i64 %, & and <<" "$(run -O0 'm=a;
i=io:std.io;
f=main():i64{let a=@(1;2)+@(3);let n=a.len%2;io.println("\(a.len) \(n) \(6&3) \(1<<4) \(5.5%2.0)");<0};')" \
  "3 1 2 16 1.5|"

echo "C2654: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
