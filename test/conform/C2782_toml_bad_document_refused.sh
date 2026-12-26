#!/usr/bin/env bash
# C2782_toml_bad_document_refused.sh — a document that is not TOML, or holds a
# value that cannot be represented, is a $tomlerr at load with the line of the
# mistake (story 127.743).
#
# The previous parser kept the raw text of a value and judged it only when it
# was read, and never checked UTF-8, so cases 1-15 loaded: a mistyped value was
# found by whoever read the key, or never.
#
# Cases 16-20 pin the form of the message, "line N: reason", and the line:
# tomlc17 reports a missing closing quote on the line AFTER it (it counts the
# newline first), which src/stdlib/toml.c corrects; a control character in a
# string keeps its own line.
#
# Negative control: with TKC=<tkc of 613fa47e> cases 1-15 print "ok N".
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
cat > "${WORK}/p.tk" <<'EOT'
m=main;i=io:std.io;i=toml:std.toml;i=args:std.args;
f=main():i64{
  let p = mt args.get(1) {$ok:v v;$err:e < 2};
  mt toml.loadfile(p) {$ok:v io.println("ok \(toml.len(v))");$err:e io.println(e.msg)};
  <0
};
EOT
for O in 0 2; do
    "${TKC}" "${WORK}/p.tk" -O${O} --out "${WORK}/p${O}" > "${WORK}/log" 2>&1 \
        || { echo "FAIL build -O${O}"; head -c 600 "${WORK}/log"; echo "0 passed, 1 failed"; exit 1; }
done
D="${WORK}/d.toml"
# load NAME WANT: the document in ${D}, at -O0 and -O2
load() {
    for O in 0 2; do
        expect "$1 (-O${O})" "$( (ulimit -t 60; "${WORK}/p${O}" --allow-read "${D}") 2>&1 | head -c 300)" "$2"
    done
}
printf 'x=1\na=yes\n' > "${D}"; load "1 not a value"               "line 2: invalid value"
printf 'a=1.\n' > "${D}"; load "2 a trailing decimal point"  "line 1: decimal point must be surrounded by digits"
printf 'a=1__0\n' > "${D}"; load "3 two underscores"           "line 1: underscore only allowed between digits"
printf 'a=007\n' > "${D}"; load "4 leading zeros"             "line 1: leading 0 in numbers"
printf 'a=2024-13-01\n' > "${D}"; load "5 month 13"                  "line 1: invalid date"
printf 'a=99999999999999999999\n' > "${D}"; load "6 past i64"                  "line 1: error parsing integer"
printf 'a=1e400\n' > "${D}"; load "7 past f64"                  "line 1: error parsing float"
printf 'a=1e-400\n' > "${D}"; load "8 underflows to 0"           "line 1: error parsing float"
printf 'a=23:59:60\n' > "${D}"; load "9 second 60"                 "line 1: invalid time"
printf 'a=0000-01-01\n' > "${D}"; load "10 year 0"                   "line 1: invalid date"
printf 'x=1\n\na="caf\351"\n' > "${D}"; load "11 Latin-1"                  "line 3: invalid UTF-8"
printf '# \377\n' > "${D}"; load "12 bad UTF-8 in a comment"   "line 1: invalid UTF-8"
printf 'a="\355\240\200"\n' > "${D}"; load "13 an encoded surrogate"     "line 1: invalid UTF-8"
printf '# \001\n' > "${D}"; load "14 a control character in a comment" "line 1: bad control char in comment"
printf 'a={}\n[a.b]\n' > "${D}"; load "15 a header extends an inline table" "line 2: inline table cannot be extended"
printf 'a="x\nb=1\n' > "${D}"; load "16 no closing quote"         "line 1: unterminated string"
printf "x=1\r\na='x\r\nb=1\r\n" > "${D}"; load "17 no closing quote, CRLF"   "line 2: unterminated string"
printf 'x=1\na="x\001y"\n' > "${D}"; load "18 a control character in a string" "line 2: invalid char in string"
printf 'a=1 b=2\n' > "${D}"; load "19 two on a line"            "line 1: extra characters after the value or table header"
printf 'a=1\n"a\\u0000b"=2\n' > "${D}"; load "20 two keys that are one \$str" "line 2: duplicate key (a \$str ends at U+0000)"
# 21: a message that quotes a long key is cut on a character, not inside one
{ gen() { awk 'BEGIN{for(i=0;i<150;i++) printf "\303\251"}' < /dev/null; }
  K="$(gen)"; printf '"%s"=1\n"%s".b=1\n' "${K}" "${K}"; } > "${WORK}/k.toml"
expect "21 a cut message is still UTF-8" \
    "$("${WORK}/p2" --allow-read "${WORK}/k.toml" 2>/dev/null | iconv -f UTF-8 -t UTF-8 > "${WORK}/u" 2>/dev/null && head -c 30 "${WORK}/u")" \
    "line 2: cannot locate table at"

echo "C2782: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
