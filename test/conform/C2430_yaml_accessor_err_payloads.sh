#!/usr/bin/env bash
# C2430_yaml_accessor_err_payloads.sh -- every std.yaml T!$yamlerr call binds
# its $yamlerr variant in the $err arm (story 127.601).
#
# THE DEFECT: yaml_glue.c's tk_yaml_dec_w / str_w / i64_w / f64_w / bool_w /
# arr_w stored the payload-less flag 1 on failure (runtime-abi.md 7.2, "failed,
# no payload"), so `$err:e` bound nil.  A match over $yamlerr's variants, which
# docs/stdlib/yaml.md documents, compiled clean and died
# `RT005: nil dereference`:
#     mt yaml.str(y;"zz") {$ok:v v;$err:e mt e {$parse:m ..;$type:m ..;
#                                                $missing:m ..;$toolarge:m ..}}
# std.toon had the same defect (127.241, 127.246 (2)); 127.577 gave std.yaml's
# yaml.fromjson the {tag, msg} box only.
#
# THE FIX: every one of them raises the box ($parse 0, $type 1, $missing 2,
# $toolarge 3), its message naming the call and, for an accessor, the key:
# `yaml.i64: not an i64: n`, `yaml.str: missing key: zz`.  An ok return still
# clears the slot (127.123).
#
# WHAT THIS DRIVES (one toke program, under tk_run's hang guard):
#   1. yaml.dec("") is $parse;
#   2. each accessor on a missing key is $missing with its call and key;
#   3. i64/f64/bool on a value of the wrong kind are $type with call and key;
#   4. yaml.fromjson past the depth limit is $toolarge (127.577, unchanged);
#   5. $ok still works after an $err on the same document: i64, bool, str,
#      arr, f64 (a 0 and a false are values, C106), and a failed dec's
#      fallback document answers $missing.
#
# Negative control: with the pre-127.601 yaml_glue.c (36fc3cac), case 1
# dies RT005: nil dereference, exit 1, before printing a line.
#
# Story: 127.601
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2430_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2430: std.yaml accessors bind their \$yamlerr variant (127.601)"
echo "----------------------------------------------------------------"

# One arm set, written out at every call: a toke function cannot yet take the
# variant through a helper without restating the sum.
ARMS='$err:e mt e {$parse:m "PARSE:\(m)";$type:m "TYPE:\(m)";$missing:m "MISSING:\(m)";$toolarge:m "TOOLARGE:\(m)"}'
DEEP="$(printf '%0.s[' $(seq 1 257))1$(printf '%0.s]' $(seq 1 257))"
cat > p.tk <<TOKE
m=p;
i=io:std.io;
i=yaml:std.yaml;
f=main():i64{
  io.println(mt yaml.dec("") {\$ok:v "ok";${ARMS}});
  let y=mt yaml.dec("n: abc\nk: 42\nz: 0\nx: 1.5\nb: maybe\nf: false\ns: hi\nl:\n  - a\n  - b\n") {\$ok:v v;\$err:e yaml.empty()};
  io.println(mt yaml.str(y;"zz") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.i64(y;"zz") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.f64(y;"zz") {\$ok:v "ok";${ARMS}});
  io.println(mt yaml.bool(y;"zz") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.arr(y;"zz") {\$ok:v "ok:\(v.len)";${ARMS}});
  io.println(mt yaml.i64(y;"n") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.f64(y;"b") {\$ok:v "ok";${ARMS}});
  io.println(mt yaml.bool(y;"b") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.fromjson("${DEEP}") {\$ok:v "ok";${ARMS}});
  io.println(mt yaml.i64(y;"k") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.i64(y;"z") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.bool(y;"f") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.str(y;"s") {\$ok:v "ok:\(v)";${ARMS}});
  io.println(mt yaml.arr(y;"l") {\$ok:v "ok:\(v.len)";${ARMS}});
  let fx=mt yaml.f64(y;"x") {\$ok:v v;\$err:e 0.0-1.0};
  if(fx>1.0){io.println("ok:f64")}el{io.println("bad:f64")};
  let e=mt yaml.dec("") {\$ok:v v;\$err:e yaml.empty()};
  io.println(mt yaml.str(e;"k") {\$ok:v "ok:\(v)";${ARMS}});
  <0
};
TOKE
if ! "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "toke: compile"; head -8 p.log | sed 's/^/        /'
    echo "C2430: ${PASS} passed, ${FAIL} failed"; exit 1
fi
tk_run ./p > got.out 2> got.err; rc=$?
if [ "${rc}" -ne 0 ]; then
    fail "program exit $(tk_rc "${rc}")"; head -c 300 got.err | sed 's/^/        /'; echo
fi

i=0
check() {   # $1 label, $2 expected line
    i=$((i + 1))
    got="$(sed -n "${i}p" got.out)"
    if [ "${got}" = "$2" ]; then pass "$1: ${got}"
    else fail "$1"; echo "        expected: $2"; echo "        got:      ${got}"; fi
}
check "yaml.dec(\"\") is \$parse"                 'PARSE:yaml.dec: empty input'
check "yaml.str missing key is \$missing"          'MISSING:yaml.str: missing key: zz'
check "yaml.i64 missing key is \$missing"          'MISSING:yaml.i64: missing key: zz'
check "yaml.f64 missing key is \$missing"          'MISSING:yaml.f64: missing key: zz'
check "yaml.bool missing key is \$missing"         'MISSING:yaml.bool: missing key: zz'
check "yaml.arr missing key is \$missing"          'MISSING:yaml.arr: missing key: zz'
check "yaml.i64 of a word is \$type"               'TYPE:yaml.i64: not an i64: n'
check "yaml.f64 of a word is \$type"               'TYPE:yaml.f64: not an f64: b'
check "yaml.bool of \"maybe\" is \$type"           'TYPE:yaml.bool: not a bool: b'
check "yaml.fromjson 257 deep is \$toolarge"       'TOOLARGE:yaml.fromjson: the JSON nests more than 256 levels deep'
check "yaml.i64 after an \$err is \$ok"            'ok:42'
check "yaml.i64 of 0 is \$ok"                      'ok:0'
check "yaml.bool of false is \$ok"                 'ok:false'
check "yaml.str is \$ok"                           'ok:hi'
check "yaml.arr is \$ok"                           'ok:2'
check "yaml.f64 is \$ok"                           'ok:f64'
check "the empty fallback document is \$missing"   'MISSING:yaml.str: missing key: k'
n="$(wc -l < got.out | tr -d ' ')"
if [ "${n}" = "${i}" ]; then pass "exactly ${i} lines"; else fail "${n} lines, want ${i}"; fi

echo ""
echo "C2430: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
