#!/usr/bin/env bash
# C2693_compress_refuses_csv.sh -- tkc --compress refuses CSV (story 131.168;
# this case was written for 127.691).
#
# THE HISTORY.  compress_csv lost data: a comma in a quoted field, columns past
# the 32nd, values past the header.  127.691 fixed that and gave input its
# TK:CSV form could not hold back unchanged, after TK:RAW: when it began with
# TK:, still with exit 0, so a caller could not tell packed from not packed.
# By the owner's decision of 2026-12-24 --compress takes JSON records only, so
# the inputs 127.691 was tested with, those it packed and those it returned,
# are now all refused: E9039, exit 1, nothing on standard output.  TK:CSV: and
# TK:RAW: texts are refused by --decompress (E9040).
#
# Negative control: TKC=<a tkc built at 613fa47e>: both checks fail.
#
# Story: 127.691, 131.168
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2693_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
echo "C2693: --compress refuses CSV; --decompress the retired CSV forms"
echo "------------------------------------------------------------"

# check NAME FLAG CODE TEXT...: every TEXT (a printf format) is refused.
check() {
    local name="$1" flag="$2" code="$3" bad="" rc t; shift 3
    for t in "$@"; do
        rc=0
        # shellcheck disable=SC2059
        printf "${t}" | tk_run "${TKC}" "${flag}" >"${WORK}/out" 2>"${WORK}/err" || rc=$?
        if [ "${rc}" -ne 1 ] || [ -s "${WORK}/out" ] || ! grep -q "\"error_code\":\"${code}\"" "${WORK}/err"; then
            bad="${bad} [${t}: rc $(tk_rc "${rc}"), $(head -c 80 "${WORK}/out")]"
        fi
    done
    if [ -z "${bad}" ]; then echo "  PASS: ${name}"; PASS=$((PASS + 1))
    else echo "  FAIL: ${name}:${bad}"; FAIL=$((FAIL + 1)); fi
}
check "CSV, plain, quoted, uneven, malformed, or beginning with TK:" --compress E9039 \
    'name,qty\nwidget,3\ngadget,5\n' 'name,city\n"Smith, J",Oslo\n' 'a,b\n"say ""hi""",2\n' \
    'a,b,c\r\n1,2,3\r\n4\r\n5,,6' 'a,b\n1,2,3\n' 'a,b\n"x\ny",2\n' 'a,b\n"x,2\n' \
    'TK:CSV:2 a,b\n1,2,3\n' 'TK:RAW:a,b\n1,2,3\n'
check "TK:CSV: and TK:RAW: texts" --decompress E9040 'TK:CSV:2 name,qty\nwidget\t3\n' 'TK:RAW:a,b\n1,2,3\n'

echo "------------------------------------------------------------"
echo "C2693: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
