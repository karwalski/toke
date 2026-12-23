#!/usr/bin/env bash
# C2687_lint_import_layout_untyped.sh -- `unused-import` does not advise
# deleting an import the build needs when lint cannot type-check the file
# (story 139.15, found in toke-ocr).
#
# THE DEFECT.  `mk.mk(3).x` reads a field of the `$pt` that module a.ty
# declares; without `i=ty:a.ty;` the build is E4034, though nothing in the file
# names `ty`.  138.39 withdraws the report by re-checking the file without the
# import, but only when the file type-checks -- and `tkc --lint main.tk` in a
# project built from sources has no .tki for a.ty or a.mk, so it never does.
# Lint reported the import with a fix that breaks the program.
#
# DECISION (139.15).  With nothing to re-check, lint reports an import only
# when the file cannot need a layout at all: no member read on anything but an
# import alias, no sum-variant `mt` label, no binding that shadows an alias.
# Otherwise it is silent; the report returns once the file type-checks.
#
# Negative control: TKC=<a48914e2's toke> -- cases 1, 2, 4 and 5 fail.
#
# Story: 139.15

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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2687_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
nflag() { "${TKC}" --lint "$@" 2>&1 | grep -o "imported module '[a-z]*'" | tr '\n' ' '; }
echo 'm=a.ty; t=$pt{x:i64;y:i64}; t=$sh{$sq:i64;$ci:i64};' > ty.tk
echo 'm=a.mk; i=ty:a.ty; f=mk(v:i64):$pt{<$pt{x:v;y:v}}; f=num(v:i64):i64{<v}; f=sh(v:i64):$sh{<$sh{$sq:v}};' > mk.tk
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\nf=main():i64{<mk.mk(3).x};\n' > main.tk

"${TKC}" ty.tk mk.tk main.tk -o p >/dev/null 2>&1; ./p; rc=$?
expect "premise: the program builds and runs" "${rc}" "3"
grep -v '^i=ty' main.tk > drop.tk
expect "premise: without the import the build is E4034" \
    "$("${TKC}" ty.tk mk.tk drop.tk -o q 2>&1 | grep -o 'E4034' | head -1)" "E4034"
expect "1 the filed form: the import is not reported" "$(nflag main.tk)" ""
cp main.tk fixed.tk; "${TKC}" --lint --fix fixed.tk >/dev/null 2>&1
expect "2 --fix leaves the file, which still builds and runs" \
    "$(cmp -s main.tk fixed.tk && echo same) $("${TKC}" ty.tk mk.tk fixed.tk -o r >/dev/null 2>&1; ./r; echo $?)" "same 3"
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\nf=main():i64{<mk.num(3)};\n' > unused.tk
expect "3 control: no layout can be needed, so it is reported" "$(nflag unused.tk)" "imported module 'ty' "
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\ni=io:std.io;\nf=main():i64{io.println("\\(mk.mk(3).x)");<0};\n' > interp.tk
expect "4 a member read inside an interpolation" "$(nflag interp.tk)" ""
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\nf=main():i64{let mk=mk.mk(3);<mk.x};\n' > shadow.tk
expect "5 a member read on a binding that shadows an alias" "$(nflag shadow.tk)" ""
# with the interfaces on the path the file type-checks and the re-check decides
"${TKC}" --emit-interface --check ty.tk >/dev/null 2>&1
"${TKC}" --emit-interface --check mk.tk >/dev/null 2>&1
expect "6 typed: the needed import is not reported" "$(nflag main.tk)" ""
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\ni=io:std.io;\nf=main():i64{<mk.mk(3).x};\n' > extra.tk
expect "7 typed control: only the unused one beside it is" "$(nflag extra.tk)" "imported module 'io' "

echo "C2687: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
