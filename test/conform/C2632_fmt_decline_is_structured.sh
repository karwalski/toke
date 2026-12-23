#!/usr/bin/env bash
# C2632_fmt_decline_is_structured.sh — when the formatted text would be
# another program, `tkc --fmt` declines with E9037 instead (story 131.157).
#
# --fmt checks its own output: if the formatted text does not lex to the same
# tokens as the source, it prints the source byte for byte, emits ONE E9037
# record (JSON, error severity, no `fix`) at the first differing token, and
# exits 4 (TKC_EXIT_DECLINED, as --migrate's E9026).  No silent wrong answer.
#
# The trigger is `--legacy --fmt`: the formatter writes the default syntax
# (`@(..)`, `.get(..)`), which is other tokens than a legacy source's -- that
# conversion is --migrate's job, so --fmt declines.  Before 131.157 it printed
# the converted text and exited 0.
#
#   1. legacy source: exit 4, stdout == source, one E9037 record, no fix,
#      offset/line/col of the first differing token.
#   2. control: a default-syntax source formats (exit 0, no E9037).
#
# Story: 131.157

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
check() {
    if [ "$2" = "$3" ]; then echo "  PASS: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: $1"; echo "    expected: $2"; echo "    actual:   $3"; FAIL=$((FAIL + 1)); fi
}
[ -x "${TKC}" ] || { echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; }
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2632_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2632: --fmt declines with E9037 rather than change the program (131.157)"
echo "--------------------------------------------------------------------------"

printf 'M=a;\nF=main():i64{\n  let x=[1;2];<x[0]};\n' > "${WORK}/l.tk"
rc=0
"${TKC}" --legacy --fmt "${WORK}/l.tk" > "${WORK}/out" 2> "${WORK}/err" || rc=$?
check "legacy: exit 4 (declined)" "4" "${rc}"
check "legacy: source echoed byte for byte" "$(shasum < "${WORK}/l.tk")" "$(shasum < "${WORK}/out")"
python3 - "${WORK}/err" > "${WORK}/rec" <<'PY'
import json, sys
recs = [json.loads(l) for l in open(sys.argv[1]) if l.strip().startswith("{")]
e = [r for r in recs if r.get("error_code") == "E9037"]
r = e[0] if e else {}
print(len(recs), len(e), r.get("severity"), "fix" in r, r.get("stage"),
      r.get("pos", {}).get("offset"), r.get("pos", {}).get("line"), r.get("pos", {}).get("col"),
      "another program" in r.get("message", ""))
PY
# the first differing token: `M` (keywords print lowercase) at offset 0
check "legacy: one record, E9037, error, no fix, at 0 (1:1), names the reason" \
      "1 1 error False codegen 0 1 1 True" "$(cat "${WORK}/rec")"

printf 'm=a;\nf=main():i64{let x=@(1;2);<x.get(0)};\n' > "${WORK}/d.tk"
rc=0
"${TKC}" --fmt "${WORK}/d.tk" > "${WORK}/out2" 2> "${WORK}/err2" || rc=$?
check "control: default syntax formats (exit 0)" "0" "${rc}"
check "control: no E9037" "0" "$(grep -c E9037 "${WORK}/err2")"

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
