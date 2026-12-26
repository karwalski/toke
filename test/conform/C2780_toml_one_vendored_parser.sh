#!/usr/bin/env bash
# C2780_toml_one_vendored_parser.sh — std.toml is linked with tomlc17 and
# nothing of the parser it replaced is left (story 127.743).
#
# The old parser was obsolete upstream and is compiled into users' programs.
# The two have functions of the same names with other signatures (toml_free,
# toml_parse, toml_parse_file), so a stale hand-written declaration links and
# misbehaves: src/stdlib/hooks.c had seven of them.
#
#   1  tkc --emit-deps names tomlc17.c once and no other TOML parser
#   2  a built program holds tomlc17's symbols and none that only the old
#      parser had
#   3  no live source, build file, script, workflow or notice names the old
#      parser (dated records keep their text)
#   4  no file under src/ declares a vendored parser function by hand
#   5  the vendored files are upstream's bytes: sha256 as pinned in
#      stdlib/vendor/README.md
#   6  a stdlib tree without the vendored source fails by name, not with a
#      clang error
#
# Negative control: TKC=<tkc of 613fa47e> C2780_ROOT=<that tree>: 1-5 fail.
#
# Story: 127.743
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_toml_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
ROOT="${C2780_ROOT:-${REPO_ROOT}}"
OLD='tomlc''99'   # split, so case 3 does not find this file

cat > "${WORK}/p.tk" <<'EOT'
m=main;i=io:std.io;i=toml:std.toml;
f=main():i64{
  let c = mt toml.load("a = 7\n") {$ok:v v;$err:e < 1};
  io.println("\(mt toml.i64(c; "a") {$ok:v v;$err:e 0})");
  <0
};
EOT
# 1
"${TKC}" --emit-deps "${WORK}/p.tk" 2>/dev/null | grep '/stdlib/vendor/' | sed 's|.*/stdlib/vendor/||' > "${WORK}/deps"
expect "1 --emit-deps names tomlc17 alone" "$(cat "${WORK}/deps")" "tomlc17/tomlc17.c"
# 2
if "${TKC}" "${WORK}/p.tk" --out "${WORK}/p" > "${WORK}/log" 2>&1; then
    expect "2a the program runs" "$("${WORK}/p")" "7"
    nm "${WORK}/p" 2>/dev/null | awk '{print $NF}' | sed 's/^_//' | sort -u > "${WORK}/syms"
    expect "2b tomlc17 is in it" "$(grep -c -x toml_parse_named "${WORK}/syms")" "1"
    expect "2c nothing of the old parser is" \
        "$(grep -x -e toml_rtos -e toml_rtoi -e toml_raw_in -e toml_table_in -e toml_array_in -e toml_key_exists -e toml_string_in -e toml_set_memutil "${WORK}/syms" | tr '\n' ' ')" ""
else
    echo "FAIL 2 build"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1))
fi
# 3
# (A checkout from before the change can keep ignored upstream files in the old
# directory; git removes the tracked ones, so the source is what is tested.)
expect "3a the old source is gone" "$(ls "${ROOT}/stdlib/vendor/${OLD}/toml.c" 2>/dev/null)" ""
expect "3b no live file names it" \
    "$(cd "${ROOT}" && grep -rIl --exclude-dir="${OLD}" --exclude-dir=.tk_objcache "${OLD}" src scripts stdlib test .github docs/stdlib docs/compiler docs/runtime-abi.md \
        docs/security/release-signing.md Makefile .gitignore NOTICE LICENSING.md 2>/dev/null | sort | tr '\n' ' ')" ""
# 4: the vendored header is the only declaration of the parser's functions
expect "4 no hand-written declaration" \
    "$(cd "${ROOT}/src" && grep -rnE '^[[:space:]]*(extern[[:space:]].*[ *]toml_[a-z_0-9]+[[:space:]]*\(|typedef struct toml_)' . | tr '\n' ' ')" ""
# 5
sha() { if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }
for f in tomlc17.c tomlc17.h LICENSE; do
    h="$(sha "${ROOT}/stdlib/vendor/tomlc17/${f}" 2>/dev/null)"
    expect "5 ${f} is the pinned file" "$(tr -s ' \n' ' ' < "${ROOT}/stdlib/vendor/README.md" | grep -c -F "\`${f}\` \`${h:-none}\`")" "1"
done
# 6
mkdir -p "${WORK}/t/src" "${WORK}/t/stdlib/vendor"
cp -R "${ROOT}/src/stdlib" "${WORK}/t/src/stdlib"
cp "${ROOT}"/stdlib/*.tki "${WORK}/t/stdlib/"
TKC_STDLIB_DIR="${WORK}/t/src/stdlib" "${TKC}" "${WORK}/p.tk" --out "${WORK}/q" > "${WORK}/log" 2>&1; rc=$?
expect "6 a missing vendored source is named" \
    "$([ "${rc}" -ne 0 ] && echo refused) $(grep -c "missing vendored dependency 'tomlc17', required by module std.toml" "${WORK}/log")" "refused 1"

echo "C2780: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
