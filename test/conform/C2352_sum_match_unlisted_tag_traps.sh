#!/usr/bin/env bash
# C2352_sum_match_unlisted_tag_traps.sh -- a sum match whose value carries a
# variant no arm names traps RT012; it never runs another variant's arm
# (story 127.581).
#
# THE DEFECT.  llvm.c's sum-tag dispatch (114.41) tested every arm but the
# last, and the last was an unconditional default; the flat error-sum chain
# (127.231) did the same.  A value whose variant the match did not list ran
# the last arm's body with that variant's payload: a 2-arm $fileerr match
# given $notfound printed the $io arm's text, rc 0 -- a silent wrong answer.
#
# NOW: every arm is tested, and the fall-through block calls tk_match_trap:
# "RT012: match on a $<sum> value: no arm for its variant (tag N)", exit 1.
# The checker (E4010, C2351) requires an arm for every variant of a sum it can
# establish, so a well-typed program does not reach the trap; case 1 reaches
# it through a `mut.` copy of a std-sum parameter, which the checker does not
# follow.  The nil payload of a flat match keeps its last-arm convention.
#
# Negative control: TKC=<main 0c36c323's toke> -- case 1 prints "IO| rc=0" at
# both levels; case 3 has no tk_match_trap.  Case 2 is green on both.
#
# Story: 127.581

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
# run SRC OPT: stdout|, then the first stderr line, then rc.
run() {
    rm -f b
    tk_build "${TKC}" --allow-all "$2" --out b "$1" >/dev/null 2>&1 || { tk_build_failed $?; return; }
    tk_run ./b > o 2> e; local rc=$?
    echo "$(tr '\n' '|' < o)$(head -1 e) rc=${rc}"
}

cat > t.tk <<'EOF2'
m=t;
i=io:std.io;
i=file:std.file;
f=w(e:$fileerr):str{let x=mut.e;<mt x {$permission:m "P";$io:m "IO"}};
f=main():i64{
  io.println(mt file.read("/nonexistent-c2352/x"){$ok:v "ok";$err:e w(e)});
  <0
};
EOF2
for o in -O0 -O2; do
    expect "1 an unlisted \$fileerr variant traps RT012 ${o}" "$(run t.tk "${o}")" \
        'RT012: match on a $fileerr value: no arm for its variant (tag 0) rc=1'
done

cat > s.tk <<'EOF2'
m=s;
i=io:std.io;
t=$sh{$ci:i64;$sq:i64;$tr:i64};
f=g(s:$sh):i64{<mt s {$ci:v v+1;$sq:v v+2;$tr:v v+3}};
f=main():i64{io.println("\(g($sh{$ci:10})) \(g($sh{$sq:10})) \(g($sh{$tr:10}))");<0};
EOF2
for o in -O0 -O2; do
    expect "2 control: a complete user sum match takes each arm ${o}" "$(run s.tk "${o}")" "11 12 13| rc=0"
done

"${TKC}" --emit-llvm --out s.ll s.tk >/dev/null 2>&1
expect "3 the dispatch chain ends in tk_match_trap, not a default arm" \
    "$(grep -c 'call void @tk_match_trap' s.ll 2>/dev/null)" "1"

echo "C2352: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
