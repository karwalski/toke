#!/usr/bin/env bash
# C2308_sc_runtime_releases_thunk.sh — src/stdlib/task.c releases the
# reference a task owns to its thunk exactly once, after the call has run, on
# every path (stories 127.549, 127.572).
#
# The compiler hands tk_sc_start(scope, adapter, value, flags) the thunk at +1
# (C2307 checks that half).  The runtime must call the adapter with the value
# and then drop that reference -- never before the call (the environment
# would be freed under the running closure), and never twice, whether a
# worker, the reader or the closer ran the task and however often it is read.
#
# WHAT THIS CHECKS (a C harness linked with task.c and the runtime; task.c's
# tk_clos_release is replaced to record what it is asked), with 0, 1 and 8
# workers:
#   1. three read tasks: the adapter gets its value, the results come back,
#      also on a second read, each value is released once, none before its
#      adapter ran;
#   2. 5000 tasks never read (std.task refused the 257th of a scope): every
#      one has run and been released once when tk_sc_close returns;
#   3. a task whose result is a function value (flag 2): the close releases
#      that value once too, and not before.
#
# Negative control: d33336ae does not link (no tk_sc_open); with the release
# in sc_run moved before the call, case 1 reports early 1.
#
# Story: 127.549, moved from std.task to the sc runtime by 127.572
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2308_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2308: task.c releases a task's thunk once, after it ran (127.549, 127.572)"
echo "------------------------------------------------------------------------------"

cat > h.c <<'CEOF'
#include "task.h"
#include <stdio.h>
#include <stdint.h>

/* task.c's tk_clos_release: count the releases of each value */
#define NVAL 20000
static int g_rel[NVAL], g_other, g_early;
void t_release(int64_t v) {
    if (v >= 0 && v < NVAL) __atomic_fetch_add(&g_rel[v], 1, __ATOMIC_ACQ_REL);
    else __atomic_fetch_add(&g_other, 1, __ATOMIC_ACQ_REL);
}
static int rel(int64_t v) { return __atomic_load_n(&g_rel[v], __ATOMIC_ACQUIRE); }
static int64_t adapter(int64_t fv) {
    if (rel(fv)) __atomic_store_n(&g_early, 1, __ATOMIC_RELEASE);
    return fv * 2;
}
static int64_t start(int64_t s, int64_t v, int64_t fl) {
    return tk_sc_start(s, (int64_t)(intptr_t)adapter, v, fl);
}
int main(void) {
    int64_t s = tk_sc_open();
    int64_t a = start(s, 101, 0), b = start(s, 103, 0), c = start(s, 105, 0);
    long long ra = tk_sc_read(a), rb = tk_sc_read(b), rc = tk_sc_read(c), r2 = tk_sc_read(a);
    tk_sc_close(s);
    printf("1 %lld %lld %lld %lld released %d %d %d early %d\n", ra, rb, rc, r2,
           rel(101), rel(103), rel(105), g_early);
    s = tk_sc_open();
    for (int i = 0; i < 5000; i++) start(s, 1000 + i, 0);
    tk_sc_close(s);
    int once = 0;
    for (int i = 0; i < 5000; i++) once += rel(1000 + i) == 1;
    printf("2 once %d\n", once);
    s = tk_sc_open();
    a = start(s, 7000, 2);              /* result 14000, "a function value" */
    ra = tk_sc_read(a);
    int before = rel(14000);
    tk_sc_close(s);
    printf("3 %lld released %d %d early %d other %d\n", ra, rel(7000), rel(14000), before, g_other);
    return 0;
}
CEOF
printf 'm=e;\nf=w(x:i64):i64{<x};\nf=main():i64{let r=mut.0;sc{let h=sc w(0);r=h()};<r};\n' > e.tk
"${TKC}" --emit-deps e.tk >deps.out 2>&1
srcs="$(sed -n '1,/^---/p' deps.out | grep '\.c$' | grep -v '/task\.c$' | tr '\n' ' ')"
W="-std=c99 -D_GNU_SOURCE -D_DARWIN_C_SOURCE -w -O1 -I${STDLIB_DIR}"
{ "${CC}" ${W} -Dtk_clos_release=t_release -c "${STDLIB_DIR}/task.c" -o task.o &&
  "${CC}" ${W} -I/opt/homebrew/include h.c task.o ${srcs} -o h -L/opt/homebrew/lib -lpthread -lm; } >cc.err 2>&1
if [ -x h ]; then
  want='1 202 206 210 202 released 1 1 1 early 0
2 once 5000
3 14000 released 1 1 early 0 other 0'
  for n in 0 1 8; do
    out=$(TK_SC_WORKERS=${n} ./h 2>&1); rc=$?
    [ "$rc" -eq 0 ] && [ "$out" = "$want" ] \
      && pass "${n} workers: every thunk released once, after its call; a function result at the close" \
      || fail "${n} workers: rc=$rc [$(echo $out)]"
  done
else fail "harness did not build: $(head -c 400 cc.err)"; fi

echo ""
echo "C2308: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
