#!/usr/bin/env bash
# C2790_closure_error_message_kept.sh — an error bound in a closure keeps its message when
# later calls fail (127.752).
#
# THE FAULT.  A std error's message lives in a ring that later failures reuse,
#   so a binding whose message is read later takes its own copy (127.683).  In a
#   closure that question was asked of the function compiled last, the answer
#   was "not read", and the arm printed a later failure's message.
# WHAT IS ASSERTED.  The message read in a closure after 40 further failures is
#   the one the same statements print in a plain function.
#
# Story: 127.752
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_closerr_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

body='    let first=t.load("zz = [[ 1");
    lp(let j=0;j<40;j=j+1){let z=later(j)};
    mt first {$ok:v io.println("ok");$err:e io.println("\(e.msg)")};
    <0'
cat > p.tk <<TOKE
m=p;
i=io:std.io;
i=t:std.toml;
f=later(k:i64):i64{let r=t.load("a = = \\(k)");<mt r {\$ok:v 0;\$err:e e.msg.len}};
f=plain(x:i64):i64{
${body}
};
f=inclos(x:i64):i64{
  let g=fn(y:i64):i64{
${body}
  };
  <g(x)
};
f=main():i64{let a=plain(1);let b=inclos(1);let c=mt t.load("a = = 1") {\$ok:v "ok";\$err:e e.msg};io.println(c);<0};
f=last():i64{<0};
TOKE
for o in -O0 -O2; do
    if "${TKC}" ${o} --out p.x p.tk > b.log 2>&1; then
        ./p.x > out 2>&1; rc=$?
        l1="$(sed -n 1p out)"; l2="$(sed -n 2p out)"; l3="$(sed -n 3p out)"
        if [ "${rc}" -ne 0 ] || [ -z "${l1}" ]; then bad "${o}: rc=${rc}: $(head -3 out)"
        elif [ "${l1}" = "${l3}" ]; then bad "${o}: the two inputs give one message, so this tests nothing"
        elif [ "${l1}" = "${l2}" ]; then ok "${o}: the closure prints its own error's message"
        else bad "${o}: the closure prints '${l2}', the function '${l1}'"; fi
    else bad "${o}: p.tk did not build"; grep -v '"warning"' b.log | head -2 | cut -c1-250; fi
done
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
