#!/usr/bin/env bash
# C2807_exit_writes_what_was_printed.sh -- os.exit and process.exit write out what the
# program printed (owner decision 2026-12-30).
#
# THE DEFECT.  `io.println("a");os.exit(5)` printed nothing when stdout was a
# pipe or a file: the text was still in stdout's buffer when _exit(2) ran.
#
# A worker that http.serveworkers forks has a copy of that buffer, so what the
# parent printed is written out before the fork: once, not once a worker.
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.781
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2807"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
# exits WHAT OUTPUT STATUS IMPORT BODY -- to a file, then through a pipe
exits() {
    local rc got
    printf 'm=p;i=io:std.io;i=x:%s;f=main():i64{%s};\n' "$4" "$5" > p.tk
    if ! "${TKC}" p.tk --out p.bin > p.log 2>&1; then bad "$1: build: $(head -c 300 p.log)"; return; fi
    ./p.bin > p.out 2> p.err; rc=$?; got="$(tr '\n' '|' < p.out)"
    if [ "${got}/${rc}" = "$2/$3" ]; then ok "$1, to a file"; else bad "$1, to a file: want '$2/$3', got '${got}/${rc}'"; fi
    got="$(./p.bin 2> p.err | tr '\n' '|'; echo "${PIPESTATUS[0]}")"
    if [ "${got}" = "$2$3" ]; then ok "$1, to a pipe"; else bad "$1, to a pipe: want '$2$3', got '${got}'"; fi
}
exits "os.exit"               'a|'  5 std.os      'io.println("a");x.exit(5)'
exits "process.exit"          'a|'  5 std.process 'io.println("a");x.exit(5)'
exits "with no line end"      'ab'  0 std.os      'io.print("a");io.print("b");x.exit(0)'
exits "nothing printed"       ''    7 std.os      'x.exit(7)'

port="$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')"
cat > w.tk <<TOKE
m=w;
i=io:std.io;i=os:std.os;i=http:std.http;
f=bye(r:\$req):\$res{os.exit(0);<http.res.ok("x")};
f=main():i64{io.println("started");http.get("/";&bye);http.serveworkers(${port};2);<0};
TOKE
if "${TKC}" w.tk --out w.bin > w.log 2>&1; then
    ./w.bin > w.out 2> w.err & srv=$!
    for _ in $(seq 1 50); do
        python3 - "${port}" <<'PY' && break
import socket, sys
try:
    s = socket.create_connection(("127.0.0.1", int(sys.argv[1])), 1)
    s.sendall(b"GET / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"); s.recv(100)
except OSError:
    sys.exit(1)
PY
        sleep 0.1
    done
    sleep 0.5
    kill "${srv}" 2> /dev/null; wait "${srv}" 2> /dev/null
    n="$(grep -c started w.out)"
    if [ "${n}" = 1 ]; then ok "a worker that exits does not print the parent's text again"; else bad "started printed ${n} times"; fi
else bad "server: $(head -c 400 w.log)"; fi
echo "C2807: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
