#!/usr/bin/env bash
# C2590_llm_err_payloads.sh — std.llm and std.llmtool failures raise a real
# $llmerr {msg; code} box, so `$err:e` binds and `e.msg` / `e.code` can be
# read (127.588).
#
# THE DEFECT.  llm_glue.c's four and llm_tool_glue.c's three `T!llmerr`
# wrappers stored the payload-less flag 1 on every failure: the $err arm was
# taken with `e` nil, so `e.msg` died "RT005: nil dereference".  std.llmtool
# had a second, compiler-side half: its .tki spells the error `llm.llmerr`
# (a type std.llm declares), and stdlib_err_payload_type looked that name up
# verbatim, so the arm bound nil whatever the glue stored.  The qualifier is
# now dropped before the lookup (the layout is registered as `llmerr`).
#
# Cases (no network: a refused port on 127.0.0.1, and a local one-shot
# HTTP server answering every POST with 401):
#   1 llm.complete, connection refused       -> msg names the call, code 0
#   2 llm.chat, a record-literal client      -> not a client made by llm.client
#   3 llm.chatstream, no messages            -> no messages
#   4 llm.complete, provider answers 401     -> code 401
#   5 llmtool.parsetoolcalls, no tool call   -> msg (compiler half: llm.llmerr binds)
#   6 llmtool.chatwithtools, refused         -> msg names the call
#   7 llmtool.submitresult, refused          -> msg names the call
#   8 a let-bound failure binds the payload too (135.16)
#   9 C375 lists no llm/llmtool wrapper as payload-less
#
# Negative control: C2590_STDLIB=<a tree at fddf326b>/src/stdlib — case 1
# dies "RT005: nil dereference"; with only llvm.c's qualifier strip reverted,
# case 5 dies RT005.
#
# Story: 127.588
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${C2590_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; SRV=""
trap '[ -n "${SRV}" ] && kill "${SRV}" 2>/dev/null; rm -rf "${WORK}"' EXIT

# A server that answers every request 401, on a kernel-chosen port.
cat > "${WORK}/srv.py" <<'EOF'
import http.server, sys
class H(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        n = int(self.headers.get('Content-Length') or 0); self.rfile.read(n)
        b = b'{"error":{"message":"bad key"}}'
        self.send_response(401); self.send_header('Content-Type', 'application/json')
        self.send_header('Content-Length', str(len(b))); self.end_headers(); self.wfile.write(b)
    def log_message(self, *a): pass
s = http.server.HTTPServer(('127.0.0.1', 0), H)
open(sys.argv[1], 'w').write(str(s.server_address[1]))
s.serve_forever()
EOF
python3 "${WORK}/srv.py" "${WORK}/port" > /dev/null 2>&1 &
SRV=$!; disown "${SRV}" 2>/dev/null || true
for _ in $(seq 1 100); do [ -s "${WORK}/port" ] && break; sleep 0.1; done
PORT="$(cat "${WORK}/port" 2>/dev/null)"
if [ -z "${PORT}" ]; then echo "FAIL harness: local server did not start"; echo "C2590: 0 passed, 1 failed"; exit 1; fi

cat > "${WORK}/p.tk" <<EOF
m=main;i=io:std.io;i=llm:std.llm;i=lt:std.llmtool;i=s:std.str;
f=show(e:\$llmerr):str{ <s.concat(e.msg;s.concat("|";s.fromint(e.code as i64))) };
f=main():i64{
  let dead=llm.client("http://127.0.0.1:1";"k";"m");
  let deny=llm.client("http://127.0.0.1:${PORT}";"k";"m");
  let fake=\$llmclient{provider:"x";model:"y"};
  let one=@(\$llmmsg{role:"user";content:"hi"});
  let none=mt s.split("";",") {\$ok:v @();\$err:e @()};
  io.println(mt llm.complete(dead;"hi") {\$ok:v v;\$err:e show(e)});
  io.println(mt llm.chat(fake;one) {\$ok:v "ok";\$err:e show(e)});
  io.println(mt llm.chatstream(dead;@()) {\$ok:v "ok";\$err:e show(e)});
  io.println(mt llm.complete(deny;"hi") {\$ok:v v;\$err:e s.fromint(e.code as i64)});
  io.println(mt lt.parsetoolcalls("nope") {\$ok:v "ok";\$err:e show(e)});
  io.println(mt lt.chatwithtools(dead;one) {\$ok:v "ok";\$err:e e.msg});
  io.println(mt lt.submitresult(dead;one;\$toolresult{id:"1";content:"x";error:false}) {\$ok:v "ok";\$err:e e.msg});
  let lb=llm.complete(dead;"again");
  io.println(mt lb {\$ok:v v;\$err:e show(e)});
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" -o "${WORK}/b" > "${WORK}/build.log" 2>&1; then
    echo "FAIL build"; head -c 900 "${WORK}/build.log"; echo; echo "C2590: 0 passed, 1 failed"; exit 1
fi
OUT="$( (cd "${WORK}" && ./b) 2>&1)"
line() { printf '%s\n' "${OUT}" | sed -n "$1p"; }
expect "1-complete-refused"      "$(line 1)" "llm.complete: TCP connect failed|0"
expect "2-chat-literal-client"   "$(line 2)" "llm.chat: not a client made by llm.client|0"
expect "3-chatstream-no-msgs"    "$(line 3)" "llm.chatstream: no messages|0"
expect "4-complete-http-401"     "$(line 4)" "401"
expect "5-parsetoolcalls-binds"  "$(line 5)" "llmtool.parsetoolcalls: no tool call in the input|0"
expect "6-chatwithtools-refused" "$(line 6)" "llmtool.chatwithtools: TCP connect failed"
expect "7-submitresult-refused"  "$(line 7)" "llmtool.submitresult: TCP connect failed"
expect "8-let-bound"             "$(line 8)" "llm.complete: TCP connect failed|0"
C375="$(C375_ROOT="$(cd "${TKC_STDLIB_DIR}/../.." && pwd)" bash "${SCRIPT_DIR}/C375_err_slot_glues.sh" 2>&1 | grep -c 'FAIL [45]: tk_llm')"
expect "9-c375-no-llm-payloadless" "${C375}" "0"
echo "C2590: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
