#!/usr/bin/env bash
# C2753_sse_connections_have_no_table.sh -- an SSE connection's state is its
# $ssectx, so ids can be reused, are not counted, and do not race
# (story 127.705).
#
# THE DEFECT.  sse_glue.c kept a table of 64 entries, id -> closed flag, and
# never removed one.  An id is a descriptor, which the OS reuses: after
# sse.close, a new $ssectx on the same id was refused with "sse: out of
# memory"; the 65th distinct id was refused for the life of the process; and
# two tasks opening streams at once appended to the table with no lock.  The id
# was also cut to 32 bits: 4294967297 wrote to descriptor 1.
#
# WHAT IS ASSERTED
#   toke:  1 a new context on a closed one's id emits; 2 the closed value is
#          still refused; 3 an id that is no descriptor is refused, no bytes
#   C:     4 200 distinct descriptors, each used, closed and used again: each
#            gets its bytes; 5 8 threads, each opening its own connections;
#          6 optional, when the compiler builds -fsanitize=thread: 5, no race
#
# Negative control: C2753_STDLIB=<tree at 1617a97a>/src/stdlib -> 1, 3, 4 and
# 6 fail (5 depends on the timing); 2 passes.
#
# Story: 127.705
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2753_STDLIB:-${REPO_ROOT}/src/stdlib}"
export TKC_STDLIB_DIR="${S}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2753_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2753: std.sse keeps no table of connections (127.705)"
echo "------------------------------------------------------------"

cat > p.tk <<'EOF'
m=p;i=io:std.io;i=sse:std.sse;
f=send(c:$ssectx;d:$str):$str{<mt sse.emitdata(c;d) {$ok:v "ok";$err:e e.msg}};
f=main():i64{
  let a=$ssectx{id:1;open:true};
  let r=send(a;"first");
  sse.close(a);
  let b=$ssectx{id:1;open:true};
  let s=send(b;"second");
  io.println("1 \(r) \(s)");
  let t=send(a;"after close");
  io.println("2 \(t)");
  let u=send($ssectx{id:4294967297;open:true};"stray");
  io.println("3 \(u)");
  <0
};
EOF
if ! "${TKC}" --allow-all p.tk --out p > p.log 2>&1; then
    fail "toke: compile"; head -c 400 p.log
else
    ./p > out 2>&1; OUT="$(tr '\n' '|' < out)"
    WANT="data: first||data: second||1 ok ok|2 sse.emitdata: context is closed|3 sse: id 4294967297 is not a connection|"
    case "${OUT}" in *"data: second||1 ok ok|"*) pass "1 a new context on a closed one's id emits";; *) fail "1: ${OUT}";; esac
    case "${OUT}" in *"|2 sse.emitdata: context is closed|"*) pass "2 the closed value stays closed";; *) fail "2: ${OUT}";; esac
    if [ "${OUT}" = "${WANT}" ]; then pass "3 an id that is no descriptor is refused"; else fail "3: ${OUT}"; fi
fi

cat > probe.c <<'EOF'
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>
#include "tk_runtime.h"
int64_t tk_sse_emitdata_w(int64_t ctx_h, int64_t data);
int64_t tk_sse_close_w(int64_t ctx_h);

#define NT 8
#define PER 25                          /* connections per thread; 200 in all */
static int g_fd[NT * PER];
static int g_bad[NT];
static char g_first[NT][256];
static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;

/* Connection k: emit, close, then emit on a new context with the same id. */
static int use(int t, int k) {
    char a[32], b[32];
    snprintf(a, sizeof a, "a%d", k); snprintf(b, sizeof b, "b%d", k);
    int64_t c1[2] = { g_fd[k], 1 }, c2[2] = { g_fd[k], 1 };
    int64_t r = tk_sse_emitdata_w((int64_t)(intptr_t)c1, (int64_t)(intptr_t)a);
    tk_sse_close_w((int64_t)(intptr_t)c1);
    if (!r) r = tk_sse_emitdata_w((int64_t)(intptr_t)c2, (int64_t)(intptr_t)b);
    tk_sse_close_w((int64_t)(intptr_t)c2);
    if (r && !g_bad[t]++)
        snprintf(g_first[t], sizeof g_first[t], "connection %d: %s", k,
                 (const char *)(intptr_t)((int64_t *)(intptr_t)tk_current_error)[0]);
    return r == 0;
}
static void *worker(void *arg) {
    const int t = (int)(intptr_t)arg;
    pthread_mutex_lock(&go_m); pthread_mutex_unlock(&go_m);
    for (int i = 0; i < PER; i++) use(t, t * PER + i);
    return NULL;
}
int main(int argc, char **argv) {
    struct rlimit rl;
    if (argc < 2 || getrlimit(RLIMIT_NOFILE, &rl)) return 2;
    if (rl.rlim_cur < 512) { rl.rlim_cur = 512; if (setrlimit(RLIMIT_NOFILE, &rl)) { perror("setrlimit"); return 2; } }
    char path[32], want[64], got[64];
    for (int k = 0; k < NT * PER; k++) {
        snprintf(path, sizeof path, "c%d", k);
        if ((g_fd[k] = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600)) < 0) { perror(path); return 2; }
    }
    if (!strcmp(argv[1], "one")) {
        for (int k = 0; k < NT * PER; k++) use(0, k);
    } else {
        pthread_t th[NT];
        pthread_mutex_lock(&go_m);
        for (int t = 0; t < NT; t++) if (pthread_create(&th[t], NULL, worker, (void *)(intptr_t)t)) return 2;
        pthread_mutex_unlock(&go_m);
        for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    }
    int bad = 0;
    for (int k = 0; k < NT * PER; k++) {
        const int n = snprintf(want, sizeof want, "data: a%d\n\ndata: b%d\n\n", k, k);
        const ssize_t g = pread(g_fd[k], got, sizeof got, 0);
        if (g != n || memcmp(got, want, (size_t)n)) bad++;
    }
    for (int t = 0; t < NT; t++) if (g_bad[t]) printf("%s; ", g_first[t]);
    printf("%d of %d connections wrong\n", bad, NT * PER);
    return bad != 0;
}
EOF
# build <out> <cflags...>
build() {
    local out="$1"; shift
    local set flg l; local OBJ=() LF=()
    set="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
           --objects sse -- "$@" 2>"${out}.ls")" || return 1
    while IFS= read -r l; do [ -n "$l" ] && OBJ+=("$l"); done <<< "${set}"
    flg="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags sse 2>/dev/null)" || flg=""
    while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${flg}"
    "${CC}" "$@" -o "${out}" probe.c "${OBJ[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm > "${out}.cc" 2>&1
}
if ! build "${WORK}/probe" -std=c99 -D_GNU_SOURCE -I"${S}"; then
    fail "probe: build"; cat probe.ls probe.cc 2>/dev/null | sed 's/^/      | /' | head -10
else
    if msg="$(./probe one 2>&1)"; then pass "4 200 connections, each closed and its id used again"; else fail "4 ${msg}"; fi
    if msg="$(./probe threads 2>&1)"; then pass "5 the same from 8 threads"; else fail "5 ${msg}"; fi
fi
if build "${WORK}/probe_tsan" -std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1; then
    if TSAN_OPTIONS="halt_on_error=1 exitcode=66" ./probe_tsan threads > tsan.out 2>&1 \
       && ! grep -q "WARNING: ThreadSanitizer" tsan.out; then pass "6 no race under TSan"
    else fail "6 TSan"; grep -A6 "WARNING" tsan.out | sed 's/^/      | /' | head -8; fi
else
    echo "  SKIP: 6 TSan (this compiler does not build -fsanitize=thread here)"
fi
echo "------------------------------------------------------------"
echo "C2753: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
