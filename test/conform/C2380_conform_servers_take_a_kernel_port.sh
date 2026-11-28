#!/usr/bin/env bash
# C2380_conform_servers_take_a_kernel_port.sh — a conformance case that
# starts a server lets the kernel choose its port (story 127.584).
#
# THE DEFECT.  C2140 served its router on a fixed port, 48247.  The
# machine-wide conform gate runs two full suites at once, and both reach
# C2140 at about the same time: the later server's bind failed
# ("address already in use"), it exited 7 after printing its registration
# diagnostics, and its curls were answered by the other run's server until
# that run stopped it.  The case then reported "kept req: 200 path=/keep|000"
# and "the server died: ... reason=\"the handler is not a function\"" -- the
# last stderr line was the forged route's expected diagnostic, which read as
# a genuine handler refused at run time.  The runtime was not at fault:
# router.serve is a single-threaded accept loop and the handle registry is
# only touched from it (batch Z301 evidence, docs/progress.md 127.584).
#
# THE FIX.  C2140 serves on port 0 and reads the port from its own
# "DIAGNOSTIC: kind=server_listening port=N" line, as C1270 does; C1887,
# the last script on a fixed port (48215), does the same (127.589).
#
# THIS CASE.
#   1. no test/conform script assigns a fixed number to a *PORT variable
#      (PORT=48247, PORT="${X_PORT:-48215}"), except the listed scripts
#      whose own story is open (none since 127.589);
#   2. C2140's and C1887's servers serve on port 0 and take the port from
#      tk_listening_port;
#   3. the guard in 1 is live: it flags C2140 as it was before the fix.
#
# Negative control: with C2140 at f2e6ff0a (PORT=48247) checks 1 and 2 fail;
# with C1887 as it was before 127.589 (PORT="${C1887_PORT:-48215}") they
# fail too.
#
# Story: 127.584, 127.589
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
echo "C2380: conformance servers take a kernel-chosen port (127.584, 127.589)"
echo "----------------------------------------------------------------------"

# A *PORT variable given a literal port number, directly or as a default.
FIXED_RE='^[[:space:]]*(local[[:space:]]+)?[A-Z0-9_]*PORT="?(\$\{[A-Z0-9_]+:-)?[0-9]{4,5}([^0-9]|$)'

# Scripts still on a fixed port, each with its open story.  Delete a line
# when its story lands.  Empty since 127.589 (C1887).
ALLOWED=""

fixed_in() { grep -nE "${FIXED_RE}" "$1" 2>/dev/null; }

# 1. no conformance script pins a port
bad=""
for f in "${SCRIPT_DIR}"/*.sh; do
    b="$(basename "${f}")"
    [ "${b}" = "$(basename "${BASH_SOURCE[0]}")" ] && continue
    case " ${ALLOWED} " in *" ${b} "*) continue ;; esac
    hit="$(fixed_in "${f}" | head -1)"
    [ -n "${hit}" ] && bad="${bad} ${b}:${hit%%:*}"
done
[ -z "${bad}" ] && pass "no conformance script assigns a fixed port" \
    || fail "fixed port in:${bad} (serve on port 0 and read tk_listening_port)"

# The allowed list names only scripts that exist and still need it.
for b in ${ALLOWED}; do
    if [ ! -f "${SCRIPT_DIR}/${b}" ]; then
        fail "allowed ${b} does not exist: drop it from ALLOWED"
    elif [ -z "$(fixed_in "${SCRIPT_DIR}/${b}")" ]; then
        fail "allowed ${b} no longer pins a port: drop it from ALLOWED"
    else
        pass "allowed ${b} still pins a port (its story is open)"
    fi
done

# 2. C2140's server takes a kernel port
C="${SCRIPT_DIR}/C2140_std_opaque_handles.sh"
if grep -qF 'router.serve(r;"127.0.0.1";0)' "${C}" \
   && grep -qF 'PORT="$(tk_listening_port srv.err)"' "${C}"; then
    pass "C2140 serves on port 0 and reads the port the server reports"
else
    fail "C2140 does not serve on port 0 / read tk_listening_port"
fi
C="${SCRIPT_DIR}/C1887_cap_scope_fs_bypass.sh"
if grep -qF 'http.serveon("127.0.0.1";0)' "${C}" \
   && grep -qF 'port="$(tk_listening_port "${WORK}/se")"' "${C}"; then
    pass "C1887 serves on port 0 and reads the port the server reports"
else
    fail "C1887 does not serve on port 0 / read tk_listening_port"
fi

# 3. the guard is live: the pre-fix C2140 lines are flagged
T="$(mktemp "${TMPDIR:-/tmp}/tkc_c2380_XXXXXX")"
trap 'rm -f "${T}"' EXIT
printf '%s\n' 'PORT=48247' '  PORT="${C1887_PORT:-48215}"' 'PORT=""' \
    'PORT=$(( 21000 + (RANDOM % 4000) ))' > "${T}"
n="$(fixed_in "${T}" | wc -l | tr -d ' ')"
[ "${n}" = "2" ] && pass "the guard flags PORT=48247 and a literal default, not PORT=\"\" (${n} of 4)" \
    || fail "the guard flagged ${n} of 4 lines (want 2)"

echo "----------------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
