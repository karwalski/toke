#!/usr/bin/env bash
# C2422_csv_ocr_error_per_thread.sh -- a std.csv or std.ocr failure is
# reported to the thread whose call failed: concurrent tasks never see each
# other's error and never race on hidden shared state (story 127.598, the
# 127.594 rule for std.file; docs/about/design.md: errors are values, no
# undefined behaviour; ADR-0017: `sc` tasks run on pool threads).
#
# THE DEFECT.  src/stdlib/csv.c kept ONE process-wide last-error record
# (g_csv_err / g_csv_kind / g_csv_errline) and src/stdlib/ocr.c another
# (g_err_code / g_err_msg).  Every csv / ocr call cleared it and every
# refusal wrote it; the glue (csv_slot_core, ocr_raise_last) read it back a
# few instructions later to build the $err box.  Two tasks calling at once
# were a data race, and one task's $err arm could bind another task's line,
# kind and message.
#
# THE FIX.  Both records are thread-local.  The glue reads them in the same
# C frame as the call that set them (a C call never yields), so the error
# travels in the result; csv_lasterr* / ocr_lasterr* report the calling
# thread's last call, like errno.
#
# WHAT IS ASSERTED (a C probe; NT pthreads in a loop, every run bounded):
#   1. csv core: thread t's strict reader over a header, t good rows and one
#      ragged row is refused with kind "ragged" at line t+2, and the message
#      names that line; odd threads clear the record with a successful sniff
#      between refusals.
#   2. csv glue: the same through tk_csv_readeropts_w / tk_csv_next_w: the
#      $csverr box has line t+2, kind "ragged", and a message naming it.
#   3. ocr core: thread t's (t+3)x(t+3) raw image is refused $toosmall and
#      the message names its own size; odd threads interleave a channels=2
#      refusal ($badimage).  Off macOS every call is $noengine (kind only).
#   4. ocr glue: the same through tk_ocr_runsraw_w: box tag and message.
#   5. optional, when the compiler builds -fsanitize=thread: cases 1-4
#      under TSan report no race (skipped otherwise).
#
# Negative control: C2422_STDLIB=<a src/stdlib tree, with its stdlib/ .tki
# tree at ../../stdlib> builds the probe against it.  With the tree at
# fddf326b (integrate/wave-ff-1223, before 127.598) cases 1-4 fail with
# another thread's line or size, and 5 reports the write-write race
# (csv_err_clear / csv_fail, clear_err / set_err).  Cases 2 and 4 could pass
# by luck on a run, as the glue reads the record just after the core wrote
# it.
#
# Story: 127.598
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2422_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2422_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2422: a std.csv / std.ocr failure belongs to the thread that failed (127.598)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csv.h"
#include "ocr.h"
#include "bytes_rt.h"
#include "tk_runtime.h"

int64_t tk_csv_readeropts_w(int64_t data, int64_t opts);
int64_t tk_csv_opts_w(int64_t delim, int64_t quote, int64_t encoding, int64_t bom, int64_t ragged, int64_t hasheader);
int64_t tk_csv_next_w(int64_t reader);
int64_t tk_csv_close_w(int64_t reader);
/* 127.646 gave every recognition an options argument; a control tree from
 * before it has none. */
#ifdef OCR_LANGUAGES_SIZE
int64_t tk_ocr_runsraw_w(int64_t px, int64_t width, int64_t height, int64_t channels, int64_t opts);
static int64_t g_opts[2] = { (int64_t)(intptr_t)"", 0 };
#  define GLUE_RAW(px, w, h, ch) tk_ocr_runsraw_w(px, w, h, ch, (int64_t)(intptr_t)g_opts)
#  define CORE_RAW(px, w, h, ch) ocr_recognize_raw(px, w, h, ch, NULL)
#else
int64_t tk_ocr_runsraw_w(int64_t px, int64_t width, int64_t height, int64_t channels);
#  define GLUE_RAW tk_ocr_runsraw_w
#  define CORE_RAW ocr_recognize_raw
#endif

#define NT    8
#define ITERS 1500

static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0;
static const char *g_mode;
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

static const char good[] = "x,y\n1,2\n3,4\n";

static void csv_core(int t, const char *data, size_t len, unsigned want) {
    char line[32]; snprintf(line, sizeof line, "line %u:", want);
    TkCsvOpts o; csv_opts_defaults(&o); o.delim = ",";
    for (int i = 0; i < ITERS; i++) {
        if (t & 1) { TkCsvDialect d; if (!csv_sniff(good, sizeof good - 1, &d)) bad(t, "good sniff failed", csv_lasterr()); }
        TkCsvReader *r = csv_reader_open(data, len, &o);
        if (!r) { bad(t, "open refused", csv_lasterr()); continue; }
        StrArray row; unsigned rows = 0;
        while ((row = csv_reader_next(r)).data) {
            for (uint64_t k = 0; k < row.len; k++) free((void *)row.data[k]);
            free((void *)row.data); rows++;
        }
        if (strcmp(csv_lasterrkind(), "ragged")) bad(t, "kind not ragged", csv_lasterrkind());
        if (csv_lasterrline() != want) bad(t, "line not this thread's", csv_lasterr());
        if (!strstr(csv_lasterr(), line)) bad(t, "message does not name this thread's line", csv_lasterr());
        if (rows != (unsigned)t + 1) {   /* the C reader returns the header row too */ char rc[32]; snprintf(rc, sizeof rc, "%u rows", rows); bad(t, "row count", rc); }
        csv_reader_free(r);
    }
}

static void csv_glue(int t, const char *data, size_t len, unsigned want) {
    char line[32]; snprintf(line, sizeof line, "line %u:", want);
    int64_t opts = tk_csv_opts_w((int64_t)(intptr_t)",", 0, 0, 0, 0, 1);
    for (int i = 0; i < ITERS; i++) {
        int64_t bytes = tk_bytes_pack((const uint8_t *)data, len);
        int64_t r = tk_csv_readeropts_w(bytes, opts);
        if (!r) { bad(t, "readeropts refused", ""); continue; }
        while (tk_csv_next_w(r)) { }
        int64_t *box = (int64_t *)(intptr_t)tk_current_error;
        if (!box) { bad(t, "no error raised", ""); tk_csv_close_w(r); continue; }
        const char *m = (const char *)(intptr_t)box[0];
        const char *k = (const char *)(intptr_t)box[2];
        if (!k || strcmp(k, "ragged")) bad(t, "box kind not ragged", k);
        if ((unsigned)box[1] != want) bad(t, "box line not this thread's", m);
        if (!m || !strstr(m, line)) bad(t, "box message does not name this thread's line", m);
        tk_csv_close_w(r);
    }
}

static void ocr_check(int t, TkOcrErr code, const char *msg, unsigned dim, int avail) {
    char sz[32]; snprintf(sz, sizeof sz, "image is %ux%u;", dim, dim);
    if (!avail) { if (code != OCR_ERR_NOENGINE) bad(t, "kind not noengine", msg); return; }
    if (code != OCR_ERR_TOOSMALL) bad(t, "kind not toosmall", msg);
    if (!msg || !strstr(msg, sz)) bad(t, "message does not name this thread's size", msg);
}

static void ocr_run(int t, int glue) {
    unsigned dim = 3 + (unsigned)t;
    uint8_t px[64] = {0};
    int avail = ocr_is_available();
    for (int i = 0; i < ITERS; i++) {
        if (t & 1) {
            if (glue) {
                (void)GLUE_RAW(tk_bytes_pack(px, dim * dim * 2), dim, dim, 2);
                int64_t *b = (int64_t *)(intptr_t)tk_current_error;
                if (!b || b[0] != (avail ? OCR_ERR_BADIMAGE : OCR_ERR_NOENGINE) - 1) bad(t, "channels=2 tag", b ? (const char *)(intptr_t)b[1] : "");
            } else if (!CORE_RAW(px, dim, dim, 2)) {
                if (ocr_lasterr_code() != (avail ? OCR_ERR_BADIMAGE : OCR_ERR_NOENGINE)) bad(t, "channels=2 kind", ocr_lasterr());
            }
        }
        if (glue) {
            (void)GLUE_RAW(tk_bytes_pack(px, dim * dim), dim, dim, 1);
            int64_t *b = (int64_t *)(intptr_t)tk_current_error;
            if (!b) { bad(t, "no error raised", ""); continue; }
            ocr_check(t, (TkOcrErr)(b[0] + 1), (const char *)(intptr_t)b[1], dim, avail);
        } else {
            TkOcrPage *p = CORE_RAW(px, dim, dim, 1);
            if (p) { bad(t, "tiny image recognised", ""); ocr_page_free(p); continue; }
            ocr_check(t, ocr_lasterr_code(), ocr_lasterr(), dim, avail);
        }
    }
}

static void *worker(void *arg) {
    int t = (int)(intptr_t)arg;
    char data[256]; size_t n = 0;
    n += (size_t)snprintf(data + n, sizeof data - n, "a,b\n");
    for (int i = 0; i < t; i++) n += (size_t)snprintf(data + n, sizeof data - n, "1,2\n");
    n += (size_t)snprintf(data + n, sizeof data - n, "9\n");
    wait_go();
    if      (!strcmp(g_mode, "csvcore")) csv_core(t, data, n, (unsigned)t + 2);
    else if (!strcmp(g_mode, "csvglue")) csv_glue(t, data, n, (unsigned)t + 2);
    else if (!strcmp(g_mode, "ocrcore")) ocr_run(t, 0);
    else                                 ocr_run(t, 1);
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    g_mode = argv[1];
    (void)ocr_is_available();   /* warm any one-time probe before the threads */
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

PCF=(-std=c99 -D_GNU_SOURCE -I"${S}")
PLINK="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects csv ocr -- "${PCF[@]}" 2>probe.ls)" || PLINK=""
PLS=(); while IFS= read -r l; do [ -n "$l" ] && PLS+=("$l"); done <<< "${PLINK}"
if [ -z "${PLINK}" ]; then
    fail "probe: stdlib link set failed"; sed 's/^/      | /' probe.ls | head -5
    echo "C2422: ${PASS} passed, ${FAIL} failed"; exit 1
fi
LFL="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags csv ocr 2>/dev/null)" || LFL=""
LF=(); while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${LFL}"
if ! "${CC}" "${PCF[@]}" -o probe probe.c "${PLS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >probe.cl 2>&1; then
    fail "probe: compile"; sed 's/^/      | /' probe.cl | head -10
    echo "C2422: ${PASS} passed, ${FAIL} failed"; exit 1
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

MODES=(csvcore csvglue ocrcore ocrglue)
n=0
for m in "${MODES[@]}"; do
    n=$((n + 1))
    label="${n} ${m}: each thread's failure is its own"
    if bounded 120 ./probe "${m}" > out.txt 2> err.txt; then pass "${label}"
    else fail "${label}: $(cat out.txt)"; sed 's/^/      | /' err.txt | head -4; fi
done

# 5: TSan, when this compiler can build it.
TS=(-std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1)
TSRC="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects csv ocr -- "${TS[@]}" 2>/dev/null)" || TSRC=""
TSS=(); while IFS= read -r l; do [ -n "$l" ] && TSS+=("$l"); done <<< "${TSRC}"
if [ -n "${TSRC}" ] && "${CC}" "${TS[@]}" -o probe_tsan probe.c "${TSS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >tsan.cl 2>&1; then
    tsok=1
    for m in "${MODES[@]}"; do
        if ! TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 300 ./probe_tsan "${m}" >/dev/null 2>"tsan_${m}.err" \
           || grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err"; then
            tsok=0
            fail "5 TSan (${m})"; grep -A8 "WARNING: ThreadSanitizer" "tsan_${m}.err" | sed 's/^/      | /' | head -12
            grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err" || sed 's/^/      | /' "tsan_${m}.err" | head -4
        fi
    done
    [ "${tsok}" -eq 1 ] && pass "5 csv and ocr, core and glue, under TSan: no race"
else
    echo "  SKIP: 5 TSan (this compiler does not build -fsanitize=thread here)"
fi

echo "------------------------------------------------------------"
echo "C2422: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
