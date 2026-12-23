#!/usr/bin/env bash
# C2592_void_err_payloads.sh — a `void!E` std call binds its error payload:
# sse.emit, sse.emitdata, ws.send, ws.sendbytes, router.serve and
# dashboard.serve raise a real {msg} box, and `$err:e` reads it (127.588).
#
# THE DEFECT, in two halves.  (1) llvm.c's stdlib_err_payload_type answered
# only for slot wrappers, and a `void!E` export is not one (its arm is chosen
# on the status word, 127.95), so the $err arm of every `void!E` std call
# bound nil: `e.msg` died "RT005: nil dereference".  (2) Their glue could not
# have filled it anyway: sse stored the payload-less flag 1, and ws, router
# and dashboard returned -1 with the slot untouched.  The glue now raises the
# box on every failure path and clears the slot on success (C375 check 6),
# and the compiler binds it.
#
# Cases:
#   1 sse.emitdata on a closed context, nested in a function -> sse.emitdata: context is closed
#   2 sse.emit on a closed context                         -> sse.emit: context is closed
#   3 a let-bound sse.emitdata failure binds the payload (135.16)
#   4 sse.emitdata on an open context (fd 1) writes the event and takes $ok
#   5 ws.send on a value ws.connect did not make           -> ws.send: not an open connection
#   6 ws.sendbytes on the same                             -> ws.sendbytes: not an open connection
#   7 router.serve on port 70000                           -> router.serve: port out of range
#   8 dashboard.serve on port 70000                        -> dashboard.serve: port out of range
#   9 C375 check 6 is clean (every void!E glue raises a box)
#
# Negative control: C2592_STDLIB=<a tree at fddf326b>/src/stdlib with this
# tree's toke -> case 1 dies RT005 (the sse glue stores the flag); fddf326b's
# toke with this tree's stdlib -> case 1 dies RT005 too (the compiler half).
#
# Story: 127.588
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2592_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=main;i=io:std.io;i=sse:std.sse;i=ws:std.ws;i=ro:std.router;i=dash:std.dashboard;
f=emitwhy(c:$ssectx):str{ <mt sse.emitdata(c;"x") {$ok:v "ok";$err:e e.msg} };
f=main():i64{
  let shut=$ssectx{id:1;open:false};
  io.println(emitwhy(shut));
  io.println(mt sse.emit(shut;$sseevent{id:"";event:"";data:"d";retry:0}) {$ok:v "ok";$err:e e.msg});
  let lb=sse.emitdata(shut;"y");
  io.println(mt lb {$ok:v "ok";$err:e e.msg});
  io.println(mt sse.emitdata($ssectx{id:1;open:true};"hello") {$ok:v "emit-ok";$err:e e.msg});
  let fake=7 as $wsconn;
  io.println(mt ws.send(fake;"m") {$ok:v "ok";$err:e e.msg});
  io.println(mt ws.sendbytes(fake;@(1 as byte)) {$ok:v "ok";$err:e e.msg});
  io.println(mt ro.serve(ro.new();"127.0.0.1";70000) {$ok:v "ok";$err:e e.msg});
  io.println(mt dash.serve(dash.new("t";1);70000) {$ok:v "ok";$err:e e.msg});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 900 "${WORK}/build.log"; echo; echo "C2592: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>/dev/null)"
line() { printf '%s\n' "${OUT}" | sed -n "$1p"; }
expect "1-sse-emitdata-closed" "$(line 1)" "sse.emitdata: context is closed"
expect "2-sse-emit-closed"     "$(line 2)" "sse.emit: context is closed"
expect "3-let-bound"           "$(line 3)" "sse.emitdata: context is closed"
expect "4-sse-emitdata-ok"     "$(line 4)|$(line 5)|$(line 6)" "data: hello||emit-ok"
expect "5-ws-send-fake"        "$(line 7)" "ws.send: not an open connection"
expect "6-ws-sendbytes-fake"   "$(line 8)" "ws.sendbytes: not an open connection"
expect "7-router-serve-port"    "$(line 9)" "router.serve: port out of range"
expect "8-dashboard-serve-port" "$(line 10)" "dashboard.serve: port out of range"
C375="$(C375_ROOT="$(cd "${TKC_STDLIB_DIR}/../.." && pwd)" bash "${SCRIPT_DIR}/C375_err_slot_glues.sh" 2>&1 | grep -c 'FAIL 6')"
expect "9-c375-check6-clean" "${C375}" "0"
echo "C2592: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
