#!/usr/bin/env bash
# C2589_i18n_load_err_payload.sh — i18n.load raises a real $i18nerr box, so
# `$err:e` binds the variant and the message (127.588).
#
# THE DEFECT.  tk_i18n_load_w stored the payload-less flag 1 on every
# failure.  The compiler took the $err arm (it is a slot wrapper), but its
# binding was nil: `mt e {$notfound:m ..;$parse:m ..}` died "RT005: nil
# dereference", and the flat form `mt i18n.load(..){$ok:b ..;$notfound:m
# ..;$parse:m ..}` trapped too (127.581).  It now raises a {tag, msg} box
# whose tag is I18nErrKind ($notfound 0, $parse 1).
#
# Cases (the bundle file is <dir>/msgs.en.yaml, `hello: Hi`):
#   1 a missing bundle, nested match on the payload -> notfound|i18n.load: no bundle found: <base>
#   2 the same, flat error-variant form             -> flat-notfound|...
#   3 a let-bound failure binds the payload too (135.16)
#   4 a success after the failures takes $ok and reads the bundle: Hi
#   5 C375 lists tk_i18n_load_w as neither bare nor payload-less
#
# Negative control: C2589_STDLIB=<a tree at fddf326b>/src/stdlib — case 1
# dies "RT005: nil dereference" (every case red).
#
# Story: 127.588
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2589_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
printf 'hello: Hi\n' > "${WORK}/msgs.en.yaml"
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;i=i18n:std.i18n;i=s:std.str;
f=main():i64{
  io.println(mt i18n.load("nobundle";"en") {$ok:b "ok";$err:e mt e {$notfound:m s.concat("notfound|";m);$parse:m s.concat("parse|";m)}});
  io.println(mt i18n.load("nobundle";"en") {$ok:b "ok";$notfound:m s.concat("flat-notfound|";m);$parse:m s.concat("flat-parse|";m)});
  let lb=i18n.load("nobundle2";"en");
  io.println(mt lb {$ok:b "ok";$err:e mt e {$notfound:m s.concat("let|";m);$parse:m "parse"}});
  io.println(mt i18n.load("msgs";"en") {$ok:b i18n.get(b;"hello");$err:e mt e {$notfound:m m;$parse:m m}});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 600 "${WORK}/build.log"; echo; echo "C2589: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
line() { printf '%s\n' "${OUT}" | sed -n "$1p"; }
expect "1-notfound-nested" "$(line 1)" "notfound|i18n.load: no bundle found: nobundle"
expect "2-notfound-flat"   "$(line 2)" "flat-notfound|i18n.load: no bundle found: nobundle"
expect "3-let-bound"       "$(line 3)" "let|i18n.load: no bundle found: nobundle2"
expect "4-ok-after-err"    "$(line 4)" "Hi"
C375="$(C375_ROOT="$(cd "${TKC_STDLIB_DIR}/../.." && pwd)" bash "${SCRIPT_DIR}/C375_err_slot_glues.sh" 2>&1 | grep -c 'tk_i18n_load_w')"
expect "5-c375-i18n-clean" "${C375}" "0"
echo "C2589: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
