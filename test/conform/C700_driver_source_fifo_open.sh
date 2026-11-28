#!/usr/bin/env bash
# C700_driver_source_fifo_open.sh -- tkc never blocks in open(2) on a source
# that is a FIFO with no writer (story 121.85).
#
# THE DEFECT.  The driver opened sources with fopen(src) and then read them
# with tk_read_stream.  open(2) of a FIFO that no process has open for
# writing blocks until a writer arrives -- forever if none does -- before
# tk_read_stream's bounded non-blocking loop (127.254) runs.  Both the
# single-module path and the multi-module path did this.
#
# THE FIX.  main.c tk_read_source opens O_NONBLOCK and, for a FIFO, waits at
# most 10 s for a writer (deciding with a one-byte non-blocking read), then
# refuses the source with "is a FIFO that no process opened for writing"
# (exit 3, usage).  A writer already blocked in its open, or one that arrives
# within the bound, is read as before.
#
# WHAT IS ASSERTED (each tkc run under the hang guard, TK_CONFORM_RUN_SECS;
# 142 = hung and killed)
#   1. --check on a writerless FIFO: exits 3 (usage) within the bound with the
#      FIFO message;
#   2. multi-module build with a writerless FIFO as one of the sources: same;
#   3. a writer already waiting in its open(2): the source is read and checks
#      clean (exit 0);
#   4. a writer that opens the FIFO only once tkc has it open (an event:
#      its non-blocking open stops failing ENXIO): read, exit 0;
#   5. a writer whose first byte arrives 1 s after it opens: read, exit 0
#      (the one-byte probe keeps no byte back: the source must be whole);
#
# Timing (127.566).  The sleeps left (0.3 s in case 3, 1 s in case 5) only
# order events the cases would like to see first; if load reorders them the
# case still has the same correct answer, so they are not verdicts.  What a
# case cannot be made independent of is tkc's own 10 s writer window (a
# defined result of main.c): a writer the host does not run within 10 s of
# tkc's open is refused by design.
#   6. a regular file: exit 0.
#
# Negative control: TKC=<main's toke> -- cases 1-2 hang (142).
#
# Story: 121.85, 127.566
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c700_XXXXXX")"
WRITERS=""
cleanup() {
    for w in ${WRITERS}; do kill "${w}" 2>/dev/null; wait "${w}" 2>/dev/null; done
    rm -rf "${WORK}"
}
trap cleanup EXIT
cd "${WORK}" || exit 1
echo "C700: tkc does not block in open(2) on a writerless FIFO source (121.85)"
echo "------------------------------------------------------------"

# run_bounded OUT CMD...: stdout+stderr to OUT under the hang guard (tk_run,
# TK_CONFORM_RUN_SECS; 127.566: was a 40 s counter loop that a loaded host
# could reach).  CMD's status, or 142 when the guard killed it.
run_bounded() { local out="$1"; shift; tk_run "$@" > "${out}" 2>&1; }

SRC='m=a;
f=main():i64{<0};'
printf '%s\n' "${SRC}" > good.tk
printf 'm=b;\nf=two():i64{<2};\n' > b.tk

# ── 1: single source, writerless FIFO ─────────────────────────────────────
mkfifo nw.tk
rc=0; run_bounded o1 "${TKC}" --check nw.tk || rc=$?
if [ "${rc}" -eq 3 ] && grep -q "no process opened for writing" o1; then
    pass "1 --check on a writerless FIFO: exit 3, FIFO named"
else
    fail "1 --check on a writerless FIFO: rc=${rc} (142 = hung: killed by the hang guard) '$(head -c 200 o1)'"
fi

# ── 2: multi-module, one writerless FIFO ──────────────────────────────────
rc=0; run_bounded o2 "${TKC}" good.tk nw.tk --out m2 || rc=$?
if [ "${rc}" -eq 3 ] && grep -q "nw.tk' is a FIFO that no process opened for writing" o2; then
    pass "2 multi-module build with a writerless FIFO: exit 3, FIFO named"
else
    fail "2 multi-module build with a writerless FIFO: rc=${rc} (142 = hung: killed by the hang guard) '$(head -c 200 o2)'"
fi

# ── 3: writer already blocked in its open ─────────────────────────────────
rm -f w3.tk; mkfifo w3.tk
(printf '%s\n' "${SRC}" > w3.tk) & WRITERS="${WRITERS} $!"
sleep 0.3   # let it reach open(2) -- not a verdict: a later writer is case 4
rc=0; run_bounded o3 "${TKC}" --check w3.tk || rc=$?
if [ "${rc}" -eq 0 ]; then pass "3 writer waiting in open: read, exit 0"
else fail "3 writer waiting in open: rc=${rc} '$(head -c 200 o3)'"; fi

# ── 4: writer opens only after tkc has opened the FIFO ────────────────────
# 127.566: was "sleep 1, then open" -- a time, which under load could come
# before tkc's open (testing case 3 again) or after its 10 s window.  The
# writer now waits for the EVENT: a non-blocking open for writing succeeds
# only once a reader -- tkc -- has the FIFO open (ENXIO before that).
rm -f w4.tk; mkfifo w4.tk
python3 - w4.tk "${SRC}" "${TK_RUN_SECS}" <<'PYW' & WRITERS="${WRITERS} $!"
import errno, os, sys, time
path, src, end = sys.argv[1], sys.argv[2], time.time() + float(sys.argv[3])
while True:
    try:
        fd = os.open(path, os.O_WRONLY | os.O_NONBLOCK); break
    except OSError as e:
        if e.errno != errno.ENXIO or time.time() > end: sys.exit(1)
        time.sleep(0.02)
os.set_blocking(fd, True)
os.write(fd, (src + "\n").encode()); os.close(fd)
PYW
rc=0; run_bounded o4 "${TKC}" --check w4.tk || rc=$?
if [ "${rc}" -eq 0 ]; then pass "4 writer arriving after tkc opened the FIFO: read, exit 0"
else fail "4 writer arriving after tkc opened the FIFO: rc=${rc} '$(head -c 200 o4)'"; fi

# ── 5: writer open, first byte 1 s later ──────────────────────────────────
rm -f w5.tk; mkfifo w5.tk
(exec 3>w5.tk; sleep 1; printf '%s\n' "${SRC}" >&3; exec 3>&-) & WRITERS="${WRITERS} $!"
rc=0; run_bounded o5 "${TKC}" --check w5.tk || rc=$?
if [ "${rc}" -eq 0 ]; then pass "5 writer open, data 1 s later: read whole, exit 0"
else fail "5 writer open, data 1 s later: rc=${rc} '$(head -c 200 o5)'"; fi

# ── 6: regular file ───────────────────────────────────────────────────────
rc=0; run_bounded o6 "${TKC}" --check good.tk || rc=$?
if [ "${rc}" -eq 0 ]; then pass "6 regular file: exit 0"
else fail "6 regular file: rc=${rc} '$(head -c 200 o6)'"; fi

echo "------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
