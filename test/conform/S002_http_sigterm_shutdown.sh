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
# pool is gone in well under a tenth of a second.
#
# The verdict (127.583) is what the supervisor reports, not how long it took.
# When the drain deadline passes and it SIGKILLs workers it writes
# "DIAGNOSTIC: kind=drain_timeout killed=N" to stderr, so the case asserts
# that the supervisor exits 0, writes no drain_timeout line, and leaves no
# worker behind.  The regression always writes the line (its workers never
# see the flag, so all of them are killed at the deadline), however fast or
# slow the host.  Until 127.583 the supervisor reported nothing there and the
# verdict was a time: SHUTDOWN_BUDGET_S, 2 s and then 8 s (127.566), a
# separation from the 10 s HTTP_DRAIN_TIMEOUT_SECS.  The elapsed time is still
# printed, for information only.  Every wait is for an event under the
# TK_CONFORM_RUN_SECS hang guard: the port line, the port accepting,
# "DIAGNOSTIC: kind=workers_started n=4" (the fork loop has finished), the
# supervisor's exit.
#
# Negative control: with install_shutdown_handler() on signal() (SA_RESTART)
# the supervisor writes "drain_timeout killed=4" and the first check fails.
#
# Story: 127.69, 127.566, 127.583, 127.591

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
# The ~/tk/toke/tkc symlink is relinked by any concurrent `make`; $TKC lets a
# caller pin a resolved binary for the run (131.39).
TKC="${TKC:-${REPO_ROOT}/tkc}"

PASS=0
FAIL=0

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

# The supervisor says when its fork loop has finished (127.583).
started() { grep -a -q '^DIAGNOSTIC: kind=workers_started n=[0-9][0-9]*$' server.log 2>/dev/null; }
tk_wait_until "${SRV_PID}" started
NSTARTED="$(sed -n 's/^DIAGNOSTIC: kind=workers_started n=\([0-9][0-9]*\)$/\1/p' server.log | head -1)"
NWORKERS=$(tk_children "${SRV_PID}")
if [ "${NSTARTED}" != 4 ] || [ "${NWORKERS}" != 4 ]; then
    echo "  FAIL: expected a pool of 4, the supervisor reported n=${NSTARTED:-none} and has ${NWORKERS} worker(s)"
    sed 's/^/      /' server.log | head -5
    echo "Results: 0 passed, 1 failed"
    exit 1
fi
echo "  workers forked: ${NWORKERS} (workers_started n=${NSTARTED}; supervisor ${SRV_PID}, port ${PORT})"

# The workers are idle with nothing in flight (the port answered above, so
# at least one is in its accept loop) -- the state the regression could not
# interrupt.  No settle: until 127.591 a SIGTERM that reached a worker before
# it was blocked in accept() was lost, and the case slept 0.5 s here to avoid
# that window.  serve_accept_loop() now tests the flag before every wait and
# the handler wakes the wait, so a SIGTERM at any point is honoured; C2400
# sends one the moment workers_started is read.

T0=$(python3 -c 'import time;print(time.time())')
kill -TERM "${SRV_PID}"
tk_wait_exit "${SRV_PID}"   # an exit, under the hang guard
RC="${TK_WAIT_RC}"
T1=$(python3 -c 'import time;print(time.time())')
ELAPSED=$(python3 -c "print('%.2f' % (${T1} - ${T0}))")
DRAIN="$(grep -a '^DIAGNOSTIC: kind=drain_timeout' server.log | head -1)"

if [ "${RC}" = 142 ]; then
    echo "  FAIL: supervisor still alive ${ELAPSED}s after SIGTERM (hang guard)"
    FAIL=$((FAIL + 1))
elif [ -n "${DRAIN}" ]; then
    echo "  FAIL: the supervisor waited out the drain and killed its workers: ${DRAIN}"
    echo "        workers blocked in accept() are not seeing the shutdown flag --"
    echo "        the handler is back on signal()/SA_RESTART (story 127.69)"
    FAIL=$((FAIL + 1))
elif [ "${RC}" != 0 ]; then
    echo "  FAIL: supervisor exited with status $(tk_rc "${RC}") after SIGTERM, want 0"
    sed 's/^/      /' server.log | head -5
    FAIL=$((FAIL + 1))
else
    echo "  PASS: pool drained on SIGTERM: exit 0, no drain_timeout line (${ELAPSED}s, for information)"
    PASS=$((PASS + 1))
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
