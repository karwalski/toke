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
# Cases 22-29: a triple quote that is never closed is reported on the line it
# OPENS, not on the last line of the file, which is what tomlc17 names.  The
# quotes, comments and escapes before it must not be mistaken for it.  30 is
# the TOML 1.1 consequence docs/stdlib/toml.md states: a newline is legal in an
# inline table, so a missing } is found at what follows.
#
# Cases 31-36: a missing closing quote keeps its line and its reason whatever
# the next line holds, a control character included; a control character that
# comes first, in the same string or an earlier one, is the one reported.
#
# Negative control: with TKC=<tkc of 613fa47e> cases 1-15 print "ok N".
# Without toml_open_line in src/stdlib/toml.c cases 22-29 name the last line.
# At 2bb0fda3, which looked for a control character on the line tomlc17 named,
# cases 31-33 say "line 2" (32: "line 3"): "invalid char in string".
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

printf 'x=1\na = """one line""\nb=2\nc=3\nd=4\n' > "${D}"; load '22 """ never closed' 'line 2: unterminated """'
printf "x=1\na = '''one line''\nb=2\nc=3\n" > "${D}"; load "23 ''' never closed" "line 2: unterminated multiline lit string"
printf 'x=1\r\na=[1,\r\n """x\r\ny\r\n' > "${D}"; load '24 """ never closed, CRLF, in an array' 'line 3: unterminated """'
printf '# it is """\n"k # \\""=1\nb="""p\n\\"""q""""\nc="" # "\nd="""\nz\n' > "${D}"; load '25 after comments, escapes and closed strings' 'line 6: unterminated """'
printf "a='''x\n\\\\''''\nb='\\\\'\nc=''\nd='''\n\"\"\"\n" > "${D}"; load "26 a backslash does not escape in '''" "line 5: unterminated multiline lit string"
printf "a=\"\"\"\n'''\n\"\"\"\nb='''\"\"\"'''\nc=\"\"\"'''\n\n" > "${D}"; load '27 one kind of quote inside the other' 'line 5: unterminated """'
printf 'a="""x\\\n   y"""\nb="""x\\\n   y\n' > "${D}"; load '28 a line-ending backslash' 'line 3: unterminated """'
printf 'a="""' > "${D}"; load '29 nothing after the quotes' 'line 1: unterminated """'
printf 'x=1\na={b=1\nc=2\n' > "${D}"; load "30 no closing }" "line 3: missing comma"
printf 'a="x\n#\001\n' > "${D}"; load "31 no closing quote, a control character in the next line's comment" "line 1: unterminated string"
printf "# \"\na='x\r\n b=\"\\001\"\r\n" > "${D}"; load "32 the same with ', CRLF, in the next line's string" "line 2: unterminated string"
printf 'a="x\n\001\n' > "${D}"; load "33 the same, bare" "line 1: unterminated string"
printf 'a="x\001\nb=1\n' > "${D}"; load "34 a control character, then no closing quote" "line 1: invalid char in string"
printf 'a="""x\n\001"""\nb="y\n' > "${D}"; load '35 a control character in """, then no closing quote' "line 2: invalid char in string"
printf 'a="x\ry"\nb="z\n' > "${D}"; load "36 a bare carriage return is a control character" "line 1: invalid char in string"

echo "C2782: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
