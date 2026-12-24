#!/usr/bin/env bash
# C2686_no_guessed_name_fix.sh -- E3011 never carries an edit-distance guess
# as its `fix` (story 127.642).
#
# THE DEFECT.  E3011 offered the nearest name in scope, up to distance 3 at any
# length and the first of a tie: `let y=spawn&x;` was "did you mean 'main'?",
# and an undeclared `x` was offered 'k'.  A fix must be right in every case it
# is emitted (AGENTS.md section 6); a near name never is, because the author
# may equally have left out a `let`, a parameter or an import.
#
# DECISION (127.642).  No bound makes the guess deterministic -- `x` for `k` is
# distance 1 and unique -- so it is not in `fix` at all.  A close name is
# stated in the message as a fact ("; the closest declared name is 'counter'"):
# both names four characters or more, distance 1 or 2, strictly closest (the
# bounds E4027 uses).  A renamed stdlib type (127.251) is a table entry, not a
# guess, and keeps its fix.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1-6 fail, 7-9 pass.
#
# Story: 127.642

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2686_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
# first PROGRAM: message|fix-or-ABSENT of the first E3011
first() {
    printf '%s\n' "$1" > p.tk; "${TKC}" --check p.tk > o 2>&1
    python3 - <<'PY'
import json
for l in open("o"):
    try: d = json.loads(l)
    except Exception: continue
    if d.get("error_code") == "E3011":
        print(d["message"] + "|" + d.get("fix", "ABSENT")); break
else: print("none")
PY
}
expect "1 the filed form: spawn is not offered 'main'" \
    "$(first 'm=q;f=main():i64{let x=1;let y=spawn&x;<0};')" "identifier 'spawn' is not declared|ABSENT"
expect "2 a one-letter name is not offered another" \
    "$(first 'm=q;f=main():i64{let k=1;<x+k};')" "identifier 'x' is not declared|ABSENT"
expect "3 a near miss is named in the message" \
    "$(first 'm=q;f=main():i64{let counter=1;<countr};')" \
    "identifier 'countr' is not declared; the closest declared name is 'counter'|ABSENT"
expect "4 a tie names nothing" \
    "$(first 'm=q;f=main():i64{let itema=1;let itemb=2;<itemc};')" "identifier 'itemc' is not declared|ABSENT"
expect "5 one name bound twice is not a tie" \
    "$(first 'm=q;f=main():i64{let counter=1;let counter=2;<countr};')" \
    "identifier 'countr' is not declared; the closest declared name is 'counter'|ABSENT"
expect "6 a misspelt type names a type" \
    "$(first 'm=q;t=$shape{x:i64};f=g(s:$shappe):i64{<0};f=main():i64{let shappy=1;<0};')" \
    "identifier 'shappe' is not declared; the closest declared name is 'shape'|ABSENT"
expect "7 control: a bare lp init names nothing (127.289)" \
    "$(first 'm=q;f=main():i64{let index=0;lp(indx=0;indx<3;indx=indx+1){};<0};')" "identifier 'indx' is not declared|ABSENT"
expect "8 control: a renamed stdlib type keeps its table fix (127.251)" \
    "$(first 'm=q;i=db:std.db;f=g(e:DbErr):i64{<1};f=main():i64{<0};')" \
    "identifier 'DbErr' is not declared|did you mean '\$dberr'?"
expect "9 control: a declared name is clean" "$(first 'm=q;f=main():i64{let counter=1;<counter};')" "none"

echo "C2686: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
