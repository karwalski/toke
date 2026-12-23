#!/usr/bin/env bash
# C2690_interp_many_segments.sh -- a string literal may hold any number of
# `\(..)` segments (stories 127.690, 127.709).
#
# THE DEFECT.  The parser attached the first 128 segments of a literal and the
# lowering kept the first 128 parts (a segment or the text between two).  Past
# that, an undeclared name passed --check, a parse error hid behind any E3011,
# and a correct program lost the rest of its string with no diagnostic.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1, 2, 4, 5 and 6 fail.
#
# Stories: 127.690, 127.709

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2690_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

rep() { local s=""; for _ in $(seq 1 "$1"); do s="${s}$2"; done; printf '%s' "$s"; }
# prog TAIL-STATEMENT SEGMENTS
prog() { printf 'm=q;\ni=io:std.io;\ni=s:std.str;\nf=main():i64{let k=3;\n  io.println("%s");%s\n  <0\n};\n' "$2" "$1" > p.tk; }
codes() { prog "$1" "$2"; "${TKC}" --check p.tk 2>&1 | grep -o '"error_code":"[^"]*"' | cut -d'"' -f4 | tr '\n' ' '; }
run() { prog "" "$1"; rm -f p; "${TKC}" p.tk -o p >/dev/null 2>&1; ./p 2>&1; }
K128="$(rep 128 '\(k)')"
expect "1 segment 129 names nothing declared" "$(codes '' "${K128}"'\(nope)')" "E3011 "
expect "2 segment 129 does not parse: the codes segment 1 gives, no E3011" \
    "$(codes 'let q=zz;' "${K128}"'\(nope+(x:i64))')" "$(codes 'let q=zz;' '\(nope+(x:i64))')"
expect "2 and the first of them is E2002" "$(codes 'let q=zz;' "${K128}"'\(nope+(x:i64))' | cut -d' ' -f1)" "E2002"
expect "3 segment 129 has a type error" "$(codes '' "${K128}"'\(s.len(5))')" "E4031 "
expect "4 130 segments and the tail are printed" "$(run "$(rep 130 '\(k)')END")" "$(rep 130 3)END"
expect "5 so are 65 segments with text between them" "$(run "$(rep 65 'a\(k)')END")" "$(rep 65 a3)END"
expect "6 and 1000 of them" "$(run "$(rep 1000 '\(k+1),')" | wc -c | tr -d ' ')" "2001"
expect "7 control: 128 parts" "$(run "${K128}")" "$(rep 128 3)"

echo "C2690: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
