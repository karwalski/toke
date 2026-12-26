#!/usr/bin/env bash
# C2781_toml_limits_are_named.sh — each limit of the vendored TOML parser is a
# $tomlerr that names the limit, and the largest document inside it loads
# (story 127.743).
#
# tomlc17 has fixed limits its predecessor did not: 16384 elements per array
# and keys per table, 10 key parts, 30 levels of nesting.  Its own messages are
# "array too large" and, for nesting, "stack overflow".  src/stdlib/toml.c
# replaces them, matching the exact text, so an upgrade that rewords or moves
# a limit fails here.
#
# Negative control: with TKC=<tkc of 613fa47e> the documents past a limit load
# (or, 100,000 nested brackets, end the program with a signal).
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
gen() { awk "BEGIN{$1}" < /dev/null; }
S="(std.toml's limit)"

gen 'printf "a=["; for(i=0;i<16384;i++) printf "1,"; print "]"' > "${D}"; load "1 array of 16384"      "ok 1"
gen 'printf "a=["; for(i=0;i<16385;i++) printf "1,"; print "]"' > "${D}"; load "2 array of 16385"      "line 1: array has more than 16384 elements ${S}"
gen 'for(i=0;i<16384;i++) print "[[a]]"' > "${D}"; load "3 16384 [[a]]"         "ok 1"
gen 'for(i=0;i<16385;i++) print "[[a]]"' > "${D}"; load "4 16385 [[a]]"         "line 16385: array has more than 16384 elements ${S}"
gen 'for(i=0;i<16384;i++) print "k" i "=1"' > "${D}"; load "5 table of 16384 keys" "ok 16384"
gen 'for(i=0;i<16385;i++) print "k" i "=1"' > "${D}"; load "6 table of 16385 keys" "line 16385: table has more than 16384 keys ${S}"
echo 'a.b.c.d.e.f.g.h.i.j=1' > "${D}"; load "7 key of 10 parts"     "ok 1"
printf 'x=1\na.b.c.d.e.f.g.h.i.j.k=1\n' > "${D}"; load "8 key of 11 parts"     "line 2: key has more than 10 dotted parts ${S}"
echo '[a.b.c.d.e.f.g.h.i.j.k]' > "${D}"; load "9 header of 11 parts"  "line 1: key has more than 10 dotted parts ${S}"
N="arrays or inline tables nested more than 30 deep ${S}"
gen 'printf "a="; for(i=0;i<30;i++) printf "["; for(i=0;i<30;i++) printf "]"; print ""' > "${D}"; load "10 30 nested arrays"  "ok 1"
gen 'printf "a="; for(i=0;i<31;i++) printf "["; for(i=0;i<31;i++) printf "]"; print ""' > "${D}"; load "11 31 nested arrays"  "line 1: ${N}"
gen 'printf "a="; for(i=0;i<30;i++) printf "{b="; printf "1"; for(i=0;i<30;i++) printf "}"; print ""' > "${D}"; load "12 30 nested tables" "ok 1"
gen 'printf "a="; for(i=0;i<31;i++) printf "{b="; printf "1"; for(i=0;i<31;i++) printf "}"; print ""' > "${D}"; load "13 31 nested tables" "line 1: ${N}"
gen 'printf "a="; for(i=0;i<100000;i++) printf "["; print ""' > "${D}"; load "14 100000 open brackets" "line 1: ${N}"
gen 'printf "a="; for(i=0;i<100000;i++) printf "{b="; print ""' > "${D}"; load "15 100000 open braces"   "line 1: ${N}"
gen 'printf "a=1."; for(i=0;i<116;i++) printf "0"; print ""' > "${D}"; load "16 a number of 118 characters" "ok 1"
gen 'printf "a=1."; for(i=0;i<117;i++) printf "0"; print ""' > "${D}"; load "17 a number of 119 characters" "line 1: number too long"
# Underscores and the prefix count.  The old parser left them out, and read 19.
gen 'printf "a=0b0"; for(i=0;i<57;i++) printf "_1"; print ""' > "${D}"; load "18 0b and underscores, 117 characters" "ok 1"
gen 'printf "a=0b0"; for(i=0;i<63;i++) printf "_1"; print ""' > "${D}"; load "19 0b and underscores, 129 characters" "line 1: number too long"

echo "C2781: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
