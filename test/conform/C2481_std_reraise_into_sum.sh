#!/usr/bin/env bash
# C2481_std_reraise_into_sum.sh -- `!` re-raising a std error into a user SUM
# of another type is E4076, no `fix`, as the user -> user re-raise is
# (story 127.587).
#
# THE DEFECT.  check_reraise_type (127.225) returned early for a std.* callee,
# so `f=viasum(s:str):i64!$serr{let v=toml.load(s)!$serr;<1}` and
# `json.bool(o;k)!$s4` checked clean.  Codegen passes a std error through `!`
# only into the same type or a record of the same layout
# (stdlib_err_passes_through); anything else it re-raises payload-less, which
# for a sum is a box with no variant (tag -1).  A match on it took the last
# arm (C083 asserted that) and, since 127.581, traps RT012.  The same held
# for `!` on a value bound from a std call (`let r=toml.load(s); r!$serr`).
#
# NOW: a record, a str, or a variant of a different sum cannot become one of
# a sum's variants, so each re-raise is E4076 at --check, expected the sum,
# got the std error type, no `fix` (the repair is a choice: declare the
# function with the std error type, or match the error and return one of
# this function's variants).  The same type passes, a same-layout record
# passes, and a record target is not judged here.
#
# Negative control: TKC=<integrate/wave-ff-1223 fddf326b's toke> -- cases 1-5
# red (rc=0); 6-8 green on both.
#
# Story: 127.587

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

H='m=a;
i=io:std.io;
i=toml:std.toml;
i=json:std.json;
i=file:std.file;
i=image:std.image;
t=$serr{$bad:$str;$worse:i64};'

expect "1 toml.load (a \$tomlerr record) re-raised into a user sum is E4076, no fix" \
  "$(chk "${H}
f=g(s:\$str):i64!\$serr{let v=toml.load(s)!\$serr;<1};
f=main():i64{<0};")" "rc=1 8:E4076:\$serr:\$tomlerr fix=0"
expect "1b the message names the call, both types, and why" "$(msg)" \
  "'!' re-raises the error of std call 'toml.load', of type '\$tomlerr', into this function's error type '\$serr'; a record cannot become a variant of the sum '\$serr'. Declare the function '!\$tomlerr', or match the error and return a '\$serr' value"

expect "2 json.bool (the \$jsonerr sum) into another sum is E4076" \
  "$(chk "${H}
f=g(o:\$jsonval):bool!\$serr{let v=json.bool(o;\"k\")!\$serr;<v};
f=main():i64{<0};")" "rc=1 8:E4076:\$serr:\$jsonerr fix=0"

expect "3 file.read (the \$fileerr sum) into another sum is E4076" \
  "$(chk "${H}
f=g(p:\$str):\$str!\$serr{let v=file.read(p)!\$serr;<v};
f=main():i64{<0};")" "rc=1 8:E4076:\$serr:\$fileerr fix=0"

expect "4 a str error (image.decode is imgbuf!str) into a sum is E4076" \
  "$(chk "${H}
f=g(b:@(byte)):i64!\$serr{let v=image.decode(b)!\$serr;<1};
f=main():i64{<0};")" "rc=1 8:E4076:\$serr:str fix=0"

expect "5 ! on a let-bound std result into a sum is E4076" \
  "$(chk "${H}
f=g(s:\$str):i64!\$serr{let r=toml.load(s);let v=r!\$serr;<1};
f=main():i64{<0};")" "rc=1 8:E4076:\$serr:\$tomlerr fix=0"
expect "5b ... and the message names the operand" "$(msg | cut -c1-58)" \
  "'!' re-raises the error of 'r', of type '\$tomlerr', into t"

expect "6 control: the std error's own type passes" \
  "$(chk "${H}
f=g(p:\$str):\$str!\$fileerr{let v=file.read(p)!\$fileerr;<v};
f=main():i64{<0};")" "rc=0 fix=0"

expect "7 control: a same-layout record target passes (not judged here)" \
  "$(chk "${H}
t=\$cerr{msg:\$str};
f=g(s:\$str):i64!\$cerr{let v=toml.load(s)!\$cerr;<1};
f=main():i64{<0};")" "rc=0 fix=0"

# The control returns a literal payload: reading e.msg in that early-return
# arm reads "" today, a codegen bug of its own (127.630).
cat > r.tk <<'EOF2'
m=r;
i=io:std.io;
i=toml:std.toml;
t=$serr{$bad:$str;$worse:i64};
f=g(s:$str):i64!$serr{
  let v=mt toml.load(s){$ok:d 1;$err:e <$serr{$bad:"toml"}};
  <v
};
f=main():i64{
  io.println(mt g("x = = 1"){$ok:v "ok";$err:e mt e{$bad:m "bad: \(m)";$worse:n "worse"}});
  <0
};
EOF2
for o in -O0 -O2; do
    rm -f b
    if tk_build "${TKC}" --allow-all "${o}" --out b r.tk >/dev/null 2>&1; then
        got="$(tk_run ./b 2>/dev/null | tr '\n' '|') rc=$?"
    else got="build-failed"; fi
    expect "8 control: the repair (match, return a variant) builds and runs ${o}" "${got}" \
        "bad: toml| rc=0"
done

echo "C2481: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
