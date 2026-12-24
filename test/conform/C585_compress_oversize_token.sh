#!/usr/bin/env bash
# C585_compress_oversize_token.sh -- --compress takes a word and a placeholder
# longer than any buffer, and --decompress does not wrap a number that is too
# big for an int or a size_t (story 121.28, audit-120 compiler-codegen COM-02
# and COM-04; rewritten for JSON records, 131.168).
#
# THE DEFECTS.
#   COM-02: --compress-stream held an incomplete word until more input arrived,
#   so a word that filled its 4096-byte buffer looped forever: a 100000-letter
#   line hung.  --compress-stream is gone (131.168: it packed only prose, which
#   is refused now; C2771 checks the flag is unknown); that a long word neither
#   hangs nor changes still holds, for the values of records.
#   COM-04: the back-reference index @Rn was an int with no cap and wrapped:
#   `@R4294967297` meant word 1.  Back-references are gone; the number in the
#   compressed form is now the record count, which must not wrap either.
#
# Negative control: TKC=<main 613fa47e's toke>: both checks fail.
#
# Story: 121.28, 127.559, 127.561, 131.168
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c585_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
echo "C585: oversize tokens, numbers that would wrap"
echo "---------------------------------------------------------------"

# 1. A 100000-letter word and a 6000-character placeholder.
python3 -c "print('[{\"a\":\"' + 'A'*100000 + '\",\"b\":\"\$ABC' + 'D'*6000 + '12 the\"}]', end='')" > "${WORK}/in"
rc=0; rc2=0
tk_run "${TKC}" --compress <"${WORK}/in" >"${WORK}/form" 2>"${WORK}/err" || rc=$?
tk_run "${TKC}" --decompress <"${WORK}/form" >"${WORK}/back" 2>>"${WORK}/err" || rc2=$?
if [ "${rc}${rc2}" = 00 ] && cmp -s "${WORK}/in" "${WORK}/back"; then
    pass "100000-letter word and 6000-character placeholder come back byte for byte"
else
    fail "oversize tokens: rc $(tk_rc "${rc}"), $(tk_rc "${rc2}"), $(wc -c <"${WORK}/back") bytes back"
fi

# 2. 2^32+1 and 2^64+1 are not 1.
bad=""
for n in 4294967297 18446744073709551617; do
    rc=0
    out="$(printf 'TK:JSON:%s\n"a"\n1\n' "${n}" | tk_run "${TKC}" --decompress 2>"${WORK}/err")" || rc=$?
    if [ "${rc}" -ne 1 ] || [ -n "${out}" ] || ! grep -q '"E9040"' "${WORK}/err"; then
        bad="${bad} ${n}: rc $(tk_rc "${rc}") [${out}]"
    fi
done
if [ -z "${bad}" ]; then pass "a record count of 2^32+1 or 2^64+1 is refused, not read as 1"
else fail "record count:${bad}"; fi

echo ""
echo "C585: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
