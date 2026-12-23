#!/usr/bin/env bash
# C2651_result_match_array_of_sums.sh -- a `$ok`/`$err` match on `.get` of an
# array of sums tests the lookup, not the element's variants (story 127.633).
#
# THE DEFECT.  `mt a.get(0){$ok:e mt e{$a:n n;$b:n n};$err:q 0}` with a:@($s)
# was E4010 "missing variant(s) 'a', 'b'" on the OUTER match: the subject is
# typed as the element, and the coverage check ran over its variants against
# the arms $ok/$err.  127.424 / 127.426 exempted record elements only.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1-3 red
# (build-failed, or the false E4010 on the outer match); 4-6 green on both.
#
# Story: 127.633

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
i=file:std.file;
t=$s{$a:i64;$b:i64};
t=$rs{$ok:i64;$err:i64};'

for o in -O0 -O2; do
expect "1 in place, through a let, and yielding the element ${o}" "$(run "${o}" "${H}
f=w(a:@(\$s);n:i64):i64{<mt a.get(n){\$ok:e mt e{\$a:n n;\$b:n n*10};\$err:q 0}};
f=wl(a:@(\$s)):i64{let r=a.get(1);<mt r{\$ok:e mt e{\$a:n n;\$b:n n*10};\$err:q 0}};
f=we(a:@(\$s)):\$s{<mt a.get(0){\$ok:e e;\$err:q \$s{\$a:1}}};
f=main():i64{
  let a=@(\$s{\$b:7};\$s{\$a:3});
  io.println(\"\\(w(a;0)) \\(w(a;1)) \\(wl(a)) \\(mt we(a){\$a:n n;\$b:n n+100})\");
  <0};")" "70 3 3 107|"
done

expect "2 an array of a std sum" \
  "$(chk "${H}
f=w(a:@(\$fileerr)):\$str{<mt a.get(0){\$ok:e \"some\";\$err:q \"none\"}};
f=main():i64{<0};")" "rc=0 fix=0"

expect "3 control: the inner match still covers every variant" \
  "$(chk "${H}
f=w(a:@(\$s)):i64{<mt a.get(0){\$ok:e 1;\$err:q 0}};
f=v(a:@(\$s)):i64{<mt a.get(0){\$ok:e mt e{\$a:n n};\$err:q 0}};
f=main():i64{<0};" | cut -c1-12)" "rc=1 7:E4010"

expect "4 control: a result match on a plain sum value is still E4010" \
  "$(chk "${H}
f=w(a:\$s):i64{<mt a{\$ok:e 1;\$err:q 0}};
f=main():i64{<0};" | cut -c1-12)" "rc=1 6:E4010"

expect "5 control: a sum that declares \$ok/\$err is covered as the sum it is" \
  "$(chk "${H}
f=w(a:\$rs):i64{mt a{\$ok:e io.println(\"x\")};<1};
f=main():i64{<0};" | cut -c1-12)" "rc=1 6:E4010"

expect "6 control: a \$variant arm beside \$ok is not the lookup form" \
  "$(chk "${H}
f=w(a:@(\$s)):i64{<mt a.get(0){\$ok:e 1;\$a:n n}};
f=main():i64{<0};" | cut -c1-12)" "rc=1 6:E4010"

echo "C2651: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
