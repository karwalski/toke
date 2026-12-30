#!/usr/bin/env bash
# C2701_type_named_like_a_variant.sh -- a type keeps its own meaning when a
# variant of another sum, or a std error type, has its name (story 127.697).
#
# THE DEFECT.  (a) `t=$b{$x:u8;$y:i64}; t=$tr{$a:i64;$b:i64}`: a variant is in
# the module scope under its own name, and the lookup for the TYPE $b found
# the variant.  A `$b` value was then of no known type: a match that leaves
# out a variant (RT012 at run time) and a field it does not have both passed
# --check.  (b) a user `$parseerr` beside std.str's: `s.toint(x)!$parseerr`
# compared names, found them equal, and passed std's box on as the user's
# record, so `e.code` printed the message's address.
#
# NOW: (a) where a type stands, only a type answers.  (b) the two are
# different types (127.714), and the re-raise is E4076 unless their layouts
# agree, as for any other pair.
#
# Negative control: TKC=<integrate/wave-ii-1224 d33336ae's toke> -- red except
# "same layout" and "std's own".
#
# Story: 127.697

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

chk() {   # the errors as "line:code", a space between
    printf '%s\n' "$1" > c.tk
    "${TKC}" --check c.tk > c.out 2>&1
    python3 - <<'PY'
import json
out = []
for l in open("c.out"):
    try: j = json.loads(l)
    except ValueError: continue
    if j.get("severity") == "error": out.append("%s:%s" % (j["pos"]["line"], j["error_code"]))
print(" ".join(out) or "ok")
PY
}
run() {
    printf '%s\n' "$1" > r.tk; rm -f r
    "${TKC}" r.tk --out r > r.out 2>&1
    if [ -x r ]; then ./r 2>&1; echo "rc=$?"; else cat r.out; fi
}

expect "a sum named like a variant: a missing arm" "$(chk 'm=a;
t=$b{$x:u8;$y:i64};
t=$tr{$a:i64;$b:i64};
f=c(e:$b):i64{<mt e{$y:m m}};
f=main():i64{<0};')" "4:E4010"
expect "a record named like a variant: a missing field" "$(chk 'm=a;
t=$b{x:i64;y:f64};
t=$tr{$a:i64;$b:i64};
f=d(e:$b):i64{<e.nosuch};
f=main():i64{<0};')" "4:E4025"
expect "both read by their own layout" "$(run 'm=a;
i=io:std.io;
t=$b{x:i64;y:f64};
t=$tr{$a:i64;$b:i64};
f=c(e:$b):f64{<e.y+1.0};
f=g(t:$tr):i64{<mt t{$a:n n;$b:n n*10}};
f=main():i64{io.println("\(c($b{x:1;y:2.5})) \(g($tr{$b:4}))");<0};')" "3.5 40
rc=0"
P='m=a;
i=io:std.io;
i=s:std.str;'
expect "a std error into a user type of its name" "$(chk "${P}"'
t=$parseerr{code:i64};
f=p(x:$str):i64!$parseerr{let v=s.toint(x)!$parseerr;<v};
f=main():i64{io.println(mt p("zz"){$ok:v "ok";$err:e "code \(e.code)"});<0};')" "5:E4076"
expect "same layout" "$(run "${P}"'
t=$parseerr{msg:$str};
f=p(x:$str):i64!$parseerr{let v=s.toint(x)!$parseerr;<v};
f=main():i64{io.println(mt p("zz"){$ok:v "ok";$err:e "err \(e.msg.len>0)"});<0};')" "err true
rc=0"
expect "std's own" "$(run "${P}"'
f=p(x:$str):i64!$parseerr{let v=s.toint(x)!$parseerr;<v};
f=main():i64{io.println(mt p("zz"){$ok:v "ok";$err:e "err \(e.msg.len>0)"});<0};')" "err true
rc=0"

echo
echo "C2701_type_named_like_a_variant: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
