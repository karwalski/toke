#!/usr/bin/env bash
# C2394_json_pretty_removed.sh — the C core has no json_pretty, and toke has no
# json.pretty (story 127.580).
#
# THE DEFECT: json_pretty (src/stdlib/json.c) wrote into a fixed buffer of
# 8 bytes per input byte + 64 through a PRETTY_PUT macro that dropped every
# byte past it, and returned is_err 0: `[` x 100 then `]` x 100 (200 bytes)
# came back as 1,663 bytes that stop before the first `]` -- a truncated
# document reported as success.  Indentation grows with depth x lines, so no
# fixed multiple of the input is enough.
#
# THE DECISION (design.md: no silent wrong answer; dead code is not kept):
# nothing outside its own unit test and C1600 called it -- no toke glue, no
# .tki entry (docs/stdlib/json.md: "Not exported"), no caller in ooke, the
# website, toke-test-programs or toke-mcp -- so it was deleted rather than
# given a bound.  A future json.pretty export is its own story, with an
# output bound and an error.
#
# WHAT THIS CHECKS:
#   1. src/stdlib/json.h declares no json_pretty and json.c defines none;
#   2. no C source under src/ or test/ calls it;
#   3. a toke call of json.pretty is still refused at --check (E4027), so the
#      deletion did not leave a toke name behind half-wired.
#
# Negative control: run against main 09fa1acf's tree (C2394_ROOT=<dir>): cases 1
# and 2 fail (the declaration, the definition, test_json.c's and C1600's calls).
#
# Story: 127.580
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
ROOT="${C2394_ROOT:-${REPO_ROOT}}"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2394_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2394: json_pretty removed (127.580)"
echo "------------------------------------"

if grep -q 'json_pretty' "${ROOT}/src/stdlib/json.h" "${ROOT}/src/stdlib/json.c"; then
    fail "json.h / json.c still declare or define json_pretty"
else
    pass "json.h declares and json.c defines no json_pretty"
fi
calls="$(grep -rl --include='*.c' --include='*.h' --include='*.sh' 'json_pretty(' \
         "${ROOT}/src" "${ROOT}/test" 2>/dev/null | grep -v 'C2394_json_pretty_removed.sh' || true)"
if [ -n "${calls}" ]; then
    fail "json_pretty is still called: $(echo "${calls}" | tr '\n' ' ')"
else
    pass "no C source or test under src/ or test/ calls json_pretty"
fi

if [ -x "${TKC}" ]; then
    cat > "${WORK}/p.tk" <<'TOKE'
m=p;
i=json:std.json;
f=main():i64{
  let j=mt json.dec("[1]") {$ok:v v;$err:e <1};
  let s=json.pretty(j);
  <0
};
TOKE
    out="$("${TKC}" --check "${WORK}/p.tk" 2>&1)"
    if printf '%s' "${out}" | grep -q '"error_code":"E4027"'; then
        pass "json.pretty from toke: E4027 at --check (not exported)"
    else
        fail "json.pretty from toke: expected E4027, got: $(printf '%s' "${out}" | head -c 200)"
    fi
else
    fail "tkc not found at ${TKC}"
fi

echo "------------------------------------"
echo "C2394: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
