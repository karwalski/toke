#!/usr/bin/env bash
# C2650_reraise_without_payload.sh -- `!` may not re-raise an error that would
# arrive without its payload: a map lookup's miss into a user sum, and a std
# error into a user record of another layout, are E4076 (story 127.631).
#
# THE DEFECT.  127.587 judged a std error only against a sum, and not a map
# lookup at all.  `f=rd(..):i64!$myerr{let v=m.get(k)!$myerr;<v}` with $myerr
# a sum checked clean and the caller's variant match trapped RT012 (tag -1);
# `t=$myerr{code:i64;why:$str}` over toml.load's {msg:str} checked clean and
# `e.code` trapped RT005.
#
# NOW both are E4076 at --check with no `fix`.  A record of the same layout
# still passes through.  Since 127.696 a map miss and a std sum into a record,
# and a miss into a str, are E4076 too (cases 9, 11 and 12; C2735).
#
# Cases 13-17: the error type may belong to a std module only the callee's
# interface imports (std.llmtool's `llm.llmerr`, std.analytics' `$dferr`).  The
# checker did not know it, judged nothing, and the program trapped as above.
#
# Negative control: TKC=<integrate/wave-ii-1224 a48914e2's toke> -- cases 1-6
# and 13-15 red (rc=0); 8-12, 16 and 17 green on both.
#
# Story: 127.631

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
i=toml:std.toml;
i=file:std.file;
i=image:std.image;
i=str:std.str;
t=$s{$bad:i64;$worse:$str};
t=$r{code:i64;why:$str};
t=$same{msg:$str};'

expect "1 a map miss into a sum is E4076, no fix" \
  "$(chk "${H}
f=g(m:@(\$str:i64);k:\$str):i64!\$s{let v=m.get(k)!\$s;<v};
f=main():i64{<0};")" "rc=1 10:E4076:\$s:a map lookup's miss fix=0"
expect "1b the message says why" "$(msg)" \
  "'!' re-raises the miss of a map lookup into this function's error type '\$s'; a miss carries no error value, so it is no variant of the sum '\$s'. Match the lookup and return a '\$s' value for the miss"

expect "2 ... and through a let" \
  "$(chk "${H}
f=g(m:@(\$str:i64)):i64!\$s{let r=m.get(\"k\");let v=r!\$s;<v};
f=main():i64{<0};")" "rc=1 10:E4076:\$s:a map lookup's miss fix=0"

expect "3 toml.load (a {msg} record) into a record of another layout is E4076" \
  "$(chk "${H}
f=g(s:\$str):i64!\$r{let v=toml.load(s)!\$r;<1};
f=main():i64{<0};")" "rc=1 10:E4076:\$r:\$tomlerr fix=0"
expect "3b the message names the call and both types" "$(msg)" \
  "'!' re-raises the error of std call 'toml.load', of type '\$tomlerr', into this function's error type '\$r'; a record of another layout cannot become the record '\$r'. Declare the function '!\$tomlerr', or match the error and return a '\$r' value"

expect "4 ... and through a let" \
  "$(chk "${H}
f=g(s:\$str):i64!\$r{let q=toml.load(s);let v=q!\$r;<1};
f=main():i64{<0};")" "rc=1 10:E4076:\$r:\$tomlerr fix=0"

expect "5 str.toint into a record of another layout is E4076" \
  "$(chk "${H}
f=g(s:\$str):i64!\$r{<str.toint(s)!\$r};
f=main():i64{<0};")" "rc=1 10:E4076:\$r:\$parseerr fix=0"

expect "12 a std sum into a record is E4076 (127.696)" \
  "$(chk "${H}
f=g(p:\$str):\$str!\$same{<file.read(p)!\$same};
f=main():i64{<0};")" "rc=1 10:E4076:\$same:\$fileerr fix=0"

expect "6 a str error (image.decode) into a record is E4076" \
  "$(chk "${H}
f=g(b:@(byte)):i64!\$same{let v=image.decode(b)!\$same;<1};
f=main():i64{<0};")" "rc=1 10:E4076:\$same:str fix=0"

for o in -O0 -O2; do
expect "8 control: a same-layout record carries the payload ${o}" "$(run "${o}" "${H}
f=g(s:\$str):i64!\$same{let v=toml.load(s)!\$same;<1};
f=main():i64{io.println(mt g(\"x = = 1\"){\$ok:v \"ok\";\$err:e if(e.msg.len>0){\"text\"}el{\"none\"}});<0};")" "text|"

expect "9 control: a map miss into \$none propagates, a hit of 0 does not ${o}" "$(run "${o}" "${H}
f=g(m:@(\$str:i64);k:\$str):i64!\$none{let v=m.get(k)!\$none;<v};
f=main():i64{let m=@(\"a\":0);io.println(\"\\(mt g(m;\"a\"){\$ok:v v;\$err:e 0-1}) \\(mt g(m;\"z\"){\$ok:v v;\$err:e 0-1})\");<0};")" "0 -1|"

expect "10 control: the repairs build and run ${o}" "$(run "${o}" "${H}
f=g(m:@(\$str:i64);k:\$str):i64!\$s{let v=mt m.get(k){\$ok:v v;\$err:e <\$s{\$worse:\"no such key\"}};<v};
f=h(s:\$str):i64!\$r{let v=mt toml.load(s){\$ok:d 1;\$err:e <\$r{code:7;why:\"toml\"}};<v};
f=main():i64{
  io.println(mt g(@(\"a\":1);\"z\"){\$ok:v \"ok\";\$err:e mt e{\$bad:n \"bad\";\$worse:w w}});
  io.println(mt h(\"x = = 1\"){\$ok:v \"ok\";\$err:e \"\\(e.code) \\(e.why)\"});
  <0};")" "no such key|7 toml|"
done

expect "11 a miss into \$none is clean, into a str E4076 (127.696)" \
  "$(chk "${H}
f=g(m:@(\$str:i64)):i64!\$none{let v=m.get(\"k\")!\$none;<v};
f=h(m:@(\$str:i64)):i64!\$str{let v=m.get(\"k\")!\$str;<v};
f=main():i64{<0};")" "rc=1 11:E4076:str:a map lookup's miss fix=0"

L='m=a;
i=io:std.io;
i=llmtool:std.llmtool;
i=an:std.analytics;
t=$s{$bad:i64;$worse:$str};
t=$r{code:i64;why:$str};
t=$same{msg:$str;code:u64};'

expect "13 std.llmtool without std.llm: \$llmerr into another record and a sum" \
  "$(chk "${L}
f=g(s:\$str):i64!\$r{let v=llmtool.parsetoolcalls(s)!\$r;<1};
f=h(s:\$str):i64!\$s{let v=llmtool.parsetoolcalls(s)!\$s;<1};
f=main():i64{<0};")" "rc=1 8:E4076:\$r:\$llmerr 9:E4076:\$s:\$llmerr fix=0"

expect "13b the message says what to import" \
  "$(msg | sed 's/.*Declare/Declare/')" \
  "Declare the function '!\$llmerr' (import std.llm for it), or match the error and return a '\$r' value"

expect "14 ... the same with std.llm imported" \
  "$(chk "${L/i=an/i=llm:std.llm;i=an}
f=g(s:\$str):i64!\$r{let v=llmtool.parsetoolcalls(s)!\$r;<1};
f=h(s:\$str):i64!\$s{let v=llmtool.parsetoolcalls(s)!\$s;<1};
f=main():i64{<0};")" "rc=1 8:E4076:\$r:\$llmerr 9:E4076:\$s:\$llmerr fix=0"

expect "15 std.analytics without std.dataframe: \$dferr" \
  "$(chk "${L}
f=g():f64!\$r{<an.corr(0;\"a\";\"b\")!\$r};
f=main():i64{<0};")" "rc=1 8:E4076:\$r:\$dferr fix=0"

expect "17 control: a type only an interface imports is not nameable" \
  "$(chk "${L}
f=g(e:\$llmerr):i64{<1};
f=main():i64{<0};")" "rc=1 8:E3011:: fix=0"

for o in -O0 -O2; do
expect "16 control: a same-layout record carries \$llmerr's payload ${o}" "$(run "${o}" "${L}
f=g(s:\$str):i64!\$same{let v=llmtool.parsetoolcalls(s)!\$same;<1};
f=main():i64{io.println(mt g(\"not json\"){\$ok:v \"ok\";\$err:e if(e.msg.len>0){\"text\"}el{\"none\"}});<0};")" "text|"
done

echo "C2650: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
