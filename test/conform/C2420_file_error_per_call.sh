#!/usr/bin/env bash
# C2420_file_error_per_call.sh -- a std.file failure is reported by the call
# that failed, to the task that made it: concurrent tasks calling std.file
# never see each other's error, and never race on hidden shared state
# (story 127.594; docs/about/design.md: errors are values, no undefined
# behaviour; ADR-0017: `sc` tasks run on pool threads).
#
# THE DEFECT.  src/stdlib/file.c kept ONE process-wide last-error slot,
# g_file_err_kind / g_file_err_msg.  Every file.readbytes / writebytes /
# readrange / size call wrote it (the message on failure, a clear on
# success), and the FileErr a failing call returned pointed INTO it.  Two
# tasks calling std.file at once were a data race (TSan: write-write in
# file_clear_lasterr), and the message one task's $err arm bound could be
# the text of another task's failure -- another path, another reason.
#
# THE FIX.  The slot and its accessors (file_lasterr, file_lasterrkind,
# file_setlasterr: no toke caller since 127.102b retired file.lasterr) are
# withdrawn; file_fail formats into a ring owned by the calling thread and
# the FileErr carries the pointer.  Nothing reads it except through the
# result.
#
# WHAT IS ASSERTED (a C probe; NT pthreads, each failing on its OWN missing
# path in a loop while others succeed on a real file; every run bounded):
#   1. C core: every file_readbytes / file_readrange / file_size failure's
#      msg names the thread's own path.
#   2. glue: every tk_file_readbytes_w / tk_file_size_w raise's box message
#      names the thread's own path, and its variant is $notfound.
#   3. optional, when the compiler builds -fsanitize=thread: cases 1-2 under
#      TSan report no race (skipped otherwise).
#
# Negative control: C2420_STDLIB=<a src/stdlib tree, with its stdlib/ .tki
# tree at ../../stdlib> builds the probe against it.  With the tree at
# a9022612 (the 127.576 branch, 2026-11-29) every case fails here: 1 and 2
# with messages naming another thread's path, 3 with the write-write race
# (file_clear_lasterr / file_fail).  Case 2 could pass by luck on a run, as
# the glue copies the message a few instructions after the core wrote it.
#
# A toke-level version (N `sc` tasks calling file.readbytes) belongs to the
# structured-concurrency runtime (127.571 / 127.572); this probe stands in
# for it until then.
#
# Story: 127.594
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2420_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2420_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2420: a std.file failure belongs to the call that failed (127.594)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "file.h"
#include "tk_runtime.h"
#include "capabilities.h"

int64_t tk_file_readbytes_w(int64_t path);
int64_t tk_file_size_w(int64_t path);

#define NT    8
#define ITERS 3000

static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0;
static const char *g_mode, *g_dir, *g_real;
static int g_bad[NT];
static char g_first[NT][600];

static void wait_go(void) {
    pthread_mutex_lock(&go_m);
    while (!go) pthread_cond_wait(&go_c, &go_m);
    pthread_mutex_unlock(&go_m);
}

static void bad(int t, const char *what, const char *msg) {
    if (!g_bad[t]++) snprintf(g_first[t], sizeof g_first[t], "%s: \"%.400s\"", what, msg ? msg : "(null)");
}

static void *worker(void *arg) {
    int t = (int)(intptr_t)arg;
    char mine[512];
    snprintf(mine, sizeof mine, "%s/missing-thread-%d.bin", g_dir, t);
    wait_go();
    for (int i = 0; i < ITERS; i++) {
        if (!strcmp(g_mode, "core")) {
            /* The odd threads succeed on a real file between failures: a
             * success used to CLEAR the shared slot under another thread. */
            if (t & 1) { U64FileResult ok = file_size(g_real); if (ok.is_err) bad(t, "real size failed", ok.err.msg); }
            BytesFileResult r;
            switch (i % 3) {
                case 0:  r = file_readbytes(mine); break;
                case 1:  r = file_readrange(mine, 0, 16); break;
                default: { U64FileResult s = file_size(mine);
                           r.is_err = s.is_err; r.err = s.err; r.ok.data = NULL; r.ok.len = 0; }
            }
            if (!r.is_err) { bad(t, "missing path read ok", ""); free(r.ok.data); continue; }
            if (r.err.kind != FILE_ERR_NOT_FOUND) bad(t, "kind not notfound", r.err.msg);
            if (!r.err.msg || !strstr(r.err.msg, mine)) bad(t, "message does not name this thread's path", r.err.msg);
        } else {
            if (t & 1) (void)tk_file_size_w((int64_t)(intptr_t)g_real);
            int64_t v = (i & 1) ? tk_file_size_w((int64_t)(intptr_t)mine)
                                : tk_file_readbytes_w((int64_t)(intptr_t)mine);
            (void)v;
            int64_t *box = (int64_t *)(intptr_t)tk_current_error;
            if (!box) { bad(t, "no error raised", ""); continue; }
            const char *m = (const char *)(intptr_t)box[1];
            if (box[0] != (int64_t)FILE_ERR_NOT_FOUND) bad(t, "variant not $notfound", m);
            if (!m || !strstr(m, mine)) bad(t, "box message does not name this thread's path", m);
        }
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    g_mode = argv[1]; g_dir = argv[2]; g_real = argv[3];
    char *grant[] = { argv[0], "--allow-read", NULL };   /* the glue is gated */
    tk_cap_init(2, grant);
    pthread_t th[NT];
    for (int t = 0; t < NT; t++) pthread_create(&th[t], NULL, worker, (void *)(intptr_t)t);
    pthread_mutex_lock(&go_m); go = 1; pthread_cond_broadcast(&go_c); pthread_mutex_unlock(&go_m);
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    int total = 0;
    for (int t = 0; t < NT; t++)
        if (g_bad[t]) { total += g_bad[t]; fprintf(stderr, "thread %d: %d bad, first: %s\n", t, g_bad[t], g_first[t]); }
    printf("%d bad\n", total);
    return total ? 1 : 0;
}
EOF

mkdir -p "${WORK}/d"
printf 'hello\n' > "${WORK}/d/real.txt"

PCF=(-std=c99 -D_GNU_SOURCE -I"${S}")
PLINK="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects file -- "${PCF[@]}" 2>probe.ls)" || PLINK=""
PLS=(); while IFS= read -r l; do [ -n "$l" ] && PLS+=("$l"); done <<< "${PLINK}"
if [ -z "${PLINK}" ]; then
    fail "probe: stdlib link set failed"; sed 's/^/      | /' probe.ls | head -5
    echo "C2420: ${PASS} passed, ${FAIL} failed"; exit 1
fi
LFL="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags file 2>/dev/null)" || LFL=""
LF=(); while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${LFL}"
if ! "${CC}" "${PCF[@]}" -o probe probe.c "${PLS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >probe.cl 2>&1; then
    fail "probe: compile"; sed 's/^/      | /' probe.cl | head -10
    echo "C2420: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# bounded <secs> <cmd...>: run, kill after secs (rc 124 when killed)
bounded() {
    local secs="$1"; shift
    "$@" & local pid=$!
    ( sleep "${secs}"; kill -9 "${pid}" 2>/dev/null ) & local wd=$!
    wait "${pid}"; local rc=$?
    kill "${wd}" 2>/dev/null; wait "${wd}" 2>/dev/null
    return "${rc}"
}

n=0
for m in core glue; do
    n=$((n + 1))
    label="${n} ${m}: each thread's failure names its own path"
    if bounded 120 ./probe "${m}" "${WORK}/d" "${WORK}/d/real.txt" > out.txt 2> err.txt; then pass "${label}"
    else fail "${label}: $(cat out.txt)"; sed 's/^/      | /' err.txt | head -4; fi
done

# 3: TSan, when this compiler can build it.
TS=(-std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1)
TSRC="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects file -- "${TS[@]}" 2>/dev/null)" || TSRC=""
TSS=(); while IFS= read -r l; do [ -n "$l" ] && TSS+=("$l"); done <<< "${TSRC}"
if [ -n "${TSRC}" ] && "${CC}" "${TS[@]}" -o probe_tsan probe.c "${TSS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >tsan.cl 2>&1; then
    tsok=1
    for m in core glue; do
        if ! TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 300 ./probe_tsan "${m}" "${WORK}/d" "${WORK}/d/real.txt" >/dev/null 2>"tsan_${m}.err" \
           || grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err"; then
            tsok=0
            fail "3 TSan (${m})"; grep -A8 "WARNING: ThreadSanitizer" "tsan_${m}.err" | sed 's/^/      | /' | head -12
            grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err" || sed 's/^/      | /' "tsan_${m}.err" | head -4
        fi
    done
    [ "${tsok}" -eq 1 ] && pass "3 core and glue under TSan: no race"
else
    echo "  SKIP: 3 TSan (this compiler does not build -fsanitize=thread here)"
fi

echo "------------------------------------------------------------"
echo "C2420: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
