#!/usr/bin/env bash
# C2316_sort_i64_comparator_runs.sh — the canonical i64 comparator sorts the
# 127.557 repro correctly, and the bool comparator that mis-sorted it no
# longer builds (story 127.557).
#
# THE DEFECT: `@(5;3;9;1;7;2;8;4;6;0;15;11;13;12;14;10;19;17;18;16;3;9;1)
# .sort(&gt)` with gt:(i64;i64):bool built and printed
# [11,3,9,1,7,2,8,4,6,0,5,10,3,9,1,18,14,17,15,16,13,12,19]: tk_arr_sort reads
# the comparator's sign, and a bool is not a three-way order.
#
# THE FIX: a `.sort` comparator returns i64 (C2315 checks the E4031).  This
# test pins the migration target: the same input sorted by the three-way i64
# comparators the diagnostic points at.
#
# WHAT THIS CHECKS (build + run):
#   1. the bool-comparator repro fails to build with E4031 and no `fix`;
#   2. the repro sorted by `a-b` (fn ref), `b-a` (closure) and through a
#      function-typed parameter prints the correctly ordered arrays;
#   3. an @f64 sorted by a three-way i64 comparator over f64, and an @str by
#      one over str.compare, come out in order (the migration for an f64 or
#      bool comparator over non-integer elements).
#
# Negative control: main 1c897eaa builds 1 and prints the mis-sorted array.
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2316_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2316: i64 comparators sort the 127.557 repro; bool no longer builds"
echo "--------------------------------------------------------------------"

cat > bad.tk <<'TOKE'
m=p;
i=io:std.io;
i=j:std.json;
f=gt(a:i64;b:i64):bool{<a>b};
f=main():i64{
  io.println(j.enc(@(5;3;9;1;7;2;8;4;6;0;15;11;13;12;14;10;19;17;18;16;3;9;1).sort(&gt)));
  <0
};
TOKE
if "${TKC}" --out bad bad.tk >bad.err 2>&1; then
  fail "bool comparator repro built (it must be E4031)"
else
  r=$(python3 - bad.err <<'PY'
import json, sys
recs = [json.loads(l) for l in open(sys.argv[1]) if l.startswith("{")]
bad = []
if [r.get("error_code") for r in recs] != ["E4031"]: bad.append("codes %s" % [r.get("error_code") for r in recs])
elif "fix" in recs[0]: bad.append("has fix")
elif recs[0].get("got") != "(i64;i64):bool" or recs[0].get("expected") != "(i64;i64):i64": bad.append("expected/got %r/%r" % (recs[0].get("expected"), recs[0].get("got")))
print("OK" if not bad else "; ".join(bad))
PY
)
  [ "$r" = OK ] && pass "bool comparator repro is E4031, no fix, no binary" || fail "bool repro: $r"
  [ -e bad ] && fail "a binary was written for the rejected program"
fi

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=j:std.json;
i=s:std.str;
f=cmp(a:i64;b:i64):i64{<a-b};
f=via(xs:@i64;c:(i64;i64):i64):@i64{<xs.sort(c)};
f=cmpf(a:f64;b:f64):i64{if(a<b){<0-1};if(a>b){<1};<0};
f=cmps(a:str;b:str):i64{<s.compare(a;b)};
f=main():i64{
  let xs=@(5;3;9;1;7;2;8;4;6;0;15;11;13;12;14;10;19;17;18;16;3;9;1);
  io.println(j.enc(xs.sort(&cmp)));
  io.println(j.enc(xs.sort(fn(a:i64;b:i64):i64{<b-a})));
  io.println(j.enc(via(xs;&cmp)));
  let fs=@(2.5;0.5;9.25;1.5;3.0;0.0-4.5;7.75;2.25;0.25;8.5;6.0;5.5;0.0-1.0;4.0;3.5;1.0;9.0;0.75;6.5;2.0;8.0;7.0;5.0);
  let fo=fs.sort(&cmpf);
  let ok=mut.1;
  lp(let k=1;k<fo.len;k=k+1){ if(fo.get(k-1)>fo.get(k)){ ok=0 } };
  io.println("f64 \(fo.len) \(ok)");
  let ws=@("pear";"apple";"fig";"kiwi";"banana";"cherry";"date";"grape";"lemon";"mango";"lime";"plum";"quince";"melon";"olive";"peach";"nut";"yam";"zest";"elder";"ugli";"tangerine";"orange");
  io.println(s.join(",";ws.sort(&cmps)));
  <0
};
TOKE
ASC='[0,1,1,2,3,3,4,5,6,7,8,9,9,10,11,12,13,14,15,16,17,18,19]'
DSC='[19,18,17,16,15,14,13,12,11,10,9,9,8,7,6,5,4,3,3,2,1,1,0]'
STR='apple,banana,cherry,date,elder,fig,grape,kiwi,lemon,lime,mango,melon,nut,olive,orange,peach,pear,plum,quince,tangerine,ugli,yam,zest'
if "${TKC}" --out p p.tk >build.err 2>&1; then
  out=$(./p 2>&1)
  line() { printf '%s\n' "$out" | sed -n "$1p"; }
  [ "$(line 1)" = "$ASC" ] && pass "23 elements ascending by &cmp" || fail "ascending: $(line 1)"
  [ "$(line 2)" = "$DSC" ] && pass "23 elements descending by closure b-a" || fail "descending: $(line 2)"
  [ "$(line 3)" = "$ASC" ] && pass "23 elements through a (i64;i64):i64 parameter" || fail "via param: $(line 3)"
  [ "$(line 4)" = "f64 23 1" ] && pass "23 f64 elements by a three-way i64 comparator" || fail "f64: $(line 4)"
  [ "$(line 5)" = "$STR" ] && pass "23 str elements by s.compare" || fail "str: $(line 5)"
else fail "build failed: $(head -c 300 build.err)"; fi

echo ""
echo "C2316: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
