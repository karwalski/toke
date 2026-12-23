#!/usr/bin/env bash
# C2633_process_timeout_wait_failed.sh -- a process_timeout whose waitpid
# after the SIGKILL fails leaves a record that answers $io, not $ok 0, to
# every later wait on the handle (story 127.615).
#
# THE DEFECT.  process_timeout (src/stdlib/process.c) kills a child that
# outlives the deadline and waitpid()s it.  When that waitpid failed it called
# mark_reaped(h) (138.48) and returned PROCESS_ERR_IO (127.596), but recorded
# no status: h->exited=1 with exit_code 0 and term_signal 0.  Every later
# process_wait (and process_timeout) on the handle answered from that record:
# $ok 0, a success that never happened.
#
# HOW THE FAILURE IS MADE.  The C harness #includes process.c with waitpid
# wrapped: while g_fail_blocking is set, a blocking waitpid (options 0 -- in
# process_timeout that is only the post-SIGKILL wait; the deadline loop uses
# WNOHANG) reaps the child through the real call, then reports -1/ECHILD.  So
# the failure is deterministic and no zombie is left.
#
# WHAT IS ASSERTED (C harness, ASan+UBSan):
#   1. control: process_timeout(sleep 10, 50 ms) with no fault is SIGNALED,
#      sig SIGKILL (127.596 behaviour kept)
#   2. with the fault: process_timeout answers is_err PROCESS_ERR_IO
#   3. a later process_wait on that handle answers is_err PROCESS_ERR_IO
#      (base: is_err 0, ok 0)
#   4. a later process_timeout on that handle answers PROCESS_ERR_IO (base:
#      ok 0)
#   5. process_is_running on that handle is 0 (the handle is done with)
#   6. the handle's stdin pipe is closed (138.48 kept: stdin_fd == -1)
#
# Negative control: C2633_STDLIB=<dir> builds against another stdlib tree; a
# copy holding the base's process.c and process.h (ebde33c0) fails cases 3
# and 4.
#
# Story: 127.615
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
CC="${CC:-cc}"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2633_STDLIB:-${REPO_ROOT}/src/stdlib}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2633_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
SAN="-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all"
export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0"
CF=(-std=c99 -D_GNU_SOURCE -g -O1 ${SAN} -iquote "${S}" -I"${S}" -I"${REPO_ROOT}/src"
    -DTK_GUARD_SECS="${TK_RUN_SECS}")
# The harness #includes process.c itself (to wrap waitpid), so it is left
# out of the link set.
LINKSET="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --tkc "${TKC}" --stdlib "${S}" --except process.c \
        --cc "${CC}" --objects process -- "${CF[@]}")" \
    || { echo "FAIL: stdlib link set: see stderr above"; exit 1; }
LINK_PROCESS=(); while IFS= read -r l; do LINK_PROCESS+=("$l"); done <<< "${LINKSET}"

echo "C2633: process_timeout's failed post-kill wait is not a success (127.615)"
echo "------------------------------------------------------------------------"

{
cat <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
static int g_fail_blocking = 0;
static pid_t t_waitpid(pid_t pid, int *st, int opt) {
    if (g_fail_blocking && opt == 0) {
        int s = 0; pid_t w;
        do { w = waitpid(pid, &s, 0); } while (w == -1 && errno == EINTR);
        errno = ECHILD;
        return -1;
    }
    return waitpid(pid, st, opt);
}
#define waitpid t_waitpid
C
echo "#include \"${S}/process.c\""
cat <<'C'
#undef waitpid
#define CHECK(c, m) do { printf("%s %s\n", (c) ? "OK" : "BAD", m); fflush(stdout); } while (0)
int main(void) {
    alarm(TK_GUARD_SECS);
    const char *cmd[] = { "sleep", "10", NULL };

    SpawnResult sr = process_spawn(cmd);
    CHECK(!sr.is_err, "spawn(sleep 10) for the control");
    if (sr.is_err) return 1;
    WaitResult t = process_timeout(sr.ok, 50);
    CHECK(t.is_err && t.err_kind == PROCESS_ERR_SIGNALED && t.sig == SIGKILL,
          "control: timeout with no fault is SIGNALED, sig SIGKILL");
    process_handle_free(sr.ok);

    sr = process_spawn(cmd);
    CHECK(!sr.is_err, "spawn(sleep 10) for the fault");
    if (sr.is_err) return 1;
    ProcessHandle *h = sr.ok;
    g_fail_blocking = 1;
    t = process_timeout(h, 50);
    g_fail_blocking = 0;
    CHECK(t.is_err && t.err_kind == PROCESS_ERR_IO,
          "timeout whose post-kill waitpid fails answers PROCESS_ERR_IO");
    WaitResult w = process_wait(h);
    printf("   (later wait: is_err=%d err_kind=%d ok=%d)\n", w.is_err, (int)w.err_kind, (int)w.ok);
    CHECK(w.is_err && w.err_kind == PROCESS_ERR_IO,
          "a later process_wait answers PROCESS_ERR_IO, not $ok 0");
    WaitResult t2 = process_timeout(h, 50);
    CHECK(t2.is_err && t2.err_kind == PROCESS_ERR_IO,
          "a later process_timeout answers PROCESS_ERR_IO, not $ok 0");
    CHECK(process_is_running(h) == 0, "is_running on the handle is 0");
    CHECK(h->stdin_fd == -1, "its stdin pipe is closed (138.48)");
    process_handle_free(h);
    return 0;
}
C
} > "${WORK}/t.c"

if ! "${CC}" "${CF[@]}" -o "${WORK}/t" "${WORK}/t.c" "${LINK_PROCESS[@]}" >"${WORK}/t.cc" 2>&1; then
    fail "build: $(grep -a -m3 -E 'error' "${WORK}/t.cc" | head -c 400)"
else
    (cd "${WORK}" && ./t) >"${WORK}/t.out" 2>&1; rc=$?
    grep -a -E '^(OK|BAD|   \()' "${WORK}/t.out" | sed 's/^OK /  ok   /; s/^BAD /  bad  /'
    ok=$(grep -a -c '^OK ' "${WORK}/t.out"); bad=$(grep -a -c '^BAD ' "${WORK}/t.out")
    if [ "${rc}" -ne 0 ] && [ "${bad}" -eq 0 ]; then
        fail "harness exit ${rc} -- $(grep -a -m1 -E 'ERROR: AddressSanitizer|runtime error' "${WORK}/t.out" | head -c 300)"
    elif [ "${bad}" -ne 0 ] || [ "${ok}" -eq 0 ]; then
        fail "${bad} check(s) failed"
    else
        pass "${ok} check(s)"
    fi
fi

echo "--------------------------------------------------------------"
echo "C2633: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
