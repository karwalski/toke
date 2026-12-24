#!/usr/bin/env bash
# C2637_fmt_keeps_line_comments.sh — `tkc --fmt` and `--pretty` never drop a
# `#` / `//` line comment (story 131.161).
#
# The lexer accepts both with W1020, whose `fix` is `(* comment *)`.  The
# formatter kept `(* *)` comments but deleted these, exit 0, text lost.
#
#   1. each line comment is written `(* text *)` on its own line, and the
#      result formats to itself with no W1020 left.
#   2. `#` / `//` inside a string is not a comment.
#   3. text holding `(*` or `*)`, where the rewrite would nest or end early
#      (W1020 offers no `fix` there): declines -- exit 4, source echoed byte
#      for byte, one E9038 at the comment, no `fix`.  A `(*` right after
#      the marker (`#(*`) counts; the same text in a block comment
#      or a string does not decline.
#
# Story: 131.161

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2637_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

echo "C2637: --fmt / --pretty keep line comments (131.161)"
echo "----------------------------------------------------"

# keeps NAME MODE SRC EXPECTED  (SRC and EXPECTED are printf formats)
keeps() {
    local name="$1 (${2})" rc=0
    # shellcheck disable=SC2059
    printf "$3" > "${WORK}/s.tk"
    "${TKC}" "$2" "${WORK}/s.tk" > "${WORK}/o.tk" 2>/dev/null || rc=$?
    check "${name}: exit 0" "0" "${rc}"
    # shellcheck disable=SC2059
    check "${name}: text" "$(printf "$4")" "$(cat "${WORK}/o.tk")"
    "${TKC}" "$2" "${WORK}/o.tk" > "${WORK}/oo.tk" 2> "${WORK}/err"
    check "${name}: idempotent" "$(cat "${WORK}/o.tk")" "$(cat "${WORK}/oo.tk")"
    check "${name}: no W1020 left" "0" "$(grep -c W1020 "${WORK}/err")"
    check "${name}: same tokens" "$("${TKC}" --min "${WORK}/s.tk" 2>/dev/null)" \
          "$("${TKC}" --min "${WORK}/o.tk" 2>/dev/null)"
}

keeps "# and //" --fmt \
    'm=a;\n# top note\nf=main():i64{\n  let x=1; // why\n  <x\n};\n' \
    'm=a;\n(* top note *)\nf=main():i64 {\n  let x=1;\n  (* why *)\n  <x\n};'
keeps "# and //" --pretty \
    'm=a;\n# top note\nf=main():i64{\n  let x=1; // why\n  <x+1\n};\n' \
    'm=a;\n(* top note *)\nf=main():i64 {\n  let x=1;\n\n  (* why *)\n  <x + 1\n};'
keeps "before the module, end of block, end of file" --fmt \
    '#!first\r\nm=a;\nf=main():i64{\n  <0 //last\n};\n//\n#  eof {;" ' \
    '(* !first *)\nm=a;\nf=main():i64 {\n  <0\n  (* last *)\n};\n(* *)\n(* eof {;" *)'
keeps "beside a block comment" --fmt \
    'm=a;\n(* one # (* n *) two *)\n# three\nf=main():i64{<0};\n' \
    'm=a;\n(* one # (* n *) two *)\n(* three *)\nf=main():i64 {\n  <0\n};'
keeps "in a string" --fmt \
    'm=a;\nf=g():str{<"# a // (* b"};\n' \
    'm=a;\nf=g():str {\n  <"# a // (* b"\n};'

# declines NAME MODE SRC OFFSET LINE:COL
declines() {
    local name="$1 (${2})" rc=0
    printf '%s\n' "$3" > "${WORK}/s.tk"
    "${TKC}" "$2" "${WORK}/s.tk" > "${WORK}/o.tk" 2> "${WORK}/err" || rc=$?
    check "${name}: exit 4" "4" "${rc}"
    check "${name}: source echoed byte for byte" "$(shasum < "${WORK}/s.tk")" "$(shasum < "${WORK}/o.tk")"
    python3 - "${WORK}/err" "$2" > "${WORK}/rec" <<'PY'
import json, sys
recs = [json.loads(l) for l in open(sys.argv[1]) if l.strip().startswith("{")]
e = [r for r in recs if r.get("severity") == "error"]
r = e[0] if e else {}
p = r.get("pos", {})
print(len(e), r.get("error_code"), "fix" in r, p.get("offset"), f'{p.get("line")}:{p.get("col")}',
      r.get("message", "").startswith(sys.argv[2] + " declined"))
PY
    check "${name}: one E9038, no fix, at the comment" "1 E9038 False $4 $5 True" "$(cat "${WORK}/rec")"
}
SRC_OPEN=$'m=a;\n# fine\n# bad (* here\nf=main():i64{<0};'
declines "text holds (*" --fmt "${SRC_OPEN}" 12 3:1
declines "text holds (*" --pretty "${SRC_OPEN}" 12 3:1
declines "text holds *)" --fmt $'m=a;\nf=main():i64{<0 // x *) y\n};' 21 2:17
declines "#(* is a line comment" --fmt $'m=a;\n#(* x *)\nf=main():i64{<0};' 5 2:1

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
