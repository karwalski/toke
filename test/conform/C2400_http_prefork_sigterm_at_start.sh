#!/usr/bin/env bash
# C2400_http_prefork_sigterm_at_start.sh — a pre-fork HTTP(S) pool honours a
# SIGTERM sent the moment it reports its workers forked (story 127.591).
#
# THE DEFECT.  worker_loop() and tls_worker_loop() blocked in accept() and
# tested g_shutdown_requested only when accept() came back EINTR.  A SIGTERM
# that reached a worker before it was blocked there -- a worker forked but
# not yet in its loop, with the supervisor's inherited handler or its own --
# set the flag and returned, and accept() then blocked until the next
# connection.  The supervisor waited out HTTP_DRAIN_TIMEOUT_SECS (10 s),
# SIGKILLed the worker and wrote "DIAGNOSTIC: kind=drain_timeout killed=N"
# (127.583).  A server stopped soon after start (a supervisor, a test, a
# rolling restart) took 10 s and killed a worker.  S002 hid it with a
# 'sleep 0.5' after workers_started.  Measured before the fix, SIGTERM as the
# workers_started line was read: 7 of 20 and 79 of 100 pools drain_timeout.
#
# THE FIX.  One accept loop, serve_accept_loop(): a per-process self-pipe the
# shutdown and reopen handlers write to, the flags tested at the top of every
# iteration, and poll() on the listener and the pipe in place of a blocking
# accept() on a non-blocking listener.  No timer: a signal before the test is
# seen by the test, one after it wakes poll().
#
# THE STARTUP HALF.  A SIGTERM sent as "DIAGNOSTIC: kind=server_listening" is
# read lands between the bind and the handler install: it took the default
# action (death by SIGTERM, not exit 0), and once the workers stop at their
# first flag test it hit a supervisor defect -- a worker reaped by the
# supervision loop in the same iteration as the SIGTERM stayed in the drain's
# table, so the drain waited 10 s and SIGKILLed its pid (3 of 3, measured).
# Fixed by holding SIGTERM/SIGINT blocked from before the bind until the
# handlers are in, and by forget_reaped()/drain_reaped() in the drains.
#
# THIS CASE.  For a plain pool (http.serveworkers, 4 workers) and a TLS pool
# (http.servetlsworkers, 3 workers): start the server, read its stderr and
# send SIGTERM in the same read loop that sees "DIAGNOSTIC:
# kind=workers_started" -- no settle, no sleep (8 and 4 rounds).  Then the
# plain pool and a single-process server (workers=1) SIGTERMed as
# server_listening is read (4 rounds each).  Each round
# must exit 0, write no drain_timeout line and leave no worker behind (the
# pipe reads end of file only when every process holding its write end -- the
# supervisor and each worker -- has gone, so the read loop ending is that
# proof; an orphaned worker would keep it open and trip the guard).  Every
# wait is for an event under the TK_CONFORM_RUN_SECS hang guard; the verdict
# is the supervisor's own report.
#
# Negative control (TKC_STDLIB_DIR pointed at a copy of src/stdlib with
# http.c at 1daa27f9, the pre-127.591 accept loops): two full runs failed
# 2 and 3 of the 8 plain rounds, 2 and 0 of the 4 TLS rounds, and (second run)
# 3 of the 4 plain-pool-at-bind rounds, each with "drain_timeout killed=N";
# the single-process rounds passed (its window is too narrow to hit from
# here).  On the first version of the fix (accept loop only, no hold, no
# forget_reaped) the plain pool at bind failed 3 of 3.  The windows are races,
# so one round alone catches a regression only some of the time; the rounds
# make a miss unlikely, and a pass never depends on a race being lost.
#
# Story: 127.591, 127.583

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
ROUNDS_PLAIN="${C2400_ROUNDS_PLAIN:-8}"
ROUNDS_TLS="${C2400_ROUNDS_TLS:-4}"
ROUNDS_BIND="${C2400_ROUNDS_BIND:-4}"

PASS=0
FAIL=0

if [ ! -x "${TKC}" ]; then
    echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"
    exit 1
fi

WORK="$(mktemp -d /tmp/tkc_c2400_XXXXXX)"
cleanup() { rm -rf "${WORK}"; }
trap cleanup EXIT
cd "${WORK}"

echo "C2400: a pre-fork pool SIGTERMed at workers_started exits 0 without a drain_timeout"
echo "--------------------------------------"

cat > plain.tk <<'TOKE'
m=c2400plain;
i=http:std.http;
f=main():i64{
  http.getstatic("/ok"; "ok");
  http.serveworkers(0;4);
  < 0
};
TOKE

cat > single.tk <<'TOKE'
m=c2400single;
i=http:std.http;
f=main():i64{
  http.getstatic("/ok"; "ok");
  http.serveworkers(0;1);
  < 0
};
TOKE

cat > tls.tk <<TOKE
m=c2400tls;
i=http:std.http;
f=main():i64{
  http.getstatic("/ok"; "ok");
  http.servetlsworkers(0;"${WORK}/cert.pem";"${WORK}/key.pem";3);
  < 0
};
TOKE

# rounds.py BIN LABEL TRIGGER ROUNDS RUN_SECS -- the rounds of one server: the
# SIGTERM goes as the first complete stderr line "DIAGNOSTIC: kind=TRIGGER..."
# is read.  Python, not
# a bash `read` loop: bash reads a pipe one byte per read(2), and under load
# that put enough time between the workers_started line and the kill for the
# workers to reach accept() -- with the pre-127.591 loops a bash form passed
# 12/12 rounds where this one failed 4/12.  The kill is sent in the same iteration
# that reads the line.  Each read waits at most RUN_SECS (the
# TK_CONFORM_RUN_SECS hang guard) for the next output or end of file.  End of
# file comes only when every process holding the pipe -- the supervisor and
# each worker -- has gone, so it is also the "no worker left behind" check.
cat > rounds.py <<'PY'
import os, selectors, signal, subprocess, sys
binp, label, trig, rounds, guard = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
trigger = ("DIAGNOSTIC: kind=" + trig).encode()
bad = 0
for rnd in range(1, rounds + 1):
    tag = "%s round %d" % (label, rnd)
    p = subprocess.Popen([binp], stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    fd = p.stderr.fileno()
    sel = selectors.DefaultSelector(); sel.register(fd, selectors.EVENT_READ)
    buf = b""; sent = False; hung = False
    while True:
        if not sel.select(timeout=guard):
            hung = True; break
        chunk = os.read(fd, 65536)
        if not chunk: break
        buf += chunk
        if not sent and any(l.startswith(trigger) for l in buf.split(b"\n")[:-1]):
            p.send_signal(signal.SIGTERM); sent = True
    sel.close()
    lines = buf.decode("utf-8", "replace").splitlines()
    why = None
    if hung:
        why = "no output and no exit for %d s (TK_CONFORM_RUN_SECS hang guard; SIGTERM sent: %s)" % (guard, sent)
        # 121.54: freeze the supervisor first, so it cannot respawn a worker
        p.send_signal(signal.SIGSTOP)
        subprocess.call(["pkill", "-9", "-P", str(p.pid)])
        p.kill()
    try:
        rc = p.wait(timeout=guard)
    except subprocess.TimeoutExpired:
        p.kill(); rc = p.wait(); why = why or "supervisor still alive %d s after its output closed (hang guard)" % guard
    drain = [l for l in lines if l.startswith("DIAGNOSTIC: kind=drain_timeout")]
    if why is None and not sent:
        why = "never wrote '%s' (exit %s)" % (trigger.decode(), rc)
    elif why is None and drain:
        why = "a worker missed the SIGTERM and was killed at the drain deadline: " + drain[0]
    elif why is None and rc != 0:
        why = "supervisor exited with status %s after SIGTERM, want 0" % rc
    if why:
        bad += 1
        print("  FAIL: %s: %s" % (tag, why))
        for l in lines[:5]: print("      " + l)
if bad:
    print("  FAIL: %s: %d of %d rounds failed" % (label, bad, rounds)); sys.exit(1)
print("  PASS: %s: %d/%d SIGTERMed at '%s' exited 0, no drain_timeout, no worker left" % (label, rounds, rounds, trig))
PY

run_rounds() {   # BIN LABEL TRIGGER ROUNDS
    if python3 rounds.py "./$1" "$2" "$3" "$4" "${TK_RUN_SECS}"; then
        PASS=$((PASS + 1))
    else
        FAIL=$((FAIL + 1))
    fi
}

if tk_build "${TKC}" --allow-all --out plain_bin plain.tk >plain_build.log 2>&1; then
    run_rounds plain_bin "plain pool (4 workers)" "workers_started n=4" "${ROUNDS_PLAIN}"
    run_rounds plain_bin "plain pool (4 workers), at bind" "server_listening port=" "${ROUNDS_BIND}"
else
    echo "  FAIL: plain server did not build"
    sed 's/^/      /' plain_build.log | head -5
    FAIL=$((FAIL + 1))
fi

if tk_build "${TKC}" --allow-all --out single_bin single.tk >single_build.log 2>&1; then
    run_rounds single_bin "single process (workers=1), at bind" "server_listening port=" "${ROUNDS_BIND}"
else
    echo "  FAIL: single-process server did not build"
    sed 's/^/      /' single_build.log | head -5
    FAIL=$((FAIL + 1))
fi

if ! command -v openssl >/dev/null 2>&1; then
    echo "  FAIL: no openssl(1) on this host to make a test cert"
    FAIL=$((FAIL + 1))
else
    openssl req -x509 -newkey rsa:2048 -keyout key.pem -out cert.pem -days 2 \
        -nodes -subj "/CN=localhost" >cert.log 2>&1
    if [ ! -s cert.pem ]; then
        echo "  FAIL: openssl could not make a test cert"
        FAIL=$((FAIL + 1))
    elif tk_build "${TKC}" --allow-all --out tls_bin tls.tk >tls_build.log 2>&1; then
        run_rounds tls_bin "TLS pool (3 workers)" "workers_started n=3" "${ROUNDS_TLS}"
    else
        echo "  FAIL: TLS server did not build"
        sed 's/^/      /' tls_build.log | head -5
        FAIL=$((FAIL + 1))
    fi
fi

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
