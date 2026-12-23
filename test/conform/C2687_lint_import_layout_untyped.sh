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
# DECISION (139.15).  With nothing to re-check, no import is provably unused:
# the text shows neither what a call returns nor what an arm label selects
# (`mt mk.rk(3) {$ok:v ..;$err:e ..}` needs the import when $rk is a sum with
# those variants).  So the rule reports only in a file that type-checks, and
# there the re-check decides -- which needs --check to refuse every form that
# needs the import (C2689).
#
# Negative control: TKC=<a48914e2's toke> -- 11 of the 18 cases fail (it is
# silent for arm labels that name no type, as for any foreign $type).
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
echo 'm=a.ty; t=$pt{x:i64;y:i64}; t=$sh{$sq:i64;$ci:i64}; t=$rk{$ok:i64;$err:i64}; t=$scx{$i64:i64;$str:str};' > ty.tk
echo 'm=a.mk; i=ty:a.ty; f=mk(v:i64):$pt{<$pt{x:v;y:v}}; f=num(v:i64):i64{<v}; f=sh(v:i64):$sh{<$sh{$sq:v}}; f=usep(p:$pt):i64{<p.x}; f=rk(v:i64):$rk{if(v>3){<$rk{$err:v}};<$rk{$ok:v}}; f=scx(v:i64):$scx{<$scx{$i64:v}}; f=opt(v:i64):i64!$pt{if(v>3){<$pt{x:v;y:v}};<v};' > mk.tk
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
expect "3 an unused import is not reported either: nothing proves it" "$(nflag unused.tk)" ""
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\ni=io:std.io;\nf=main():i64{io.println("\\(mk.mk(3).x)");<0};\n' > interp.tk
expect "4 a member read inside an interpolation" "$(nflag interp.tk)" ""
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\nf=main():i64{let mk=mk.mk(3);<mk.x};\n' > shadow.tk
expect "5 a member read on a binding that shadows an alias" "$(nflag shadow.tk)" ""
# forms whose need no text shows: LABEL BODY RC, linted with --fix and rebuilt
form() {
    printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\nf=main():i64{%s};\n' "$2" > form.tk
    "${TKC}" --lint --fix form.tk >/dev/null 2>&1; rm -f r
    expect "$1" "$("${TKC}" ty.tk mk.tk form.tk -o r >/dev/null 2>&1; ./r >/dev/null 2>&1; echo $?) $(grep -c '^i=ty' form.tk)" "$3 1"
}
forms() {
    form "$1 a sum with variants \$ok and \$err: --fix, build, run" '<mt mk.rk(3) {$ok:v v;$err:e 7}' 3
    form "$1 a sum with type-named variants" '<mt mk.scx(3) {$i64:v v;$str:e 7}' 3
    form "$1 a sum with its own labels" '<mt mk.sh(3) {$sq:v v;$ci:e 7}' 3
    form "$1 an \$err record passed on" '<mt mk.opt(9) {$ok:v v;$err:e mk.usep(e)}' 9
}
forms "untyped:"
# with the interfaces on the path the file type-checks and the re-check decides
"${TKC}" --emit-interface --check ty.tk >/dev/null 2>&1
"${TKC}" --emit-interface --check mk.tk >/dev/null 2>&1
forms "typed:"
expect "6 typed control: the unused import is reported" "$(nflag unused.tk)" "imported module 'ty' "
expect "6 typed: the needed import is not reported" "$(nflag main.tk)" ""
printf 'm=main;\ni=ty:a.ty;\ni=mk:a.mk;\ni=io:std.io;\nf=main():i64{<mk.mk(3).x};\n' > extra.tk
expect "7 typed control: only the unused one beside it is" "$(nflag extra.tk)" "imported module 'io' "

echo "C2687: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
