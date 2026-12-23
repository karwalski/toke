#!/usr/bin/env bash
# C2465_yaml_fromjson_not_json.sh -- yaml.fromjson of a string that is not
# JSON is $yamlerr.$parse, never a partial document; and the depth limit
# counts an empty innermost level (story 127.600).
#
# THE DEFECT (measured on integrate/wave-ff-1223 fddf326b): the converter
# was lenient.  An element it could not read ended the conversion with the
# YAML written so far, returned as $ok: `[1@]` -> "- 1\n- ", `{"b":[1,2@]}`
# -> 20 bytes, a 60 KiB sequence ending in '@' -> 120,002 bytes.  Elided
# elements converted as empty ones (`[1,,2]` -> "- 1\n-\n- 2"), a truncated
# literal as its prefix (`[t` -> "- t") and trailing bytes were dropped
# (`{"a":1} x` -> "a: 1").  The caller could not tell any of them from a
# real conversion.  And 257 nested arrays converted when the innermost was
# empty (`[` x 257 `]` x 257), though docs/stdlib/yaml.md says at most 256
# levels; with an element inside they were $toolarge.
#
# THE FIX: yaml_from_json checks the input against the JSON grammar (RFC
# 8259) before converting; anything else is $parse, its message naming what
# is wrong and the byte offset of the first byte that is not JSON.  The
# check counts the depth, empty levels included: more than 256 is
# $toolarge, as before for a non-empty innermost level.
#
# WHAT IS ASSERTED (one toke program, printing each result):
#   1. malformed inputs -> PARSE:<message> with the offset;
#   2. 256 nested arrays around nothing convert; 257 are TOOLARGE with the
#      depth message;
#   3. valid JSON still converts, and a $ok after an $err reads clean.
#
# Negative control: on fddf326b every case in 1 prints OK[...] (the
# partial or lenient YAML) and the 257-level case in 2 prints OK.
#
# Story: 127.600
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2465_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2465: yaml.fromjson of a string that is not JSON is \$parse (127.600)"
echo "---------------------------------------------------------------------"

D256E="$(printf '%0.s[' $(seq 1 256))$(printf '%0.s]' $(seq 1 256))"
D257E="$(printf '%0.s[' $(seq 1 257))$(printf '%0.s]' $(seq 1 257))"
cat > p.tk <<TOKE
m=p;
i=io:std.io;
i=yaml:std.yaml;
f=y(s:\$str):\$str{<mt yaml.fromjson(s) {\$ok:v "OK";\$err:e mt e {\$parse:m "PARSE:\(m)";\$type:m "TYPE:\(m)";\$missing:m "MISSING:\(m)";\$toolarge:m "TOOLARGE:\(m)"}}};
f=main():i64{
  io.println(y("[1@]"));
  io.println(y("{\"b\":[1,2@]}"));
  io.println(y("[1,,2]"));
  io.println(y("{\"a\":,\"b\":1}"));
  io.println(y("[t"));
  io.println(y("{\"a\":1} x"));
  io.println(y("[1,2,]"));
  io.println(y(""));
  io.println(y("${D256E}"));
  io.println(y("${D257E}"));
  io.println(y("{\"a\":[1,true,null,\"s\"]}"));
  io.println(mt yaml.fromjson("[1,2]") {\$ok:v v;\$err:e "ERR"});
  <0
};
TOKE
WANT="PARSE:yaml.fromjson: not valid JSON: expected ',' or ']' at byte 2
PARSE:yaml.fromjson: not valid JSON: expected ',' or ']' at byte 9
PARSE:yaml.fromjson: not valid JSON: expected a value at byte 3
PARSE:yaml.fromjson: not valid JSON: expected a value at byte 5
PARSE:yaml.fromjson: not valid JSON: expected true, false or null at byte 1
PARSE:yaml.fromjson: not valid JSON: unexpected bytes after the value at byte 8
PARSE:yaml.fromjson: not valid JSON: expected a value at byte 5
PARSE:yaml.fromjson: not valid JSON: empty input at byte 0
OK
TOOLARGE:yaml.fromjson: the JSON nests more than 256 levels deep
OK
- 1
- 2"
brc=0; tk_build "${TKC}" --out p p.tk > p.log 2>&1 || brc=$?
if [ "${brc}" -ne 0 ]; then
    fail "compile: $(tk_build_failed "${brc}")"; head -8 p.log | sed 's/^/        /'
    echo "C2465: ${PASS} passed, ${FAIL} failed"; exit 1
fi
got="$(tk_run ./p 2>&1)"; rc=$?
if [ "${rc}" -ne 0 ]; then
    fail "run: exit $(tk_rc "${rc}")"
else
    # compare line by line so a failure names its case
    i=0
    while IFS= read -r w; do
        i=$((i + 1))
        g="$(printf '%s\n' "${got}" | sed -n "${i}p")"
        if [ "${g}" = "${w}" ]; then pass "line ${i}: ${w}"
        else fail "line ${i}: got [${g}], want [${w}]"; fi
    done <<< "${WANT}"
    n_got=$(printf '%s\n' "${got}" | wc -l | tr -d ' ')
    n_want=$(printf '%s\n' "${WANT}" | wc -l | tr -d ' ')
    [ "${n_got}" = "${n_want}" ] || fail "printed ${n_got} lines, want ${n_want}"
fi

echo "---------------------------------------------------------------------"
echo "C2465: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
