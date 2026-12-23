#!/usr/bin/env bash
# C2694_expand_keeps_program.sh -- tkc --expand prints the program, its notes
# as toke comments (story 131.164).
#
# THE DEFECT.  --expand wrote its notes as `/* index */`, which toke does not
# read as a comment: `let i=1 /* index:i64 */;` fails --check with E2002 and
# E2003.  toke's comment is `(* *)`.
#
# WHAT IS ASSERTED, for --expand and for --pretty --expand:
#   1. the notes are there, as `(* .. *)`;
#   2. the output passes --check;
#   3. --min of it is --min of the source (the same tokens), so a program that
#      holds a source comment, an `&` prefix, a sum and a loop is unchanged;
#   4. a source --expand would change is declined as --pretty declines it:
#      exit 4, the source echoed, one E9037 record naming --expand.
# The same property over every tracked .tk is `make check-min-fmt`.
#
# Negative control: TKC=<a tkc built at a48914e2>: 1-4 fail (8 of 9 checks).
#
# Story: 131.164
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
check() {
    if [ "$2" = "$3" ]; then echo "  PASS: $1"; PASS=$((PASS + 1))
    else echo "  FAIL: $1"; printf 'want: %s\ngot:  %s\n' "$2" "$3" | head -12 | sed 's/^/      | /'; FAIL=$((FAIL + 1)); fi
}
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2694_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
echo "C2694: --expand prints the same program, notes as (* *) comments (131.164)"
echo "------------------------------------------------------------"
cat > "${WORK}/p.tk" <<'EOT'
m=a;
(* adds one to i *)
f=inc(i:i64):i64{<i+1};
f=main():i64{
  let s=mut.0;
  lp(let i=0;i<3;i=i+1){s=s+inc(i)*2};
  let arr=@(1;2;3);
  let tmp=arr.get(0);
  let len=(s-tmp)*2;
  if(len>0){<0}el{<len}
};
EOT
tk_run "${TKC}" --check "${WORK}/p.tk" >/dev/null 2>&1; check "control: the source passes --check" 0 "$?"
min="$(tk_run "${TKC}" --min "${WORK}/p.tk" 2>/dev/null)"
for flags in "--expand" "--pretty --expand"; do
    # shellcheck disable=SC2086
    tk_run "${TKC}" ${flags} "${WORK}/p.tk" > "${WORK}/o.tk" 2>/dev/null
    check "${flags}: notes are (* index *) comments" "yes" \
        "$(grep -q '(\* index \*)' "${WORK}/o.tk" && ! grep -q '/\*' "${WORK}/o.tk" && echo yes)"
    tk_run "${TKC}" --check "${WORK}/o.tk" > "${WORK}/chk" 2>&1
    check "${flags}: the output passes --check" "0" "$?"
    check "${flags}: the same tokens (--min)" "${min}" "$(tk_run "${TKC}" --min "${WORK}/o.tk" 2>/dev/null)"
done
printf 'M=a;\nF=main():i64{<0};\n' > "${WORK}/l.tk"
tk_run "${TKC}" --legacy --diag-json --expand "${WORK}/l.tk" > "${WORK}/lo" 2> "${WORK}/le"
check "legacy: exit 4 (declined)" 4 "$?"
check "legacy: source echoed, one E9037 naming --expand" "same 1" \
    "$(cmp -s "${WORK}/l.tk" "${WORK}/lo" && echo same) $(grep E9037 "${WORK}/le" | grep -c -e '--expand declined')"
echo "------------------------------------------------------------"
echo "C2694: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
