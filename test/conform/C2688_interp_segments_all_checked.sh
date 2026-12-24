#!/usr/bin/env bash
# C2688_interp_segments_all_checked.sh -- the type checker judges the `\(..)`
# segments of every string literal (story 127.709).
#
# TWO DEFECTS, both silent:
#   1. check_interp_composites copied the literal into a 1024-byte buffer and
#      skipped it when it did not fit.  `\(s.len(5))` in a longer literal
#      passed --check, built, and read address 5 at run time (SIGSEGV).
#   2. Its scan for the segment's `)` took the quote after `\\` for an escaped
#      one, so `\(s.len("\\";5))` ran off the literal and neither that segment
#      nor any later one was checked.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1-4 check clean (red).
#
# Story: 127.709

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2688_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
# codes HEAD SEGMENTS: the codes --check gives a literal HEAD then SEGMENTS
codes() {
    printf 'm=q;\ni=io:std.io;\ni=s:std.str;\nf=main():i64{let k=3;\n  io.println("%s");\n  <0\n};\n' "$1$2" > p.tk
    "${TKC}" --check p.tk 2>&1 | grep -o '"error_code":"[^"]*"' | cut -d'"' -f4 | tr '\n' ' '
}
LONG="$(printf 'v%.0s' $(seq 1 1100))"
expect "1 a type error in a literal over 1024 bytes" "$(codes "${LONG}" '\(s.len(5))')" "E4031 "
expect "2 a composite in a literal over 1024 bytes" "$(codes "${LONG}" '\(@(1;2))')" "E4032 "
expect "3 a segment whose string ends in an escaped backslash" "$(codes '' '\(s.len("\\";5))')" "E4026 "
expect "4 a segment after such a one" "$(codes '' '\(s.len("\\")) \(s.len(5))')" "E4031 "
expect "5 control: the same segments in a short literal" "$(codes '' '\(s.len(5))')" "E4031 "
expect "6 control: correct segments check clean" "$(codes "${LONG}" '\(s.len("\\")) \(k==3)')" ""
rm -f p; "${TKC}" p.tk -o p >/dev/null 2>&1
expect "6 and print right" "$(./p 2>&1 | tail -c 9)" "vv1 true"

echo "C2688: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
