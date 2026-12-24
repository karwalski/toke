#!/usr/bin/env bash
# C2635_sse_empty_fields_unset.sh — sse.emit writes no `id:` or `event:` line
# for an empty field (127.666).
#
# THE DEFECT.  tk_sse_emit_w (sse_glue.c) handed the $sseevent string fields to
# the formatter as they were, and the formatter omits a field only when it is
# NULL.  toke has no null $str, so `id:""` -- the only way to say "no id" --
# wrote `id: `, which the WHATWG event-stream rules define as a reset of the
# client's last event ID: it reconnects without Last-Event-ID, and the resume
# position is lost.  "" now means "not set" for id and event, as 0 does for
# retry.
#
# Cases (the exact bytes on fd 1):
#   1 id "" and event ""           -> data only
#   2 id "7", event ""             -> data, id
#   3 id "", event "tick"          -> event, data
#   4 every field set              -> event, data, id, retry
#   5 data "" is still written     -> one empty data line
#
# Negative control: C2635_STDLIB=<a tree at 1cc77086>/src/stdlib -> cases 1, 2,
# 3 and 5 fail (empty `event: ` / `id: ` lines), case 4 passes.
#
# Story: 127.666
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2635_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT

cat > "${WORK}/s.tk" <<'EOT'
m=main;i=sse:std.sse;
f=ev(id:$str;name:$str;data:$str;retry:u64):void!$sseerr{
  sse.emit($ssectx{id:1;open:true};$sseevent{id:id;event:name;data:data;retry:retry})!$sseerr
};
f=main():i64{
  mt ev("";"";"one";0) {$ok:v 0;$err:e 1};
  mt ev("7";"";"two";0) {$ok:v 0;$err:e 1};
  mt ev("";"tick";"three";0) {$ok:v 0;$err:e 1};
  mt ev("8";"tick";"four";250) {$ok:v 0;$err:e 1};
  mt ev("";"";"";0) {$ok:v 0;$err:e 1};
  <0
};
EOT
if ! "${TKC}" --allow-all "${WORK}/s.tk" -o "${WORK}/s" > "${WORK}/s.log" 2>&1; then
    echo "BUILD-FAILED"; head -c 600 "${WORK}/s.log"; echo; echo "C2635: 0 passed, 5 failed"; exit 1
fi
"${WORK}/s" > "${WORK}/out" 2>"${WORK}/err"
# Newlines shown as '|'; every block ends in an empty line, so '||' splits them.
OUT="$(tr '\n' '|' < "${WORK}/out")"
block() { printf '%s' "${OUT}" | sed 's/||/\
/g' | sed -n "${1}p"; }
expect "1-both-empty"  "$(block 1)" "data: one"
expect "2-id-only"     "$(block 2)" "data: two|id: 7"
expect "3-event-only"  "$(block 3)" "event: tick|data: three"
expect "4-all-set"     "$(block 4)" "event: tick|data: four|id: 8|retry: 250"
expect "5-empty-data"  "$(block 5)" "data: "
echo "C2635: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
