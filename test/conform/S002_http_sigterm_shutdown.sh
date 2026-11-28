#!/usr/bin/env bash
# S002_http_sigterm_shutdown.sh — a pre-fork HTTP worker pool must honour
# SIGTERM immediately, not after the drain timeout (story 127.69).
#
# http_serve_workers() installed its shutdown handler with signal(), which on
# macOS/BSD (and glibc) implies SA_RESTART.  A worker parked in accept() was
# therefore resumed by the kernel instead of getting EINTR, so it never
# reached its `if (g_shutdown_requested) break;` check and only noticed the
# SIGTERM when the next connection happened to arrive.  The supervisor then
# waited the full HTTP_DRAIN_TIMEOUT_SECS (10 s) and SIGKILLed its own idle
# workers.  Measured on this tree before the fix: 9.36 / 9.45 / 10.02 s.
#
# With sigaction() and sa_flags = 0 the accept() returns EINTR at once and the
# pool is gone in well under a tenth of a second.  This test asserts the
# supervisor is reaped inside SHUTDOWN_BUDGET_S — under the drain timeout, so
# it cannot pass by accident if the regression returns.
#
# Timing (127.566).  "At once" here IS a time, and the supervisor reports
# nothing that tells a clean drain from a drain-timeout SIGKILL, so the
# verdict keeps one bound: SHUTDOWN_BUDGET_S, a SEPARATION from the 10 s
# HTTP_DRAIN_TIMEOUT_SECS (the regression measured 9.36-10.02 s; time()'s
# whole seconds put its floor at 9 s), not a scheduling margin.  It was 2 s,
# which a loaded host could spend on an ordinary shutdown; it is now 8 s.  A
# drain-timeout diagnostic from the supervisor would make this an event
# (filed as a follow-up with 127.566).  Every other wait is for an event
# under the TK_CONFORM_RUN_SECS hang guard: the port line, the port
# accepting, two workers forked, the supervisor's exit.
#
# Story: 127.69, 127.566

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
# The ~/tk/toke/tkc symlink is relinked by any concurrent `make`; $TKC lets a
# caller pin a resolved binary for the run (131.39).
TKC="${TKC:-${REPO_ROOT}/tkc}"

PASS=0
FAIL=0

# Budget in seconds.  HTTP_DRAIN_TIMEOUT_SECS is 10; the fixed path measures
# 0.08-0.23 s, the regression at least 9 s.  8 s separates the two with room
# for a loaded machine (see "Timing" above).
SHUTDOWN_BUDGET_S=8.0

if [ ! -x "${TKC}" ]; then
    echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"
    exit 1
fi

WORK="$(mktemp -d /tmp/tkc_sigterm_XXXXXX)"
# 121.54: freeze the supervisor before killing its workers (C391 de559637):
# a running supervisor respawns a killed worker, and that orphan listens on.
cleanup() {
    if [ -n "${SRV_PID:-}" ]; then
        kill -STOP "${SRV_PID}" 2>/dev/null
        pkill -9 -P "${SRV_PID}" 2>/dev/null
        kill -9 "${SRV_PID}" 2>/dev/null
    fi
    rm -rf "${WORK}"
}
trap cleanup EXIT
cd "${WORK}"

echo "S002: http.serveworkers honours SIGTERM without waiting out the drain timeout"
echo "--------------------------------------"

# 135.24: the server binds port 0 and prints the port it got (read back
# below), so there is no probe-then-bind window for another process.
PORT=""

cat > srv.tk <<TOKE
m=sigtermsrv;
i=http:std.http;

f=main():i64{
  http.getstatic("/ok"; "ok");
  http.serveworkers(0;4);
  < 0
};
TOKE

if ! "${TKC}" --allow-all --out srv_bin srv.tk >compile.log 2>&1; then
    echo "  FAIL: server did not compile"
    sed 's/^/      /' compile.log
    echo "Results: 0 passed, 1 failed"
    exit 1
fi

./srv_bin >server.log 2>&1 &
SRV_PID=$!
tk_wait_until "${SRV_PID}" tk_listening server.log && PORT="$(tk_listening_port server.log)"
if [ -z "${PORT}" ]; then
    echo "  FAIL: the server never reported the port it bound"
    sed 's/^/      /' server.log | head -5
    echo "Results: 0 passed, 1 failed"
    exit 1
fi

# Wait for the pool to come up and for the workers to settle into accept().
UP=0
tk_wait_until "${SRV_PID}" tk_port_open "${PORT}" && UP=1
if [ "${UP}" -ne 1 ]; then
    echo "  FAIL: server never accepted a connection on port ${PORT}"
    sed 's/^/      /' server.log
    echo "Results: 0 passed, 1 failed"
    exit 1
fi

tk_wait_until "${SRV_PID}" tk_has_children "${SRV_PID}" 2
NWORKERS=$(tk_children "${SRV_PID}")
if [ "${NWORKERS}" -lt 2 ]; then
    echo "  FAIL: expected a pre-fork pool, saw ${NWORKERS} worker(s)"
    echo "Results: 0 passed, 1 failed"
    exit 1
fi
echo "  workers forked: ${NWORKERS} (supervisor ${SRV_PID}, port ${PORT})"

# Every worker is now blocked in accept() with nothing in flight — exactly the
# state the regression could not interrupt.
sleep 0.5

T0=$(python3 -c 'import time;print(time.time())')
kill -TERM "${SRV_PID}"
tk_wait_exit "${SRV_PID}"   # an exit, under the hang guard; the budget is below
T1=$(python3 -c 'import time;print(time.time())')
ELAPSED=$(python3 -c "print('%.2f' % (${T1} - ${T0}))")

if kill -0 "${SRV_PID}" 2>/dev/null; then
    echo "  FAIL: supervisor still alive ${ELAPSED}s after SIGTERM"
    FAIL=$((FAIL + 1))
elif python3 -c "import sys; sys.exit(0 if ${ELAPSED} < ${SHUTDOWN_BUDGET_S} else 1)"; then
    echo "  PASS: pool exited ${ELAPSED}s after SIGTERM (budget ${SHUTDOWN_BUDGET_S}s)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: pool took ${ELAPSED}s to honour SIGTERM (budget ${SHUTDOWN_BUDGET_S}s)"
    echo "        workers blocked in accept() are not seeing the shutdown flag —"
    echo "        the handler is back on signal()/SA_RESTART (story 127.69)"
    FAIL=$((FAIL + 1))
fi

STRAGGLERS=$(pgrep -P "${SRV_PID}" 2>/dev/null | wc -l | tr -d ' ')
if [ "${STRAGGLERS}" -eq 0 ]; then
    echo "  PASS: no worker left behind"
    PASS=$((PASS + 1))
else
    echo "  FAIL: ${STRAGGLERS} worker(s) outlived the supervisor"
    FAIL=$((FAIL + 1))
fi

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
