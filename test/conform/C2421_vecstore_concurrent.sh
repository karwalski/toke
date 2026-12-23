#!/usr/bin/env bash
# C2421_vecstore_concurrent.sh -- a vecstore collection shared between tasks
# is defined, and concurrent saves of one collection file leave one save's
# whole content (story 127.595; docs/about/design.md: no undefined
# behaviour; ADR-0017: `sc` tasks run on pool threads, and it confines task
# handles, not std handles).
#
# THE DEFECTS.  (1) src/stdlib/vecstore.c collection_save wrote the FIXED
# temporary "<path>.tmp" and renamed it over the collection file.  Two saves
# of one file at once -- two flushes through two stores opened on one
# directory -- both fopen("wb")'d the same temporary, so the renamed file
# could be a mix of both, and the second rename failed (ENOENT) and its
# flush returned false.  (2) TkVecCollection had no lock: upsert, delete,
# search and count touched the entry array while flush (under the store's
# mutex only) wrote it, so a handle shared between tasks was a data race --
# a realloc under a concurrent search or save is a use-after-free.
#
# THE FIX.  Each save creates its own temporary (O_CREAT|O_EXCL,
# "<path>.tmp.<pid>.<n>") and renames it: an atomic replace.  Each
# collection has a lock, held by every operation and by its save (lock
# order: store, then collection).
#
# WHAT IS ASSERTED (a C probe on the C API; every run bounded):
#   1. NT stores on ONE directory, each holding a different set of entries
#      in collection "docs"; every round all NT flush at once.  Every flush
#      returns true, and after each round the file a fresh store loads is one
#      store's set (its count, every id with that store's prefix).  No
#      temporary is left behind.
#   2. ONE store and collection shared by NT threads: each upserts its own
#      ids, deletes half of them again, searches and counts, while another
#      thread flushes in a loop.  The final count is exactly the survivors,
#      and the file a fresh store loads after a last flush holds them.
#   3. optional, when the compiler builds -fsanitize=thread: case 2, and
#      case 1 for its rounds, under TSan report no race (skipped otherwise).
#
# Negative control: C2421_STDLIB=<a src/stdlib tree, with its stdlib/ .tki
# tree at ../../stdlib> builds the probe against it.  With the tree at
# a9022612 (the 127.576 branch, 2026-11-29): case 1 fails (flushes return
# false and/or the loaded file is a mix); case 2 fails or crashes; case 3
# reports the race.
#
# Story: 127.595
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2421_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2421_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2421: a shared vecstore collection and concurrent saves are defined (127.595)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vecstore.h"

#define NT     6
#define ROUNDS 30
#define DIM    8

static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0, g_round = -1, g_done = 0;
static const char *g_dir;
static TkVecStore *g_vs[NT];
static TkVecCollection *g_col[NT];
static int g_flush_bad = 0;
static pthread_mutex_t bad_m = PTHREAD_MUTEX_INITIALIZER;

static void vec(float *v, int seed) { for (int k = 0; k < DIM; k++) v[k] = (float)(1 + ((seed * 7 + k * 3) % 11)); }

static void wait_round(int r) {
    pthread_mutex_lock(&go_m);
    while (g_round < r) pthread_cond_wait(&go_c, &go_m);
    pthread_mutex_unlock(&go_m);
}
static void start_round(int r) {
    pthread_mutex_lock(&go_m); g_round = r; pthread_cond_broadcast(&go_c); pthread_mutex_unlock(&go_m);
}

/* ── case 1: NT stores on one directory, all flushing at once ── */
static int entries_of(int t) { return 20 + t * 15; }

static void *flusher(void *arg) {
    int t = (int)(intptr_t)arg;
    float v[DIM];
    char id[64];
    for (int r = 0; r < ROUNDS; r++) {
        /* re-dirty: rewrite one entry of this store's own set */
        snprintf(id, sizeof id, "s%d-%d", t, r % entries_of(t));
        vec(v, r + t);
        vecstore_upsert(g_col[t], id, v, DIM, "p");
        wait_round(r);
        if (!vecstore_flush(g_vs[t])) {
            pthread_mutex_lock(&bad_m);
            if (!g_flush_bad++) fprintf(stderr, "round %d: store %d: flush returned false\n", r, t);
            pthread_mutex_unlock(&bad_m);
        }
        /* round barrier: report this flush done (main counts NT per round) */
        pthread_mutex_lock(&go_m); g_done++; pthread_cond_broadcast(&go_c); pthread_mutex_unlock(&go_m);
    }
    return NULL;
}

static int check_file(int r) {
    TkVecStore *vs = vecstore_open(g_dir);
    TkVecCollection *c = vs ? vecstore_collection(vs, "docs") : NULL;
    if (!c) { fprintf(stderr, "round %d: the collection file does not load (a torn save)\n", r); if (vs) vecstore_close(vs); return 1; }
    int32_t n = vecstore_count(c);
    int bad = 0, owner = -1;
    float q[DIM]; vec(q, 1);
    TkSearchResultArray res = vecstore_search(c, q, DIM, n > 0 ? n : 1, -2.0);
    if (res.count != n) bad = 1;
    for (int32_t i = 0; i < res.count && !bad; i++) {
        int t = -1;
        if (sscanf(res.items[i].id, "s%d-", &t) != 1) { bad = 1; break; }
        if (owner < 0) owner = t; else if (t != owner) bad = 1;
    }
    if (!bad && (owner < 0 || owner >= NT || n != entries_of(owner))) bad = 1;
    if (bad) fprintf(stderr, "round %d: the file holds %d entries, not one store's whole set (owner %d)\n", r, (int)n, owner);
    vecstore_free_results(&res);
    vecstore_close(vs);
    return bad;
}

static int case_stores(void) {
    float v[DIM];
    char id[64];
    for (int t = 0; t < NT; t++) {
        g_vs[t] = vecstore_open(g_dir);
        g_col[t] = g_vs[t] ? vecstore_collection(g_vs[t], "docs") : NULL;
        if (!g_col[t]) { fprintf(stderr, "open %d failed\n", t); return 1; }
    }
    /* Give each store its own set; the first store's load saw no file. */
    for (int t = 0; t < NT; t++) {
        for (int i = 0; i < entries_of(t); i++) {
            snprintf(id, sizeof id, "s%d-%d", t, i); vec(v, i);
            vecstore_upsert(g_col[t], id, v, DIM, "p");
        }
    }
    pthread_t th[NT];
    for (int t = 0; t < NT; t++) pthread_create(&th[t], NULL, flusher, (void *)(intptr_t)t);
    int torn = 0;
    for (int r = 0; r < ROUNDS; r++) {
        start_round(r);
        /* wait until every thread has flushed round r.  (Not the dirty
         * flags: a flusher re-dirties for round r+1 straight away.) */
        pthread_mutex_lock(&go_m);
        while (g_done < NT * (r + 1)) pthread_cond_wait(&go_c, &go_m);
        pthread_mutex_unlock(&go_m);
        /* the flushers only touch memory until the next round starts, so
         * the file now is the last rename of round r */
        if (!torn) torn = check_file(r);
    }
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    if (!torn) torn = check_file(ROUNDS);
    for (int t = 0; t < NT; t++) vecstore_close(g_vs[t]);
    DIR *d = opendir(g_dir);
    struct dirent *de;
    int left = 0;
    while (d && (de = readdir(d))) if (strstr(de->d_name, ".tmp")) { if (!left++) fprintf(stderr, "temporary left behind: %s\n", de->d_name); }
    if (d) closedir(d);
    printf("flush-false=%d torn=%d left=%d\n", g_flush_bad, torn, left);
    return (g_flush_bad || torn || left) ? 1 : 0;
}

/* ── case 2: one collection shared by NT threads plus a flusher ── */
#define PER 300
static TkVecStore *g_one;
static TkVecCollection *g_shared;
static volatile int g_stop = 0;

static void *mutator(void *arg) {
    int t = (int)(intptr_t)arg;
    float v[DIM], q[DIM];
    char id[64];
    wait_round(0);
    for (int i = 0; i < PER; i++) {
        snprintf(id, sizeof id, "m%d-%d", t, i); vec(v, i + t);
        if (!vecstore_upsert(g_shared, id, v, DIM, "payload")) fprintf(stderr, "upsert %s failed\n", id);
        if (i % 2) {   /* delete every odd one again */
            if (!vecstore_delete(g_shared, id)) fprintf(stderr, "delete %s failed\n", id);
        }
        if (i % 10 == 0) {
            vec(q, i);
            TkSearchResultArray res = vecstore_search(g_shared, q, DIM, 5, -2.0);
            vecstore_free_results(&res);
            (void)vecstore_count(g_shared);
        }
    }
    return NULL;
}

static void *saver(void *arg) {
    (void)arg;
    wait_round(0);
    while (!__atomic_load_n(&g_stop, __ATOMIC_ACQUIRE)) {
        if (!vecstore_flush(g_one)) { pthread_mutex_lock(&bad_m); g_flush_bad++; pthread_mutex_unlock(&bad_m); }
    }
    return NULL;
}

static int case_shared(void) {
    g_one = vecstore_open(g_dir);
    g_shared = g_one ? vecstore_collection(g_one, "shared") : NULL;
    if (!g_shared) { fprintf(stderr, "open failed\n"); return 1; }
    pthread_t th[NT], sv;
    pthread_create(&sv, NULL, saver, NULL);
    for (int t = 0; t < NT; t++) pthread_create(&th[t], NULL, mutator, (void *)(intptr_t)t);
    start_round(0);
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    __atomic_store_n(&g_stop, 1, __ATOMIC_RELEASE);
    pthread_join(sv, NULL);
    int want = NT * (PER / 2);
    int got = (int)vecstore_count(g_shared);
    int ok = vecstore_flush(g_one);
    vecstore_close(g_one);
    TkVecStore *vs = vecstore_open(g_dir);
    TkVecCollection *c = vs ? vecstore_collection(vs, "shared") : NULL;
    int reread = c ? (int)vecstore_count(c) : -1;
    if (vs) vecstore_close(vs);
    printf("count=%d want=%d reread=%d lastflush=%d flush-false=%d\n", got, want, reread, ok, g_flush_bad);
    return (got == want && reread == want && ok && !g_flush_bad) ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 3) return 2;
    g_dir = argv[2];
    if (!strcmp(argv[1], "stores")) return case_stores();
    if (!strcmp(argv[1], "shared")) return case_shared();
    return 2;
}
EOF

PCF=(-std=c99 -D_GNU_SOURCE -I"${S}")
PLINK="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects vecstore -- "${PCF[@]}" 2>probe.ls)" || PLINK=""
PLS=(); while IFS= read -r l; do [ -n "$l" ] && PLS+=("$l"); done <<< "${PLINK}"
if [ -z "${PLINK}" ]; then
    fail "probe: stdlib link set failed"; sed 's/^/      | /' probe.ls | head -5
    echo "C2421: ${PASS} passed, ${FAIL} failed"; exit 1
fi
LFL="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags vecstore 2>/dev/null)" || LFL=""
LF=(); while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${LFL}"
if ! "${CC}" "${PCF[@]}" -o probe probe.c "${PLS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >probe.cl 2>&1; then
    fail "probe: compile"; sed 's/^/      | /' probe.cl | head -10
    echo "C2421: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# bounded <secs> <cmd...>: run, kill after secs (rc 137 when killed)
bounded() {
    local secs="$1"; shift
    "$@" & local pid=$!
    ( sleep "${secs}"; kill -9 "${pid}" 2>/dev/null ) & local wd=$!
    wait "${pid}"; local rc=$?
    kill "${wd}" 2>/dev/null; wait "${wd}" 2>/dev/null
    return "${rc}"
}

mkdir -p d1 d2
if bounded 120 ./probe stores "${WORK}/d1" > out1.txt 2> err1.txt; then
    pass "1 ${NT:-6} stores on one directory flush at once: every flush true, the file is one store's whole set ($(cat out1.txt))"
else fail "1 concurrent saves of one file (rc $?): $(cat out1.txt)"; sed 's/^/      | /' err1.txt | head -4; fi

if bounded 120 ./probe shared "${WORK}/d2" > out2.txt 2> err2.txt; then
    pass "2 one collection shared by threads, flushed meanwhile: exact count and file ($(cat out2.txt))"
else fail "2 shared collection (rc $?): $(cat out2.txt)"; sed 's/^/      | /' err2.txt | head -4; fi

# 3: TSan, when this compiler can build it.
TS=(-std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1)
TSRC="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects vecstore -- "${TS[@]}" 2>/dev/null)" || TSRC=""
TSS=(); while IFS= read -r l; do [ -n "$l" ] && TSS+=("$l"); done <<< "${TSRC}"
if [ -n "${TSRC}" ] && "${CC}" "${TS[@]}" -o probe_tsan probe.c "${TSS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >tsan.cl 2>&1; then
    tsok=1
    for m in shared stores; do
        rm -rf "t_${m}"; mkdir "t_${m}"
        TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 300 ./probe_tsan "${m}" "${WORK}/t_${m}" >/dev/null 2>"tsan_${m}.err"
        if grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err"; then
            tsok=0
            fail "3 TSan (${m})"; grep -A8 "WARNING: ThreadSanitizer" "tsan_${m}.err" | sed 's/^/      | /' | head -12
        fi
    done
    [ "${tsok}" -eq 1 ] && pass "3 cases 1-2 under TSan: no race"
else
    echo "  SKIP: 3 TSan (this compiler does not build -fsanitize=thread here)"
fi

echo "------------------------------------------------------------"
echo "C2421: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
