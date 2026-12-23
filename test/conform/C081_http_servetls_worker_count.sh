#!/usr/bin/env bash
# C081_http_servetls_worker_count.sh — an HTTPS server's worker count is the
# caller's to choose (story 127.192).
#
# THE DEFECT.  http.servetls(port; cert; key) takes no worker count.  It
# reaches http_serve_tls(), which sizes the pre-fork pool from the CPU count
# or the TK_HTTP_WORKERS environment variable, so a program could not choose
# it: ooke's `[server].workers` was honoured by plain http.serveworkers and
# silently ignored under TLS.  The C http_serve_tls_workers() always took a
# count; nothing exposed it to toke.
#
# THE FIX IS ADDITIVE.  http.servetlsworkers(port; cert; key; workers), with
# http.servetls unchanged.  workers <= 1 is the single-process path, exactly
# as for http.serveworkers.
#
# WHAT IS ASSERTED.  The number of worker processes under the server is the
# number asked for (3 -> 3 children, 1 -> none), and each configuration
# answers an HTTPS request.  TK_HTTP_WORKERS is set to a DIFFERENT value
# (5) throughout, so a wrapper that fell back to http_serve_tls()'s sizing
# would be seen: it would fork 5.  A count is not load-dependent: a slow
# machine delays the forks, it does not change how many there are.
#
# Counting (127.583).  The supervisor writes
# "DIAGNOSTIC: kind=workers_started n=N" once its initial fork loop has
# finished.  For workers=3 the case waits for that line (an event, under the
# TK_CONFORM_RUN_SECS hang guard), asserts n=3, and only then counts the
# children: 3.  A wrapper that fell back to TK_HTTP_WORKERS=5 reports n=5,
# and its count is read after all five forks, never mid-loop as the 127.566
# reading could be (it waited for WANT children and re-read after a TLS
# round trip, which a fallback read between fork 3 and fork 4 passed).  For
# workers=1 the single-process path forks nothing and writes no such line;
# after GET /hi has been answered there must be no child -- an answered
# request under a pre-fork pool was answered BY a child, which outlives it --
# and no workers_started line.
#
# Negative control: with TK_HTTP_WORKERS=5 honoured (workers forced to 0 in
# the program) workers=3 reports "n=5" and fails.
#
# THE FLAKE (127.220 item 3).  "workers=3: server never came up" was seen
# under load and could not be diagnosed: the server's output went to
# /dev/null and wait_up() kept polling a server that had already exited.
# Not reproduced on 2026-09-27 (6 concurrent runs, 18/18 PASS, with a
# corpus sweep running).  Measured and ruled out: a port taken between
# free_port() and the bind -- by a client's source port or a bound,
# non-listening socket, the server still binds (SO_REUSEADDR); by another
# LISTENER, wait_up() connects to that one, so the failure would not read
# "never came up".  So the case now records the server's output, stops
# waiting when the server exits, and says which of the two happened.
#
# Story: 127.192, 127.220 (item 3), 127.565, 127.566, 127.583

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"

PASS=0
FAIL=0

if [ ! -x "${TKC}" ]; then
    echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"
    exit 1
fi

WORK="$(mktemp -d /tmp/tkc_c081_XXXXXX)"
SRV=""
cleanup() {
    [ -n "${SRV}" ] && pkill -P "${SRV}" 2>/dev/null
    [ -n "${SRV}" ] && kill "${SRV}" 2>/dev/null
    rm -rf "${WORK}"
}
trap cleanup EXIT

echo "C081: http.servetlsworkers forks the worker count it is given"
echo "--------------------------------------"

# 135.24: the server binds port 0 and prints the port it got.  127.565: the
# case waits for that line and then for the port to accept, for as long as
# the server runs (tk_wait_until, TK_CONFORM_RUN_SECS hang guard) -- not for
# 80 polls, which a server that started late under load outran.

# says_hi PORT -- GET /hi over TLS answers "hi" (a tk_wait_until check; each
# try carries its own 30 s limit, so a TLS handshake slow under load is not
# cut short -- 127.566: one try with --max-time 10 answered empty at load 225)
says_hi() { [ "$(curl -sk --max-time 30 "https://127.0.0.1:$1/hi" 2>/dev/null)" = hi ]; }
# workers_started LOG -- the supervisor's "fork loop finished" line (127.583)
workers_started() { grep -a -q '^DIAGNOSTIC: kind=workers_started n=[0-9][0-9]*$' "$1" 2>/dev/null; }

if ! command -v openssl >/dev/null 2>&1; then
    echo "  NOT RUN: no openssl(1) on this host to make a test cert"
    echo "--------------------------------------"
    echo "Results: 0 passed, 1 failed"
    exit 1
fi
openssl req -x509 -newkey rsa:2048 -keyout "${WORK}/key.pem" \
    -out "${WORK}/cert.pem" -days 2 -nodes -subj "/CN=localhost" \
    >"${WORK}/cert.log" 2>&1
if [ ! -s "${WORK}/cert.pem" ]; then
    echo "  FAIL: openssl could not make a test cert"
    FAIL=$((FAIL + 1))
fi

run_case() {   # $1 = workers, $2 = expected children
    local w="$1" want="$2" port
    cat > "${WORK}/s${w}.tk" <<EOF
m=srv;
i=http:std.http;
f=hi(req:i64):i64{<http.resok("hi")};
f=main():i64{
  http.gethandler("/hi";&hi);
  http.servetlsworkers(0;"${WORK}/cert.pem";"${WORK}/key.pem";${w});
  <0
};
EOF
    if ! (cd "${WORK}" && "${TKC}" --allow-all -o "s${w}.bin" "s${w}.tk" >"s${w}.log" 2>&1); then
        echo "  FAIL: workers=${w}: server did not build"
        sed 's/^/      /' "${WORK}/s${w}.log" | head -4
        FAIL=$((FAIL + 1))
        return
    fi
    TK_HTTP_WORKERS=5 "${WORK}/s${w}.bin" >"${WORK}/s${w}.run" 2>&1 &
    SRV=$!
    local up=0 port=""
    tk_wait_until "${SRV}" tk_listening "${WORK}/s${w}.run" || up=$?
    port="$(tk_listening_port "${WORK}/s${w}.run")"
    [ "${up}" = 0 ] && { tk_wait_until "${SRV}" tk_port_open "${port}" || up=$?; }
    if [ "${up}" != 0 ]; then
        if [ "${up}" = 1 ]; then
            echo "  FAIL: workers=${w}: server never came up (it exited with status $(tk_rc "${TK_WAIT_RC}"))"
        else
            echo "  FAIL: workers=${w}: server never came up (still running, not listening on '${port}' after ${TK_RUN_SECS} s: TK_CONFORM_RUN_SECS hang guard)"
        fi
        sed 's/^/      /' "${WORK}/s${w}.run" | head -5
        FAIL=$((FAIL + 1))
    else
        # 127.583: wait for the supervisor to say its fork loop is done (a
        # pre-fork pool), or for a request to be answered (single process),
        # then count.  See "Counting" above.
        local n got="" started="" log="${WORK}/s${w}.run"
        if [ "${want}" -gt 0 ]; then
            tk_wait_until "${SRV}" workers_started "${log}"
        fi
        tk_wait_until "${SRV}" says_hi "${port}" && got=hi
        started="$(sed -n 's/^DIAGNOSTIC: kind=workers_started n=\([0-9][0-9]*\)$/\1/p' "${log}" | head -1)"
        n="$(tk_children "${SRV}")"
        if [ "${want}" -gt 0 ]; then
            if [ "${started}" = "${want}" ] && [ "${n}" = "${want}" ] && [ "${got}" = "hi" ]; then
                echo "  PASS: workers=${w}: the supervisor reports n=${started} and has ${n} worker process(es) (TK_HTTP_WORKERS=5 ignored), answers over TLS"
                PASS=$((PASS + 1))
            else
                echo "  FAIL: workers=${w}: workers_started n=${started:-none}, ${n} worker process(es), expected ${want}; answered [${got}]"
                FAIL=$((FAIL + 1))
            fi
        else
            if [ -z "${started}" ] && [ "${n}" = 0 ] && [ "${got}" = "hi" ]; then
                echo "  PASS: workers=${w}: single process (no child, no workers_started line), answers over TLS"
                PASS=$((PASS + 1))
            else
                echo "  FAIL: workers=${w}: ${n} worker process(es), workers_started n=${started:-none}, expected a single process; answered [${got}]"
                FAIL=$((FAIL + 1))
            fi
        fi
    fi
    pkill -P "${SRV}" 2>/dev/null; kill "${SRV}" 2>/dev/null; wait "${SRV}" 2>/dev/null; SRV=""
}

if [ -s "${WORK}/cert.pem" ]; then
    run_case 3 3
    run_case 1 0
fi

# http.servetls is unchanged: same arity in the interface.
if python3 - "${REPO_ROOT}/stdlib/http.tki" <<'PY'
import json, sys
ex = {e["name"]: e for e in json.load(open(sys.argv[1]))["exports"] if e.get("kind") == "func"}
ok = ex.get("http.servetls", {}).get("params") == ["u64", "str", "str"] \
     and ex.get("http.servetlsworkers", {}).get("params") == ["u64", "str", "str", "u64"]
sys.exit(0 if ok else 1)
PY
then
    echo "  PASS: http.tki keeps servetls(u64;str;str) and adds servetlsworkers(u64;str;str;u64)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: http.tki servetls / servetlsworkers signatures are not as declared"
    FAIL=$((FAIL + 1))
fi

echo "--------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
