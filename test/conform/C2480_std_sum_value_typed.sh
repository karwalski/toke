#!/usr/bin/env bash
# C2480_std_sum_value_typed.sh -- a value of a std error SUM is typed as that
# sum wherever it flows, so E4010 coverage (127.581) holds for it everywhere
# (story 127.585).
#
# THE DEFECT.  127.581 judged std error sums for coverage through a lookup
# local to the match check (types.c cov_scr_sum / cov_err_sum): the `$err:e`
# binding of a fallible call, a parameter or `let` annotated with an imported
# sum, and an immutable `let` of one.  The value itself stayed untyped --
# arm_bind_type answered only `$ok`, and resolve_type left a std sum name
# unknown (127.385 typed only user-module sums) -- so a value the lookup did
# not follow was never judged:
#   f=w(e:$fileerr):str{let x=mut.e;<mt x {$permission:m "P";$io:m "IO"}};
# checked clean and trapped RT012 at run time (C2352 case 1 used exactly
# this), as did a std sum returned from a user function, a record field of a
# std sum type, and an array element of one.
#
# NOW: resolve_type gives a std sum name its TY_STRUCT (the sum's name and
# variant list, as for a user-module sum), and the `$err:e` binding of a call
# whose error type is a sum is that sum.  So each of those is E4010, no `fix`;
# the binding and its variant payloads carry their types (case 5: a `str`
# match with an `$err:e e` arm is E4011; case 6: the payload of `$notfound` is
# a str).  A complete match still builds and runs (case 7).  The emitted IR is
# unchanged for every program that built before (measured over 2,472).
#
# Negative control: TKC=<integrate/wave-ff-1223 fddf326b's toke> -- cases 1-6
# red (rc=0); 6 and 7 green on both.
#
# Story: 127.585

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

# chk <src> -- "rc=<rc> <line>:<code>... fix=<0|1>"
chk() {
    printf '%s\n' "$1" > c.tk
    local out rc
    out="$("${TKC}" --check c.tk 2>&1)"; rc=$?
    printf '%s\n' "$out" > c.out
    local cs; cs="$(printf '%s\n' "$out" | grep -o '"error_code":"[A-Z0-9]*".*"line":[0-9]*' \
      | sed -E 's/"error_code":"([A-Z0-9]*)".*"line":([0-9]*)/\2:\1/' | tr '\n' ' ')"
    local fx=0; printf '%s' "$out" | grep -q '"fix"' && fx=1
    echo "rc=${rc} ${cs}fix=${fx}"
}
# the last chk's first diagnostic message, from its first 40 characters
msg() { python3 -c 'import json,sys; print(json.loads(open("c.out").readline())["message"][:'"$1"'])' 2>/dev/null; }

H='m=a;
i=io:std.io;
i=file:std.file;'

expect "1 a mut. copy of a \$fileerr parameter missing variants is E4010, no fix" \
  "$(chk "${H}
f=w(e:\$fileerr):str{let x=mut.e;<mt x {\$permission:m \"P\";\$io:m \"IO\"}};
f=main():i64{<0};")" "rc=1 4:E4010 fix=0"

expect "2 a \$fileerr returned from a user function, matched in place, is E4010" \
  "$(chk "${H}
f=g(p:str):\$fileerr{<mt file.read(p){\$ok:v \$fileerr{\$io:\"none\"};\$err:e e}};
f=main():i64{io.println(mt g(\"/x\") {\$permission:m \"P\";\$io:m \"IO\"});<0};")" "rc=1 5:E4010 fix=0"

expect "3 a record field of type \$fileerr, matched, is E4010" \
  "$(chk "${H}
t=\$box{e:\$fileerr};
f=w(b:\$box):str{<mt b.e {\$permission:m \"P\";\$io:m \"IO\"}};
f=main():i64{<0};")" "rc=1 5:E4010 fix=0"

expect "4 an immutable let of a \$fileerr-returning call, matched, is E4010" \
  "$(chk "${H}
f=main():i64{
  let r=file.read(\"/x\");
  let s=mt r {\$ok:v \$fileerr{\$io:\"x\"};\$err:e e};
  io.println(mt s {\$permission:m \"P\";\$io:m \"IO\"});<0};")" "rc=1 7:E4010 fix=0"

expect "5 the \$err binding is the sum: a str match with an \$err:e e arm is E4011" \
  "$(chk "${H}
f=main():i64{let s=mt file.read(\"/x\"){\$ok:v v;\$err:e e};io.println(s);<0};")" "rc=1 4:E4011 fix=0"
expect "5b E4011 names the two types" "$(msg 80)" \
  "match arms have inconsistent types: 'str' vs 'fileerr'"

ALL='$notfound:m m;$permission:m m;$invalid:m m;$isdir:m m;$notregular:m m;$symlink:m m;$toolarge:m m;$nomem:m m;$badarg:m m;$io:m m'
expect "6 a variant payload of a typed \$fileerr is a str" \
  "$(chk "${H}
f=w(e:\$fileerr):i64{let x=mut.e;<mt x {${ALL//m m/m m.len+1}}};
f=main():i64{<0};")" "rc=0 fix=0"
expect "6b ... so an i64 arm beside it is E4011 (first diagnostic)" \
  "$(chk "${H}
f=w(e:\$fileerr):i64{let x=mut.e;<mt x {\$notfound:m 1;${ALL#*;}}};
f=main():i64{<0};" | cut -d' ' -f1,2)" "rc=1 4:E4011"

DARMS='$notfound:m "nf:\(m)";'"${ALL#*;}"
cat > r.tk <<EOF2
${H}
f=d(e:\$fileerr):str{<mt e {${DARMS}}};
f=cp(e:\$fileerr):str{let x=mut.e;<d(x)};
f=g(p:str):\$fileerr{<mt file.read(p){\$ok:v \$fileerr{\$io:"none"};\$err:e e}};
f=main():i64{
  io.println(mt file.read("/nonexistent-c2480/a"){\$ok:v "ok";\$err:e cp(e)});
  io.println(d(g("/nonexistent-c2480/b")));
  <0
};
EOF2
for o in -O0 -O2; do
    rm -f b
    if tk_build "${TKC}" --allow-all "${o}" --out b r.tk >/dev/null 2>&1; then
        got="$(tk_run ./b 2>/dev/null | tr '\n' '|') rc=$?"
    else got="build-failed"; fi
    expect "7 control: complete matches over typed copies build and run ${o}" "${got}" \
        "nf:file.read: file not found: /nonexistent-c2480/a|nf:file.read: file not found: /nonexistent-c2480/b| rc=0"
done

echo "C2480: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
