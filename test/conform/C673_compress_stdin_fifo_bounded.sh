#!/usr/bin/env bash
# C673_compress_stdin_fifo_bounded.sh -- tkc --compress / --decompress read
# standard input through tk_read_stream, so a FIFO or pipe on stdin cannot hang
# them (story 127.263).
#
# THE DEFECT.  127.254 measured that on Darwin under load the kernel sometimes
# loses the wakeup for a FIFO writer's close, leaving a reader asleep in a
# blocking read(2) at a recorded end-of-file -- for good.  tk_read_stream
# (src/readall.h) now reads a FIFO/pipe non-blockingly with a bounded
# select(), but the driver's --compress/--decompress modes read stdin with
# their own blocking fgetc(stdin) loop and stayed exposed.
#
# THE FIX.  main.c reads stdin for those modes with tk_read_stream.
#
# WHAT IS ASSERTED (every tkc run bounded; a hang is a FAIL, never a stall)
#   1. --compress and --decompress fed from a FIFO give the exit code, the
#      output and the diagnostic they give for a regular file on stdin: for
#      records, and for prose, which is refused (131.168);
#   2. an empty FIFO (the writer opens and closes at once) is read as empty,
#      which is no JSON array: refused with E9039, not waited on;
#   3. STRESS, the 127.254 shape: 80 FIFO-fed --compress runs, four at a time,
#      each writer closing the moment it has written -- every run finishes,
#      bounded, with the expected output.
# Case 3 is probabilistic: main's fgetc loop hangs there only on a loaded
# machine (C210's note on 127.254 has the measured rate).  Cases 1-2 pin the
# output so the read path cannot change what the modes produce.
#
# Story: 127.263, 127.566, 131.168
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c673_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C673: --compress/--decompress read a FIFO on stdin, bounded (127.263)"
echo "---------------------------------------------------------------------"

# run_bounded OUT IN CMD...: CMD < IN > OUT under the hang guard (tk_run,
# TK_CONFORM_RUN_SECS; 127.566: was a 30 s counter loop that a loaded host
# could reach).  CMD's status, or 142 when the guard killed it.
# In a subshell, so that the shell that opens the FIFO is not the writer's
# parent: SIGCHLD from a writer that is already done interrupts that open(2),
# and bash reports "Interrupted system call" instead of trying again (131.168).
run_bounded() ( out="$1" in="$2"; shift 2; tk_run "$@" < "${in}" > "${out}" 2> "${out}.err" )
# The writer blocks in open(2) until tkc's stdin redirection opens the FIFO.
# If tkc never gets that far it is killed, never waited on unbounded.
reap() {
    local w="$1" t=0
    while kill -0 "${w}" 2>/dev/null && [ "${t}" -lt 20 ]; do sleep 0.1; t=$((t + 1)); done
    kill "${w}" 2>/dev/null; wait "${w}" 2>/dev/null
}

printf '[{"id":1,"name":"alpha"},{"id":2,"name":"beta"}]\n' > in.json
printf 'the quick brown fox jumps over the lazy dog\nand again\n' > in.txt
"${TKC}" --compress < in.json > form.txt 2>/dev/null
[ -s form.txt ] || fail "0 --compress in.json: no output"

# ── 1: FIFO input == regular-file input ───────────────────────────────────
for c in "--compress|in.json|0" "--decompress|form.txt|0" \
         "--compress|in.txt|1" "--decompress|in.txt|1"; do
    IFS='|' read -r mode src want_rc <<< "${c}"
    "${TKC}" "${mode}" < "${src}" > want 2> want.err
    rm -f s.fifo; mkfifo s.fifo
    (cat "${src}" > s.fifo) & w=$!
    rc=0; run_bounded got s.fifo "${TKC}" "${mode}" || rc=$?
    reap "${w}"
    if [ "${rc}" -eq "${want_rc}" ] && cmp -s want got && cmp -s want.err got.err; then
        pass "1 ${mode} ${src} from a FIFO: exit ${rc} and the same bytes as from a file"
    else
        fail "1 ${mode} ${src} from a FIFO: rc=$(tk_rc "${rc}"), want ${want_rc}; outputs $(cmp -s want got && echo equal || echo differ)"
    fi
done

# ── 2: empty FIFO ─────────────────────────────────────────────────────────
rm -f s.fifo; mkfifo s.fifo
(: > s.fifo) & w=$!
rc=0; run_bounded got s.fifo "${TKC}" --compress || rc=$?
reap "${w}"
if [ "${rc}" -eq 1 ] && [ ! -s got ] && grep -q '"E9039"' got.err; then
    pass "2 empty FIFO: read as empty and refused"
else fail "2 empty FIFO: rc=$(tk_rc "${rc}")"; fi

# ── 3: stress ─────────────────────────────────────────────────────────────
batch() {   # batch DIR N: N sequential FIFO-fed runs; prints the failures
    local d="$1" n="$2" i w bad=0
    mkdir -p "${d}"
    for i in $(seq 1 "${n}"); do
        rm -f "${d}/f"; mkfifo "${d}/f"
        (cat in.json > "${d}/f") & w=$!
        run_bounded "${d}/out" "${d}/f" "${TKC}" --compress \
            && cmp -s form.txt "${d}/out" || bad=$((bad + 1))
        kill "${w}" 2>/dev/null; wait "${w}" 2>/dev/null
    done
    echo "${bad}"
}
for b in 1 2 3 4; do batch "b${b}" 20 > "bad${b}" & done; wait
bad=0; for b in 1 2 3 4; do bad=$((bad + $(cat "bad${b}" 2>/dev/null || echo 20))); done
if [ "${bad}" -eq 0 ]; then
    pass "3 80 FIFO-fed --compress runs under concurrency: all bounded and correct"
else
    fail "3 ${bad} of 80 FIFO-fed --compress runs failed or hung"
fi

echo "---------------------------------------------------------------------"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
