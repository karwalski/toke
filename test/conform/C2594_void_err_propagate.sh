#!/usr/bin/env bash
# C2594_void_err_propagate.sh — `!` on a `void!E` std call propagates the
# failure and its payload, and lets a success through (127.637).
#
# THE DEFECT.  A `void!E` std call (127.95) returns a status word: 0 for
# success, -1 for failure.  The `!` lowering (llvm.c NODE_PROPAGATE_EXPR)
# classified the callee only as a parse wrapper, a file box wrapper or a slot
# wrapper, and a `void!E` export is none of them, so it fell back to the
# value sentinel `status != 0`.  Both directions were wrong:
# `f=go(c:$ssectx):i64!$sseerr{sse.emitdata(c;"x")!$sseerr;<1}` on a closed
# context took $ok with 1, and on an open context wrote the event and then
# propagated a payload-less error (the caller's `e.msg` died RT005).  The
# `!` now tests `status == 0` and passes the box the glue raised through
# (C375 check 6: every `void!E` glue raises one on every failure path).
#
# Cases, each inside a `T!E` function that propagates with `!`:
#   1 sse.emitdata on a closed context   -> sse.emitdata: context is closed
#   2 sse.emit on a closed context       -> sse.emit: context is closed
#   3 ws.send on a value ws.connect did not make -> ws.send: not an open connection
#   4 ws.sendbytes on the same           -> ws.sendbytes: not an open connection
#   5 router.serve on port 70000         -> router.serve: port out of range
#   6 dashboard.serve on port 70000      -> dashboard.serve: port out of range
#   7 sse.emitdata on an open context (fd 1) writes and continues: ok 1
#   8 sse.emit on an open context writes and continues: ok 2
#   9 propagated into a record of the same layout ($other{msg:$str}): payload read
#  10 the enclosing function is itself `void!$sseerr` (a `ret void` exit):
#     failure propagates with its payload, success takes $ok
#  11 the `!` test reads the status word: the IR compares the call's
#     result with `icmp eq i64 ..., 0` (127.637 marker)
#
# json.streamemit is the seventh `void!E` export; it is quarantined
# (E4027: no glue symbol), so no program can call it.
#
# Negative control: TKC=<integrate/wave-gg-1223 at ebde33c0>/toke -> cases
# 1-6 print "ok 1".."ok 6" (the failure swallowed), case 7 and 8 die RT005
# after writing the event, case 11 finds no marker.
#
# Story: 127.637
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
m=main;i=io:std.io;i=sse:std.sse;i=ws:std.ws;i=ro:std.router;i=dash:std.dashboard;
t=$other{msg:$str};
f=emitd(c:$ssectx):i64!$sseerr{ sse.emitdata(c;"x")!$sseerr; <1 };
f=emite(c:$ssectx):i64!$sseerr{ sse.emit(c;$sseevent{id:"";event:"";data:"d";retry:0})!$sseerr; <2 };
f=wsend(w:$wsconn):i64!$wserr{ ws.send(w;"m")!$wserr; <3 };
f=wsendb(w:$wsconn):i64!$wserr{ ws.sendbytes(w;@(1 as byte))!$wserr; <4 };
f=rserve(p:u64):i64!$routererr{ ro.serve(ro.new();"127.0.0.1";p)!$routererr; <5 };
f=dserve(p:i64):i64!$dasherr{ dash.serve(dash.new("t";1);p)!$dasherr; <6 };
f=cross(c:$ssectx):i64!$other{ sse.emitdata(c;"x")!$other; <7 };
f=outer(c:$ssectx):void!$sseerr{ sse.emitdata(c;"z")!$sseerr };
f=main():i64{
  let shut=$ssectx{id:1;open:false};
  let live=$ssectx{id:1;open:true};
  let fake=7 as $wsconn;
  io.println(mt emitd(shut) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt emite(shut) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt wsend(fake) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt wsendb(fake) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt rserve(70000) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt dserve(70000) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt emitd(live) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt emite(live) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt cross(shut) {$ok:v "ok \(v)";$err:e "other \(e.msg)"});
  io.println(mt outer(shut) {$ok:v "outer-ok";$err:e "outer \(e.msg)"});
  io.println(mt outer(live) {$ok:v "outer-ok";$err:e "outer \(e.msg)"});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 900 "${WORK}/build.log"; echo; echo "C2594: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
# the events written to fd 1 are interleaved; keep only the result lines
RES="$(printf '%s\n' "${OUT}" | grep -v -e '^data: ' -e '^event: ' -e '^id: ' -e '^$')"
line() { printf '%s\n' "${RES}" | sed -n "$1p"; }
expect "1-sse-emitdata-closed"  "$(line 1)" "sse.emitdata: context is closed"
expect "2-sse-emit-closed"      "$(line 2)" "sse.emit: context is closed"
expect "3-ws-send-fake"         "$(line 3)" "ws.send: not an open connection"
expect "4-ws-sendbytes-fake"    "$(line 4)" "ws.sendbytes: not an open connection"
expect "5-router-serve-port"    "$(line 5)" "router.serve: port out of range"
expect "6-dashboard-serve-port" "$(line 6)" "dashboard.serve: port out of range"
expect "7-sse-emitdata-ok"      "$(line 7)|$(printf '%s\n' "${OUT}" | grep -c '^data: x$')" "ok 1|1"
expect "8-sse-emit-ok"          "$(line 8)|$(printf '%s\n' "${OUT}" | grep -c '^data: d$')" "ok 2|1"
expect "9-same-layout-record"   "$(line 9)" "other sse.emitdata: context is closed"
expect "10-void-enclosing"      "$(line 10)|$(line 11)|$(printf '%s\n' "${OUT}" | grep -c '^data: z$')" \
       "outer sse.emitdata: context is closed|outer-ok|1"
if "${TKC}" --allow-all --emit-llvm "${WORK}/p.tk" -o "${WORK}/p.ll" > /dev/null 2>&1; then
    N="$(grep -c '127.637 void!E status 0 = ok' "${WORK}/p.ll")"
else N="build-failed"; fi
expect "11-status-word-test"    "${N}" "8"
echo "C2594: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
