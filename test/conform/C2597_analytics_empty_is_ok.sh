#!/usr/bin/env bash
# C2597_analytics_empty_is_ok.sh — an empty answer from std.analytics is $ok
# with zero elements, not $dferr (127.635).
#
# THE DEFECT.  The C cores return no array for an empty result, and the glue
# read that as failure: analytics.anomalies with no row past the threshold,
# on a constant column (stddev 0) or on an empty column; analytics.describe
# of a frame with no numeric column; analytics.groupstats and
# analytics.timeseries on a frame with no rows.  Each was $dferr, so a
# program could not tell "nothing matched" from "the call failed", and the
# documented `mt analytics.anomalies(..){$ok:a a;$err:e @()}` hid the
# difference.  design.md: errors are values for failures; an empty answer is
# a value.
#
# THE FIX.  Each of those is $ok @().  $dferr stays for a null dataframe, an
# absent column, a column of the wrong type, a window <= 0 and allocation
# failure; the anomalies core now flags its allocation failure (`oom`) so
# the glue can tell it from "no outlier".
#
# Frame d: `ts,v,g,k / 1,2,a,5 / 2,4,b,5 / 3,9,a,5` (k is constant; v has
# mean 5 and population stddev 2.94, so z >= 1.0 holds for rows 0 and 2).
# Frame e: d filtered to no rows (typed columns, zero rows).
#
# Negative control: TKC=<the integrate/wave-gg-1223 tree>/tkc — cases 1-7 are
# the $dferr messages ("no row reaches the threshold", "empty dataframe").
#
# Story: 127.635
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2597_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;i=an:std.analytics;i=df:std.dataframe;
f=main():i64{
  let d=mt df.fromcsv("ts,v,g,k
1,2,a,5
2,4,b,5
3,9,a,5
") {$ok:x x;$err:e df.fromrows(@();@())};
  let sd=mt df.fromcsv("g,h
a,b
") {$ok:x x;$err:e df.fromrows(@();@())};
  let e=mt df.filter(d;"v";">";"100") {$ok:x x;$err:er d};
  io.println(mt an.anomalies(d;"v";50.0) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.anomalies(d;"k";1.0) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.anomalies(e;"v";1.0) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.describe(sd) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.groupstats(e;"g";"v") {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.timeseries(e;"ts";"v";1) {$ok:r "ok \(r.len)";$err:er er.msg});
  let lb=an.anomalies(d;"v";50.0);
  io.println(mt lb {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.anomalies(d;"v";1.0) {$ok:r "ok \(r.len) \(r.get(0))";$err:er er.msg});
  io.println(mt an.anomalies(d;"zz";1.0) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.groupstats(e;"v";"v") {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.timeseries(e;"ts";"v";0) {$ok:r "ok \(r.len)";$err:er er.msg});
  io.println(mt an.describe(d) {$ok:r "ok \(r.len)";$err:er er.msg});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 600 "${WORK}/build.log"; echo; echo "C2597: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
line() { sed -n "$1p" <<<"${OUT}"; }
# The empty answers: $ok, zero elements.
expect "1-anomalies-none-past-threshold" "$(line 1)" "ok 0"
expect "2-anomalies-constant-column"     "$(line 2)" "ok 0"
expect "3-anomalies-empty-column"        "$(line 3)" "ok 0"
expect "4-describe-no-numeric-column"    "$(line 4)" "ok 0"
expect "5-groupstats-no-rows"            "$(line 5)" "ok 0"
expect "6-timeseries-no-rows"            "$(line 6)" "ok 0"
expect "7-let-bound-empty-answer"        "$(line 7)" "ok 0"
# Controls: a non-empty answer is unchanged, and real failures stay $dferr.
expect "8-anomalies-found"               "$(line 8)" "ok 2 0"
expect "9-absent-column-still-err"       "$(line 9)" "analytics.anomalies: no such column: zz"
expect "10-wrong-type-still-err"         "$(line 10)" "analytics.groupstats: column is not a string column: v"
expect "11-bad-window-still-err"         "$(line 11)" "analytics.timeseries: window must be > 0"
expect "12-describe-numeric"             "$(line 12)" "ok 3"
echo "C2597: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
