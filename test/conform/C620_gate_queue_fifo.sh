#!/usr/bin/env bash
# C620_gate_queue_fifo.sh — the conformance gate's machine-wide slots are
# handed out in arrival order, and a slot whose owner is gone is released
# (127.247).
#
# THE DEFECT.  scripts/conform_isolated.sh retried a `mkdir` slot lock every
# 2 s with no arrival order: whoever polled first after a release won, and
# with ~10 batches on 2 slots a run waited more than 6 h.  A finished batch's
# orphaned run -- alive, but the agent that launched it gone -- kept its slot
# until killed by hand, because only a DEAD owner pid released a slot.
#
# WHAT IS ASSERTED.  Every case drives the real script in `exec` mode against
# a private TKC_GATE_LOCKDIR with TKC_GATE_SLOTS=1 and a stand-in compiler (a
# shell script answering --version), so it neither waits for nor disturbs
# the machine's real gate slots.
#   1. FIFO: a holder H, then six waiters, each started once the one before
#      has its ticket stamped.  When H lets
#      go, they run in arrival order, and waiter i announces
#      "queue position i of N" on arrival (N >= i: under load a later
#      waiter may already have queued before waiter i first prints).
#   2. A holder killed with SIGKILL: the waiter gets the slot.
#   3. A holder ORPHANED (its launching shell is killed, the run continues):
#      the waiter gets the slot and says it released it.  The orphan is not
#      killed by the script (this test kills it afterwards, by exact PID).
#   4. The same orphan started with TKC_GATE_DETACHED=1 keeps its slot: the
#      waiter gives up after TKC_GATE_WAIT_SECS.
#   5. A waiter killed while queued does not block the ones behind it.
#   6. (132.116) What a waiter killed mid-ticket leaves -- a staging
#      directory whose pid is dead, and a ticket whose directory is gone --
#      blocks nobody: the next waiter takes the free slot (its budget is the
#      hang guard; the old script judged such a ticket live for two
#      minutes), sweeps the dead staging directory, and drops the ticket.
#
# No case sleeps a fixed time to let something happen (132.116): each waits,
# with a bound, on the event it needs -- a stamped ticket, a process exit --
# and every bound is the named hang guard (127.566).
#
# Negative control: C620_SCRIPT=<main's scripts/conform_isolated.sh at
# f605aec9>, measured twice: case 1 red both times (orders "H W4 W6" -- three
# waiters still unserved after 30 s, under the bounds of the time -- and "H W4 W5 W2 W1 W3 W6"; no queue
# position printed), case 3 red both times (the waiter gave up: the orphan's
# live pid kept the slot); cases 2, 4 and 5 green (dead-pid reclaim already
# existed; the old script records no chain and has no queue to block).
#
# Negative control for case 6 and the atomic ticket: C620_SCRIPT=<main's
# scripts/conform_isolated.sh before 132.116>: case 6 red (the waiter gave up
# after its budget, then 15 s, behind the dangling ticket, and both entries were left); cases
# 1-5 green.  New script: 10/10 on five consecutive runs (measured).
#
# Story: 127.247; case 5 de-flaked in 132.114; cases 1-4 event-driven and
# case 6 added in 132.116; bounds are the hang guard since 127.566
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
GATE="${C620_SCRIPT:-${REPO_ROOT}/scripts/conform_isolated.sh}"
PASS=0; FAIL=0
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c620_XXXXXX")"
PIDS=()   # every process this test started, killed by exact PID at exit

cleanup() {
    local p f
    for f in "${WORK}"/*.pid; do
        [ -f "${f}" ] && PIDS+=("$(cat "${f}")")
    done
    for p in "${PIDS[@]+"${PIDS[@]}"}"; do
        [ -n "${p}" ] && kill -9 "${p}" 2>/dev/null
    done
    rm -rf "${WORK}"
}
trap cleanup EXIT

ok()  { PASS=$((PASS+1)); echo "PASS: $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL: $1"; }

# A stand-in compiler: the script copies it and runs --version, nothing else.
cat > "${WORK}/fake_tkc" <<'EOF'
#!/bin/sh
echo "tkc fake-for-C620"
EOF
chmod +x "${WORK}/fake_tkc"

unset TKC_GATE_SLOT_HELD TKC_GATE_DETACHED
export TKC="${WORK}/fake_tkc" TKC_GATE_SLOTS=1 TKC_GATE_POLL_SECS=0.2

# 127.566: every bound is the hang guard, never a load limit.  GUARD
# (TK_CONFORM_RUN_SECS, default 120) bounds a wait for an event; a waiter the
# case expects to be SERVED gets GATE_WAIT = GUARD as its own budget, and the
# test waits twice that for its exit, so the waiter's verdict is the one seen.
# The bounds were 4-180 s (10 s for "the holder took the slot", 8 and 15 s
# budgets for cases 3 and 6), which a loaded host could spend on an ordinary
# hand-off.  Case 4's 4 s budget stays: that waiter must GIVE UP, and does
# so after its budget however loaded the host -- the detached holder never
# lets go.
GUARD="${TK_RUN_SECS}"; GATE_WAIT="${TK_RUN_SECS}"; EXIT_WAIT=$((2 * TK_RUN_SECS))
# until_true SECS CMD... -> 0 once CMD succeeds; 142 after SECS seconds, with
# a TIMEOUT line naming the hang guard on stderr.
until_true() {
    local secs="$1" end=$((SECONDS + $1)); shift
    until "$@"; do
        if [ "${SECONDS}" -ge "${end}" ]; then
            echo "TIMEOUT: still not true after ${secs} s (TK_CONFORM_RUN_SECS hang guard; rc 142: a hang, not load): $*" >&2
            return 142
        fi
        sleep 0.1
    done
}
has_line() { grep -qx "$2" "$1" 2>/dev/null; }
# The slot is taken once its chain is recorded (pid is written first, and a
# launcher killed before the chain lands would be recorded as never there).
slot_taken() { [ -s "$1/slot.1/chain" ]; }
# The holder is settled once it has the slot AND has dropped its own ticket:
# between the two its ticket is still in the queue, and a case counting
# waiters' tickets would count it (132.116).
settled() { slot_taken "$1" && ntickets_is "$1" 0; }
tickets() { ls "$1/queue.slot" 2>/dev/null | grep -c '^[0-9]'; }
ntickets_is() { [ "$(tickets "$1")" -eq "$2" ]; }
stamped_is() {   # stamped_is LOCKDIR N: N tickets, each with pid and chain
    local n=0 t
    for t in "$1"/queue.slot/*; do
        case "${t##*/}" in [0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9][0-9]) ;; *) continue ;; esac
        [ -s "${t}/pid" ] && [ -s "${t}/chain" ] && n=$((n + 1))
    done
    [ "${n}" -eq "$2" ]
}

# hold LOCKDIR TAG -> a run that holds the slot until $WORK/release.TAG exists.
# Writes its command's pid to $WORK/TAG.pid; the script's pid goes to
# HOLD_PID.  Called directly, never as $(hold ...): a holder launched from a
# command-substitution subshell loses that parent at once and so is, by the
# rule under test, orphaned.
hold() {
    local ld="$1" tag="$2"
    TKC_GATE_LOCKDIR="${ld}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- \
        sh -c 'echo $$ > "$1/$2.pid"; echo "$2" >> "$1/order"; while [ ! -f "$1/release.$2" ]; do sleep 0.1; done' \
        _ "${WORK}" "${tag}" > "${WORK}/${tag}.out" 2>&1 &
    HOLD_PID=$!; PIDS+=("${HOLD_PID}")
}

# ── 1. FIFO ────────────────────────────────────────────────────────────────
L1="${WORK}/locks1"
hold "${L1}" H
if until_true "${GUARD}" has_line "${WORK}/order" H && until_true "${GUARD}" settled "${L1}"; then
    W1PIDS=()
    for i in 1 2 3 4 5 6; do
        TKC_GATE_LOCKDIR="${L1}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- \
            sh -c 'echo "$2" >> "$1/order"' _ "${WORK}" "W${i}" > "${WORK}/W${i}.out" 2>&1 &
        PIDS+=("$!"); W1PIDS+=("$!")
        # Arrival order is ticket order: the next waiter starts only once
        # this one's ticket is stamped (132.116: was a fixed 0.4 s sleep).
        until_true "${GUARD}" stamped_is "${L1}" "${i}" || true
    done
    touch "${WORK}/release.H"
    # Every waiter has finished (was: W6's line, then a fixed 0.5 s sleep).
    for p in "${W1PIDS[@]}"; do until_true "${EXIT_WAIT}" sh -c "! kill -0 ${p} 2>/dev/null" || true; done
    got="$(tr '\n' ' ' < "${WORK}/order")"
    if [ "${got}" = "H W1 W2 W3 W4 W5 W6 " ]; then ok "case 1: six waiters served in arrival order"
    else bad "case 1: order was '${got}', expected 'H W1 W2 W3 W4 W5 W6 '"
         for i in 1 2 3 4 5 6; do sed "s/^/    W${i}: /" "${WORK}/W${i}.out"; done; ls -R "${L1}" | sed 's/^/    /'; fi
    posok=1
    for i in 1 2 3 4 5 6; do
        grep -q "queue position ${i} of " "${WORK}/W${i}.out" || { posok=0; echo "    W${i}: $(grep -m1 'waiting' "${WORK}/W${i}.out")"; }
    done
    if [ "${posok}" -eq 1 ]; then ok "case 1: each waiter announced its queue position on arrival"
    else bad "case 1: a waiter did not announce 'queue position i of N'"; fi
    if grep -q releasing "${WORK}"/W?.out; then bad "case 1: a live holder's slot was released"; grep releasing "${WORK}"/W?.out | sed "s/^/    /"
    else ok "case 1: no live holder's slot was released"; fi
else
    bad "case 1: the holder never took the slot"; cat "${WORK}/H.out"
fi

# ── 2. a killed holder ────────────────────────────────────────────────────
L2="${WORK}/locks2"
hold "${L2}" K; h2="${HOLD_PID}"
if until_true "${GUARD}" settled "${L2}"; then
    TKC_GATE_LOCKDIR="${L2}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- true > "${WORK}/W2.out" 2>&1 &
    w=$!; PIDS+=("${w}")
    until_true "${GUARD}" stamped_is "${L2}" 1 || true   # queued (was: sleep 0.5)
    kill -9 "${h2}" 2>/dev/null
    if until_true "${EXIT_WAIT}" sh -c "! kill -0 ${w} 2>/dev/null" && wait "${w}"; then ok "case 2: a SIGKILLed holder's slot went to the waiter"
    else bad "case 2: the waiter did not get the slot"; sed 's/^/    /' "${WORK}/W2.out"; fi
else bad "case 2: the holder never took the slot"; fi

# ── 3/4. an orphaned holder ───────────────────────────────────────────────
# orphan LOCKDIR TAG -> starts a holder through a launcher shell, then kills
# the launcher.  The holder (the gate script, now reparented) keeps running.
orphan() {
    local ld="$1" tag="$2" launcher
    bash -c 'TKC_GATE_LOCKDIR="$1" TKC_GATE_WAIT_SECS="$5" bash "$2" exec -- \
                 sh -c "echo \$\$ > \"$3/$4.pid\"; while :; do sleep 0.2; done" > "$3/$4.out" 2>&1 &
             echo $! > "$3/$4.script.pid"; wait' _ "${ld}" "${GATE}" "${WORK}" "${tag}" "${GATE_WAIT}" &
    launcher=$!; PIDS+=("${launcher}")
    until_true "${GUARD}" slot_taken "${ld}" || return 1
    kill -9 "${launcher}" 2>/dev/null; wait "${launcher}" 2>/dev/null
    PIDS+=("$(cat "${WORK}/${tag}.script.pid")")
    kill -0 "$(cat "${WORK}/${tag}.script.pid")" 2>/dev/null   # still running
}

L3="${WORK}/locks3"
if orphan "${L3}" O; then
    TKC_GATE_LOCKDIR="${L3}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- true > "${WORK}/W3.out" 2>&1
    rc=$?
    if [ "${rc}" -eq 0 ] && grep -q "releasing slot.1" "${WORK}/W3.out"; then
        ok "case 3: an orphaned holder's slot was released to the waiter"
    else bad "case 3: waiter rc=${rc}"; sed 's/^/    /' "${WORK}/W3.out"; fi
    kill -0 "$(cat "${WORK}/O.script.pid")" 2>/dev/null && ok "case 3: the orphan itself was not killed" \
        || bad "case 3: the gate script killed the orphan"
else bad "case 3: could not set up the orphan"; fi

L4="${WORK}/locks4"
if TKC_GATE_DETACHED=1 orphan "${L4}" D; then
    TKC_GATE_LOCKDIR="${L4}" TKC_GATE_WAIT_SECS=4 bash "${GATE}" exec -- true > "${WORK}/W4.out" 2>&1
    rc=$?
    if [ "${rc}" -ne 0 ] && grep -q "gave up waiting" "${WORK}/W4.out"; then
        ok "case 4: a TKC_GATE_DETACHED=1 run keeps its slot after its launcher exits"
    else bad "case 4: waiter rc=${rc}"; sed 's/^/    /' "${WORK}/W4.out"; fi
else bad "case 4: could not set up the detached run"; fi

# ── 5. a waiter killed while queued ───────────────────────────────────────
# 132.114: every step waits on the event it needs, with bounds far above any
# load seen, and the waiter's own budget is shorter than none of them:
#   - Wk is killed only once its ticket is STAMPED (pid and chain written).
#     Counting ticket directories, as this case did, could see Wk's ticket
#     between its mkdir and its pid write -- an unstamped ticket was judged
#     live for two minutes, so killing Wk there blocked W5 far past any
#     bound.  (Since 132.116 a ticket only appears stamped; the wait stays,
#     so the case also holds against an older script);
#   - the case used to fail outright when Wk or W5 had not queued within 5 s
#     (`|| true` then went on with the wrong queue); now it waits up to the
#     hang guard (GUARD);
#   - W5 had TKC_GATE_WAIT_SECS=20 and the test waited 20 s for it: under
#     load ~40, W5's start, its ticket, the kill and the hand-off (each poll
#     runs `ps -A` and awk per ticket) took longer, and W5 gave up -- "the
#     second waiter did not get the slot".  W5 now waits up to GATE_WAIT and
#     the test up to EXIT_WAIT (twice that; 127.566: were 150 s and 180 s),
#     so W5's own verdict is what the test sees.
L5="${WORK}/locks5"
hold "${L5}" Q
if until_true "${GUARD}" settled "${L5}"; then
    TKC_GATE_LOCKDIR="${L5}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- true > "${WORK}/Wk.out" 2>&1 &
    wk=$!; PIDS+=("${wk}")
    if until_true "${GUARD}" stamped_is "${L5}" 1; then
        TKC_GATE_LOCKDIR="${L5}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- true > "${WORK}/W5.out" 2>&1 &
        w5=$!; PIDS+=("${w5}")
        if until_true "${GUARD}" stamped_is "${L5}" 2; then
            kill -9 "${wk}" 2>/dev/null; wait "${wk}" 2>/dev/null
            touch "${WORK}/release.Q"
            if until_true "${EXIT_WAIT}" sh -c "! kill -0 ${w5} 2>/dev/null" && wait "${w5}"; then ok "case 5: a dead waiter's ticket did not block the queue"
            else bad "case 5: the second waiter did not get the slot"; sed 's/^/    /' "${WORK}/W5.out"; ls -R "${L5}" | sed 's/^/    /'; fi
        else bad "case 5: the second waiter never queued (hang guard)"; sed 's/^/    W5: /' "${WORK}/W5.out"; sed 's/^/    Wk: /' "${WORK}/Wk.out"; ls -la "${L5}/queue.slot" | sed 's/^/    /'; fi
    else bad "case 5: the first waiter never queued (hang guard)"; sed 's/^/    /' "${WORK}/Wk.out"; fi
else bad "case 5: the holder never took the slot"; fi

# ── 6. what a waiter killed mid-ticket leaves ─────────────────────────────
L6="${WORK}/locks6"
mkdir -p "${L6}/queue.slot"
sh -c 'exit 0' & dead=$!; wait "${dead}"
if kill -0 "${dead}" 2>/dev/null; then bad "case 6: pid ${dead} was reused at once"; else
    mkdir "${L6}/queue.slot/.s.${dead}.1"; echo "${dead}" > "${L6}/queue.slot/.s.${dead}.1/pid"
    ln -s ".s.${dead}.2" "${L6}/queue.slot/0000000001"   # its directory is gone
    TKC_GATE_LOCKDIR="${L6}" TKC_GATE_WAIT_SECS="${GATE_WAIT}" bash "${GATE}" exec -- true > "${WORK}/W6.out" 2>&1
    rc=$?
    if [ "${rc}" -eq 0 ]; then ok "case 6: a dead waiter's half-made ticket did not block the slot"
    else bad "case 6: waiter rc=${rc}"; sed 's/^/    /' "${WORK}/W6.out"; fi
    left="$(ls -A "${L6}/queue.slot" 2>/dev/null | tr '\n' ' ')"
    if [ -z "${left}" ]; then ok "case 6: the dead staging directory and ticket were removed"
    else bad "case 6: left in the queue: ${left}"; fi
fi

echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
