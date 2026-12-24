#!/usr/bin/env bash
# C2671_sse_field_injection.sh -- no $sseevent value can put a field or an
# event of its own on the stream, and retry is written in full
# (stories 127.684 and 127.685).
#
# THE DEFECTS.  sse.emit copied `id` and `event` to the wire unchecked, so
# id:"1\ndata: forged\n\ndata: second" added a data line and a second event.
# `data` was split at LF only, but the WHATWG event-stream rules also end a
# line at a lone CR, so data "a\revent: forged" forged an event field.  And
# retry (u64) went through a C int: 5000000000 was sent as 705032704, and
# 4294967295 was dropped.
#
# THE RULE NOW.  CR, LF or NUL in id or event is a $sseerr and nothing is
# written; data is split at CR LF, LF and CR; retry is the whole u64.
#
# Cases (the exact bytes on fd 1, one program):
#   1 id with LF, id with CR, event with LF, event with CR -> the $err arm,
#     its message, no bytes on the stream
#   2 data with a lone CR, CR LF, LF CR, a trailing CR     -> data lines only
#   3 sse.emitdata shares the split
#   4 a refused event does not stop the next one
#   5 retry 5000000000, 2147483648, 4294967295 and 2^64-1  -> in full
#
# Negative control: C2671_STDLIB=<a tree at a48914e2>/src/stdlib -> 1, 2, 3
# and 5 fail (12 failures); 4 passes.
#
# Story: 127.684, 127.685
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${C2671_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2671_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT

# Each case prints <n>, then what sse.emit wrote, then [its arm].
cat > "${WORK}/s.tk" <<'EOT'
m=main;i=sse:std.sse;i=io:std.io;
f=ev(n:$str;id:$str;name:$str;data:$str;retry:u64):i64{
  io.print("<\(n)>");
  let a=mt sse.emit($ssectx{id:1;open:true};$sseevent{id:id;event:name;data:data;retry:retry}) {$ok:v "ok";$err:e e.msg};
  io.print("[\(a)]");
  <0
};
f=main():i64{
  ev("1a";"1\ndata: forged\n\ndata: second";"x";"d";0);
  ev("1b";"1\rdata: forged";"x";"d";0);
  ev("1c";"1";"x\nid: 9";"d";0);
  ev("1d";"1";"x\rid: 9";"d";0);
  ev("2a";"";"";"a\revent: forged";0);
  ev("2b";"";"";"a\r\nb\n\rc";0);
  ev("2c";"";"";"a\r";0);
  io.print("<3>");
  let r=mt sse.emitdata($ssectx{id:1;open:true};"p\rid: 5\r\nq") {$ok:v "ok";$err:e e.msg};
  io.print("[\(r)]");
  ev("4";"7";"tick";"after";0);
  ev("5a";"";"";"d";5000000000);
  ev("5b";"";"";"d";2147483648);
  ev("5c";"";"";"d";4294967295);
  ev("5d";"";"";"d";(0-1) as u64);
  io.print("<end>");
  <0
};
EOT
if ! "${TKC}" --allow-all "${WORK}/s.tk" --out "${WORK}/s" > "${WORK}/s.log" 2>&1; then
    echo "BUILD-FAILED"; head -c 600 "${WORK}/s.log"; echo; echo "C2671: 0 passed, 13 failed"; exit 1
fi
"${WORK}/s" > "${WORK}/out" 2> "${WORK}/err"
# LF shown as '|', CR as '^'.
OUT="$(tr '\n\r' '|^' < "${WORK}/out")"
case_() { printf '%s' "${OUT}" | sed -e "s/.*<$1>//" -e 's/<.*//'; }
ID="[sse.emit: id contains a line break or NUL]"
EV="[sse.emit: event contains a line break or NUL]"
expect "1a id with LF: refused, nothing written"    "$(case_ 1a)" "${ID}"
expect "1b id with CR: refused, nothing written"    "$(case_ 1b)" "${ID}"
expect "1c event with LF: refused, nothing written" "$(case_ 1c)" "${EV}"
expect "1d event with CR: refused, nothing written" "$(case_ 1d)" "${EV}"
expect "2a data with a lone CR: a second data line" "$(case_ 2a)" "data: a|data: event: forged||[ok]"
expect "2b data with CR LF, LF, CR"                 "$(case_ 2b)" "data: a|data: b|data: |data: c||[ok]"
expect "2c data ending in CR"                       "$(case_ 2c)" "data: a|data: ||[ok]"
expect "3 emitdata: the same split"                 "$(case_ 3)"  "data: p|data: id: 5|data: q||[ok]"
expect "4 the stream goes on after a refusal"       "$(case_ 4)"  "event: tick|data: after|id: 7||[ok]"
expect "5a retry 5000000000"                        "$(case_ 5a)" "data: d|retry: 5000000000||[ok]"
expect "5b retry 2147483648"                        "$(case_ 5b)" "data: d|retry: 2147483648||[ok]"
expect "5c retry 4294967295"                        "$(case_ 5c)" "data: d|retry: 4294967295||[ok]"
expect "5d retry 2^64-1"                            "$(case_ 5d)" "data: d|retry: 18446744073709551615||[ok]"
echo "C2671: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
