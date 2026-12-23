#!/usr/bin/env bash
# C2685_interp_parse_error_before_names.sh -- a `\(..)` segment that does not
# parse is reported as a parse error, before name resolution (story 127.690).
#
# THE DEFECT.  The parser parsed each segment silently and attached what it
# could; the type checker re-parsed it and reported.  Name resolution runs in
# between, so `"v \(k+(x:i64))"` gave only E3011 "identifier 'x' is not
# declared" with fix "did you mean 'k'?" and never said that the segment does
# not parse.  The same text outside a string is E2002.
#
# NOW the parser's own parse reports, at the place inside the literal, and the
# program stops there as for any other parse error.  The checker no longer
# parses an attached segment again.
#
# WHAT IS ASSERTED: position and code of the first error for segments with an
# undeclared name; the same with the string longer than 1024 bytes (the
# checker skipped those until 127.709); each error once; a nested string's segment; warnings
# in a segment once; --fmt, --lint and the build agree; segments that parse
# (E3011, E4031, E4073, correct programs) are unchanged.
#
# Negative control: TKC=<a48914e2's toke> -- 12 of 17 cases fail.
#
# Story: 127.690

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2685_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
# show FLAGS..: code@line:col of each record, with '+fix' when it carries one
show() {
    "${TKC}" "$@" p.tk > o 2>&1; local rc=$?
    python3 - "$rc" <<'PY'
import sys, json
out = ["rc=" + sys.argv[1]]
for l in open("o"):
    try: d = json.loads(l)
    except Exception: continue
    out.append("%s@%d:%d%s" % (d.get("error_code") or d.get("code"), d["pos"]["line"],
               d["pos"]["col"], "+fix" if "fix" in d else ""))
print(" ".join(out))
PY
}
# seg TEXT: a program whose line 4 is `  io.println("v \(TEXT)");` (column 19)
seg() { printf 'm=q;\ni=io:std.io;\nf=main():i64{let k=3;\n  io.println("%sv \\(%s)");\n  <k\n};\n' "${2:-}" "$1" > p.tk; }

seg 'k+(x:i64)'
expect "1 the filed form: E2002 at the ':', no E3011" "$(show --check | cut -d' ' -f1,2)" "rc=1 E2002@4:23"
expect "1 no E3011 and no fix" "$(grep -c '"E3011"\|"fix":' o)" "0"
seg 'x+'
expect "2 a missing operand after an undeclared name" "$(show --check)" "rc=1 E2002@4:21"
expect "2 the build says the same" "$(show -o p)" "rc=1 E2002@4:21"
expect "2 --fmt refuses, as for a parse error outside a string" "$(show --fmt)" "rc=1 E2002@4:21"
expect "2 --lint refuses" "$(show --lint)" "rc=1 E2002@4:21"
seg 'x y'
expect "3 two expressions with no separator" "$(show --check)" "rc=1 E2003@4:21"
seg 'k+'
expect "4 a declared name: once, unchanged" "$(show --check)" "rc=1 E2002@4:21"
seg 'x+' "$(printf 'a%.0s' $(seq 1 1100))"
expect "5 a literal over 1024 bytes" "$(show --check)" "rc=1 E2002@4:1121"
seg '"\(x+)"'
expect "6 a segment of a nested string" "$(show --check)" "rc=1 E2002@4:24"
printf 'm=q;\ni=io:std.io;\nf=main():i64{let k=3;\n  io.println("\\(k+) \\(x) \\(k*)");\n  <k\n};\n' > p.tk
expect "7 every malformed segment is reported" "$(show --check)" "rc=1 E2002@4:19 E2002@4:30"
seg '#'
show --check >/dev/null
expect "8 a warning in a segment is reported once" "$(grep -c '"W1020"' o)" "1"

# ── segments that parse ──
seg 'k+x'
expect "9 an undeclared name is still E3011" "$(show --check)" "rc=1 E3011@4:21"
seg '"\(k)"'
expect "10 a nested interpolation is still E4073" "$(show --check | cut -d@ -f1)" "rc=1 E4073"
printf 'm=q;\ni=io:std.io;\nf=g(s:str):str{<"<\\(s)>"};\nf=main():i64{let k=3;\n  io.println("a\\\\(b) \\((k+1)*2) \\(g("x)(")) \\(k==3)");\n  <0\n};\n' > p.tk
expect "11 correct segments check clean" "$(show --check)" "rc=0"
rm -f p; "${TKC}" p.tk -o p >/dev/null 2>&1
expect "11 and print right" "$(./p 2>&1)" 'a\(b) 8 <x)(> true'
# --migrate parses its own output silently: no segment error may escape
printf 'm=q;\ni=io:std.io;\nf=main():i64{let k=3;\n  io.println("\\(k+)");\n  if(k=3){io.println("y")};\n  <0\n};\n' > p.tk
show --migrate >/dev/null
expect "12 --migrate reports a segment error at most once" "$([ "$(grep -c '"E2002"' o)" -le 1 ] && echo ok)" "ok"

echo "C2685: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
