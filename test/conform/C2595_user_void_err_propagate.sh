#!/usr/bin/env bash
# C2595_user_void_err_propagate.sh — `!` on a call of a USER `void!$E`
# function propagates its error (127.664).
#
# THE DEFECT.  The `!` lowering (llvm.c NODE_PROPAGATE_EXPR) returned before
# looking at the callee whenever the call's LLVM type was void ("void fn ->
# always Ok, no check").  A user `void!$E` function lowers to `void` and
# reports failure through @tk_current_error like any `T!$E` one (114.55;
# 127.112 clears it on the implicit ok return), so `chk(n)!$e` dropped the
# error: `f=go(n:i64):i64!$e{chk(n)!$e;<n}` returned `$ok` with -1 for a
# chk that failed.  The void shortcut now applies only to a callee with no
# error channel.
#
# Cases:
#   1 failure propagates through `!` and the sum payload is matched: neg
#   2 success continues: ok 3
#   3 the enclosing function is void!$e too: failure stops it before "after"
#   4 the enclosing function is void!$e too: success runs on to "after"
#   5 a failure re-raised into a different user sum the checker cannot see
#     past is still a check-time error (E4076), not a silent pass
#
# Negative control: TKC=<integrate/wave-gg-1223 at ebde33c0>/toke -> case 1
# prints "ok -1" and case 3 prints "after" then "ok".
#
# Story: 127.664
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;
t=$e{$bad:$str};
f=chk(n:i64):void!$e{ if(n<0){<$e{$bad:"neg"}}};
f=go(n:i64):i64!$e{ chk(n)!$e; <n };
f=outer(n:i64):void!$e{ chk(n)!$e; io.println("after") };
f=main():i64{
  io.println(mt go(-1) {$ok:v "ok \(v)";$err:e mt e {$bad:m m}});
  io.println(mt go(3) {$ok:v "ok \(v)";$err:e "err"});
  io.println(mt outer(-1) {$ok:v "ok";$err:e mt e {$bad:m "outer \(m)"}});
  io.println(mt outer(1) {$ok:v "ok";$err:e "err"});
  <0
};
EOF
if ! "${TKC}" "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 900 "${WORK}/build.log"; echo; echo "C2595: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
expect "1-failure-propagates" "$(printf '%s\n' "${OUT}" | sed -n 1p)" "neg"
expect "2-success-continues"  "$(printf '%s\n' "${OUT}" | sed -n 2p)" "ok 3"
expect "3-void-enclosing-err" "$(printf '%s\n' "${OUT}" | sed -n 3p)" "outer neg"
expect "4-void-enclosing-ok"  "$(printf '%s\n' "${OUT}" | sed -n 4,5p | tr '\n' '|')" "after|ok|"
cat > "${WORK}/q.tk" <<'EOF'
m=main;i=io:std.io;
t=$e{$bad:$str};
t=$g{$other:i64};
f=chk(n:i64):void!$e{ if(n<0){<$e{$bad:"neg"}}};
f=go(n:i64):i64!$g{ chk(n)!$g; <n };
f=main():i64{ <0 };
EOF
"${TKC}" --check "${WORK}/q.tk" > "${WORK}/q.log" 2>&1
expect "5-cross-type-E4076"   "$(grep -o '"error_code":"E4076"' "${WORK}/q.log" | head -1)" '"error_code":"E4076"'
echo "C2595: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
