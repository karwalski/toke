#!/usr/bin/env bash
# C2315_sort_comparator_i64_only_e4031.sh — a `.sort` comparator returns
# exactly i64, the one canonical three-way form (story 127.557, owner
# decision 2026-11-28).
#
# THE DEFECT: tk_arr_sort orders by the sign of the comparator's widened i64
# ((r>0)-(r<0)).  A bool comparator answers 0 or 1, so for a pair c(a;b)=1
# and c(b;a)=0: not a consistent qsort order.  127.552 kept it accepted, so
# `@(5;3;9;...).sort(&gt)` (23 elements) checked clean and printed a
# mis-sorted array; small inputs happened to come out sorted.
#
# THE FIX: types.c check_combinator_fn_sig: `.sort` takes (T;T):i64 and every
# other return is E4031 on the comparator argument, no `fix`.  f64 and the
# other integer widths are rejected with bool: design.md allows exactly one
# canonical syntactic form, and the spec names i64 (toke-spec-v0.4.md).
#
# WHAT THIS CHECKS (`tkc --check`, structured JSON, schema 1.0):
#   1. E4031 with exact expected/got and no `fix` for a bool comparator as
#      &f, as a closure literal, through `let g=&f`, through a
#      function-typed parameter, and on the 23-element repro; for an f64
#      comparator over @f64; for i32 and u64 comparators;
#   2. clean: an i64 comparator (&f, closure, `let g=&f`, function-typed
#      parameter, descending b-a), and an untyped closure (no declared
#      return) is left unchecked, as 127.552 leaves it;
#   3. E4026 for `.sort()` with no comparator, unchanged.
#
# Negative control: main 1c897eaa reports nothing for the cases in 1.
#
# Story: 127.557
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2315_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2315: .sort comparator must return i64 (127.557)"
echo "-------------------------------------------------"

# check NAME BODY WANT [DECL] -- WANT is "clean" or "CODE|expected|got[|message]"
# ("-" = any); DECL is an extra top-level declaration.
check() {
  local name="$1" body="$2" want="$3" decl="${4:-}"
  printf 'm=p;\n%s\nf=cmp(a:i64;b:i64):i64{<a-b};\nf=desc(a:i64;b:i64):i64{<b-a};\nf=lt(a:i64;b:i64):bool{<a<b};\nf=gt(a:i64;b:i64):bool{<a>b};\nf=cmpf(a:f64;b:f64):f64{<a-b};\nf=c32(a:i32;b:i32):i32{<a-b};\nf=cu(a:u64;b:u64):u64{<a-b};\nf=main():i64{\n  let ns=@(3;1;2);\n  let fs=@(2.5;1.5);\n  let n32=@(2 as i32;1 as i32);\n  let nu=@(2 as u64;1 as u64);\n  %s\n  <0\n};\n' "$decl" "$body" > d.tk
  "${TKC}" --check d.tk > d.out 2>&1
  local r
  r=$(python3 - d.out "$want" <<'PY'
import json, sys
recs = []
for line in open(sys.argv[1]):
    line = line.strip()
    if line.startswith("{"):
        try: recs.append(json.loads(line))
        except ValueError: pass
want = sys.argv[2]
if want == "clean":
    print("OK" if not recs else "unexpected: %s" % [r.get("error_code") for r in recs]); sys.exit()
parts = want.split("|"); code, exp, got = parts[0], parts[1], parts[2]
if len(recs) != 1: print("want one %s, got %s" % (code, [(r.get("error_code"), r.get("message")) for r in recs])); sys.exit()
r = recs[0]
bad = []
if r.get("error_code") != code: bad.append("code %s" % r.get("error_code"))
if exp != "-" and r.get("expected") != exp: bad.append("expected %r" % r.get("expected"))
if got != "-" and r.get("got") != got: bad.append("got %r" % r.get("got"))
if "fix" in r: bad.append("has fix %r" % r.get("fix"))
if len(parts) > 3 and parts[3] not in r.get("message", ""): bad.append("message %r" % r.get("message"))
if r.get("schema_version") != "1.0" or r.get("stage") != "type_check" or r.get("severity") != "error": bad.append("schema")
print("OK" if not bad else "; ".join(bad))
PY
)
  [ "$r" = OK ] && pass "$name" || fail "$name: $r"
}

B='E4031|(i64;i64):i64|(i64;i64):bool|a bool answers only two ways'
check "bool comparator &f"               'let a=ns.sort(&lt);'                                  "$B"
check "bool comparator closure"          'let a=ns.sort(fn(a:i64;b:i64):bool{<a<b});'           "$B"
check "bool comparator via let"          'let g=&gt;let a=ns.sort(g);'                          "$B"
check "bool comparator via fn param"     'let a=via(ns;&lt);'                                   "$B" 'f=via(xs:@i64;c:(i64;i64):bool):@i64{<xs.sort(c)};'
check "bool comparator, 23-element repro" 'let a=@(5;3;9;1;7;2;8;4;6;0;15;11;13;12;14;10;19;17;18;16;3;9;1).sort(&gt);' "$B"
check "f64 comparator over @f64"         'let a=fs.sort(&cmpf);'                                'E4031|(f64;f64):i64|(f64;f64):f64|three-way'
check "i32 comparator over @i32"         'let a=n32.sort(&c32);'                                'E4031|(i32;i32):i64|(i32;i32):i32|three-way'
check "u64 comparator over @u64"         'let a=nu.sort(&cu);'                                  'E4031|(u64;u64):i64|(u64;u64):u64|three-way'
check "i64 comparator &f clean"          'let a=ns.sort(&cmp);'                                 'clean'
check "i64 comparator descending clean"  'let a=ns.sort(&desc);'                                'clean'
check "i64 comparator closure clean"     'let a=ns.sort(fn(a:i64;b:i64):i64{<a-b});'            'clean'
check "i64 comparator via let clean"     'let g=&cmp;let a=ns.sort(g);'                         'clean'
check "i64 comparator via fn param clean" 'let a=via(ns;&cmp);'                                 'clean' 'f=via(xs:@i64;c:(i64;i64):i64):@i64{<xs.sort(c)};'
check "untyped closure left unchecked"   'let a=ns.sort(fn(a:i64;b:i64){<a<b});'                'clean'
check "sort() without comparator E4026"  'let a=ns.sort();'                                     'E4026|-|-'

echo ""
echo "C2315: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
