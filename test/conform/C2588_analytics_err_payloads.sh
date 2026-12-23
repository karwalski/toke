#!/usr/bin/env bash
# C2588_analytics_err_payloads.sh — every std.analytics failure raises a real
# $dferr box, so `$err:e` binds and `e.msg` names the call and the reason
# (127.588).
#
# THE DEFECT.  analytics_glue.c's six `T!$dferr` wrappers signalled every
# failure by storing the payload-less flag 1 in @tk_current_error.  The
# compiler took the $err arm (they are slot wrappers), but its binding was
# nil, so any read of `e.msg` died "RT005: nil dereference".  They now raise
# the {msg} box dataframe_glue.c's df_slot stores, and say which column was
# absent or of the wrong type.
#
# Cases, on the frame `ts,v,g / 1,2,a / 2,4,b / 3,9,a` (ts and v numeric,
# g a string column):
#   1 describe of a frame with no numeric column  -> $ok, zero rows (127.635:
#     an empty answer is a value; C2597 owns the empty-answer cases)
#   2 corr, absent column                          -> no such column: zz
#   3 corr, string column                          -> column is not numeric: g
#   4 anomalies, absent column                     -> no such column: zz
#   5 groupstats, group column not a string column -> column is not a string column: v
#   6 pivot, value column absent                   -> no such column: zz
#   7 timeseries, window 0                         -> window must be > 0
#   8 a let-bound failure binds the payload too (135.16)
#   9 a success after the failures takes $ok (the slot is cleared): corr 1
#  10 C375 lists no analytics wrapper as payload-less
#
# Negative control: C2588_STDLIB=<a tree at fddf326b>/src/stdlib — case 2
# dies "RT005: nil dereference" (every case red).
#
# Story: 127.588
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2588_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;i=an:std.analytics;i=df:std.dataframe;i=s:std.str;
f=main():i64{
  let d=mt df.fromcsv("ts,v,g
1,2,a
2,4,b
3,9,a
") {$ok:x x;$err:e df.fromrows(@();@())};
  let sd=mt df.fromcsv("g,h
a,b
") {$ok:x x;$err:e df.fromrows(@();@())};
  io.println(mt an.describe(sd) {$ok:r "ok \(r.len)";$err:e e.msg});
  io.println(mt an.corr(d;"ts";"zz") {$ok:r "ok";$err:e e.msg});
  io.println(mt an.corr(d;"g";"v") {$ok:r "ok";$err:e e.msg});
  io.println(mt an.anomalies(d;"zz";1.0) {$ok:r "ok";$err:e e.msg});
  io.println(mt an.groupstats(d;"v";"ts") {$ok:r "ok";$err:e e.msg});
  io.println(mt an.pivot(d;"g";"g";"zz") {$ok:r "ok";$err:e e.msg});
  io.println(mt an.timeseries(d;"ts";"v";0) {$ok:r "ok";$err:e e.msg});
  let lb=an.corr(d;"v";"nope");
  io.println(mt lb {$ok:r "ok";$err:e e.msg});
  io.println(mt an.corr(d;"v";"v") {$ok:r s.fromint(r as i64);$err:e e.msg});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 600 "${WORK}/build.log"; echo; echo "C2588: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
line() { printf '%s\n' "${OUT}" | sed -n "$1p"; }
expect "1-describe-no-numeric"   "$(line 1)" "ok 0"
expect "2-corr-absent"           "$(line 2)" "analytics.corr: no such column: zz"
expect "3-corr-not-numeric"      "$(line 3)" "analytics.corr: column is not numeric: g"
expect "4-anomalies-absent"      "$(line 4)" "analytics.anomalies: no such column: zz"
expect "5-groupstats-not-string" "$(line 5)" "analytics.groupstats: column is not a string column: v"
expect "6-pivot-absent"          "$(line 6)" "analytics.pivot: no such column: zz"
expect "7-timeseries-window"     "$(line 7)" "analytics.timeseries: window must be > 0"
expect "8-let-bound"             "$(line 8)" "analytics.corr: no such column: nope"
expect "9-ok-after-err"          "$(line 9)" "1"
C375="$(C375_ROOT="$(cd "${TKC_STDLIB_DIR}/../.." && pwd)" bash "${SCRIPT_DIR}/C375_err_slot_glues.sh" 2>&1 | grep -c 'FAIL [45]: tk_analytics_')"
expect "10-c375-no-analytics-payloadless" "${C375}" "0"
echo "C2588: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
