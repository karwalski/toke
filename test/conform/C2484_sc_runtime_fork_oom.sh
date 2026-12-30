#!/usr/bin/env bash
# C2484_sc_runtime_fork_oom.sh — the sc task runtime in src/stdlib/task.c at
# its edges: a forked child, failed allocations, and the reader's error state
# (story 127.571, ADR-0017 D6).
#
# WHAT THIS CHECKS (a C harness linked with task.c and the runtime a program links):
#   1. fork: a child of a process whose pool is running opens its own scope,
#      starts 100 tasks, reads and closes them -- with its own new workers --
#      and exits 0; a child forked while a task is queued does the same;
#   2. a scope, a task descriptor or a task list that cannot be allocated ends
#      the program with "RT011: out of memory allocating ..", exit 1: never a
#      sentinel result;
#   3. a task run inline by the closer leaves the closing thread's error slot
#      and error box as they were, and a read puts the task's own error there;
#   4. a waiting reader sleeps: over a 400 ms wait the process uses under
#      100 ms of processor time (std.task's awaitall spins).
#
# Negative control: ebde33c0's task.c does not link (no tk_sc_open).
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
STDLIB_DIR="${STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2484_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2484: the sc runtime -- fork, RT011, error state, sleeping waits (127.571)"
echo "---------------------------------------------------------------------------"
cat > h.c <<'CEOF'
#include "task.h"
#include "tk_runtime.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

void t_release(int64_t v) { (void)v; }
static int g_fail = -1, g_n;
static int hit(void) { return g_fail >= 0 && g_n++ == g_fail; }
void *t_calloc(size_t a, size_t b) { return hit() ? NULL : calloc(a, b); }
void *t_realloc(void *p, size_t n) { return hit() ? NULL : realloc(p, n); }

static int64_t twice(int64_t v) { return v * 2; }
static int64_t slow(int64_t v) { usleep(400000); return v; }
static int64_t raises(int64_t v) {
    int64_t *b = tk_err_box(16); b[0] = v; b[1] = -v;
    tk_current_error = (int64_t)(intptr_t)b; return 0;
}
static int64_t start(int64_t s, int64_t (*f)(int64_t), int64_t v, int64_t fl) {
    return tk_sc_start(s, (int64_t)(intptr_t)f, v, fl);
}
static int round100(void) {
    int64_t s = tk_sc_open(), h[100], t = 0;
    for (int i = 0; i < 100; i++) h[i] = start(s, twice, i, 0);
    for (int i = 0; i < 100; i++) t += tk_sc_read(h[i]);
    tk_sc_close(s);
    return t == 9900;
}
static int child_ok(void) {
    pid_t p = fork();
    if (p == 0) { alarm(30); _exit(round100() && round100() ? 0 : 7); }
    int st = 0; waitpid(p, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}
int main(int argc, char **argv) {
    const char *k = argc > 1 ? argv[1] : "";
    alarm(60);
    if (!strcmp(k, "fork")) {
        if (!round100()) return 2;
        for (int i = 0; i < 20; i++) if (!child_ok()) return 3;
        int64_t s = tk_sc_open();
        for (int i = 0; i < 200; i++) start(s, i < 100 ? slow : twice, 1, 0);
        if (!child_ok()) return 4;
        return 0;                       /* the sleepers are left to exit */
    }
    if (!strcmp(k, "oom")) {
        g_fail = atoi(argv[2]);
        return round100() ? 0 : 5;
    }
    if (!strcmp(k, "err")) {            /* run with TK_SC_WORKERS=0: all inline */
        int64_t *b = tk_err_box(16); b[0] = 41; b[1] = 42;
        tk_current_error = (int64_t)(intptr_t)b;
        int64_t s = tk_sc_open();
        start(s, raises, 9, 1); start(s, raises, 10, 0);
        tk_sc_close(s);
        if (tk_current_error != (int64_t)(intptr_t)b || b[0] != 41 || b[1] != 42) return 6;
        s = tk_sc_open();
        int64_t h1 = start(s, raises, 7, 1), h2 = start(s, raises, 8, 1);
        tk_sc_read(h2); tk_sc_read(h1);
        int64_t *e = (int64_t *)(intptr_t)tk_current_error;
        if (!e || e == (int64_t *)1 || e[0] != 7 || e[1] != -7) return 7;
        tk_sc_read(h2); e = (int64_t *)(intptr_t)tk_current_error;
        if (e[0] != 8) return 8;
        tk_sc_close(s);
        e = (int64_t *)(intptr_t)tk_current_error;
        return e[0] == 8 && e[1] == -8 ? 0 : 9;
    }
    if (!strcmp(k, "sleep")) {
        int64_t s = tk_sc_open(), h = start(s, slow, 3, 0);
        usleep(100000);                 /* let a worker take it */
        clock_t c0 = clock();
        int64_t r = tk_sc_read(h);
        tk_sc_close(s);
        double ms = 1000.0 * (double)(clock() - c0) / CLOCKS_PER_SEC;
        if (ms >= 100.0) { fprintf(stderr, "%.0f ms of cpu\n", ms); return 10; }
        return r == 3 ? 0 : 11;
    }
    return 1;
}
CEOF
W="-std=c99 -D_GNU_SOURCE -D_DARWIN_C_SOURCE -w -O1 -I${STDLIB_DIR}"
printf 'm=e;\nf=w(x:i64):i64{<x};\nf=main():i64{let r=mut.0;sc{let h=sc w(0);r=h()};<r};\n' > e.tk
"${TKC}" --emit-deps e.tk >deps.out 2>&1
# the runtime a program links, less task.c (built here with failing allocators)
srcs="$(sed -n '1,/^---/p' deps.out | grep '\.c$' | grep -v '/task\.c$' | tr '\n' ' ')"
# the adapter argument is a small integer here, not a closure: release ignores it
{ "${CC}" ${W} -Dcalloc=t_calloc -Drealloc=t_realloc -Dtk_clos_release=t_release -c "${STDLIB_DIR}/task.c" -o task.o &&
  "${CC}" ${W} -I/opt/homebrew/include h.c task.o ${srcs} -o h -L/opt/homebrew/lib -lpthread -lm; } >cc.out 2>&1
if [ ! -x h ]; then fail "harness does not build: $(grep -v '^clang' cc.out | head -c 500)"
else
  ./h fork >o 2>&1; rc=$?
  [ "${rc}" -eq 0 ] && pass "fork: children run their own scopes with their own workers" || fail "fork: rc=${rc} $(head -c 200 o)"
  bad=""
  for n in "0 a scope" "1 a task descriptor" "2 a scope's task list" "60 a task descriptor"; do
    ./h oom "${n%% *}" >o 2>&1; rc=$?
    { [ "${rc}" -eq 1 ] && grep -qF "RT011: out of memory allocating ${n#* }" o; } || bad="${bad} [${n}: rc=${rc} $(head -c 100 o)]"
  done
  [ -z "${bad}" ] && pass "RT011 and exit 1 for a scope, a descriptor and a task list" || fail "RT011:${bad}"
  TK_SC_WORKERS=0 ./h err >o 2>&1; rc=$?
  [ "${rc}" -eq 0 ] && pass "an inline run keeps the joiner's error state; a read restores the task's" || fail "error state: rc=${rc}"
  ./h sleep >o 2>&1; rc=$?
  [ "${rc}" -eq 0 ] && pass "a waiting read sleeps" || fail "sleep: rc=${rc} $(head -c 200 o)"
fi

echo ""
echo "C2484: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
