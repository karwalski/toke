#!/usr/bin/env bash
# C2672_zip_xlsx_pdf_error_per_thread.sh -- a std.zip, std.xlsx or std.pdf
# failure is reported to the thread whose call failed (story 127.645, the
# 127.598 rule for std.csv and std.ocr; ADR-0017: `sc` tasks run on pool
# threads).
#
# THE DEFECT.  zip.c (g_zip_err / g_zip_kind), xlsx.c (g_xlsx_err /
# g_xlsx_kind) and pdf.c (s_errmsg / s_errkind) each kept one process-wide
# last-error record, which the glue read back to build the $err box; xlsx.c
# also copied zip's.  Two tasks failing at once raced on it, and one task's
# $err arm could bind the other's variant and message.
#
# THE FIX.  The records are thread-local, and are read in the same C frame as
# the call that set them.
#
# WHAT IS ASSERTED (a C probe; 8 pthreads in a loop, every run bounded).  Each
# thread opens one of two bad inputs, chosen by its number, and must get the
# kind and message that input gives when nothing else runs:
#   1-3. the C cores (pdf also by path, so that every thread's message is its
#        own); 4-6. the glue the compiler calls, reading the $err box;
#   7. optional, when the compiler builds -fsanitize=thread: 1-6 with no race.
#
# Negative control: C2672_STDLIB=<a tree at a48914e2>/src/stdlib -> 1-6 fail
# with another thread's failure (or an empty record another thread cleared)
# and 7 reports the write-write race for each.
#
# Story: 127.645
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2672_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2672_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2672: a std.zip / std.xlsx / std.pdf failure belongs to the thread that failed (127.645)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "zip.h"
#include "xlsx.h"
#include "pdf.h"
#include "bytes_rt.h"
#include "tk_runtime.h"

int64_t tk_zip_open_w(int64_t data);
int64_t tk_xlsx_open_w(int64_t data);
int64_t tk_pdf_open_w(int64_t data);

#define NT    8
#define ITERS 3000

typedef struct { int64_t kind; char msg[256]; } Fail;
typedef struct { uint8_t b[512]; size_t n; } Blob;

static Blob g_zip1;                 /* a zip whose entry name is refused */
static Blob g_zip2;                 /* a sound zip that is no workbook */
static const char *g_mode;
static Fail g_want[NT];
static int  g_bad[NT];
static char g_first[NT][600];
static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0;

static void slurp(const char *p, Blob *b) {
    FILE *f = fopen(p, "rb");
    if (!f) { perror(p); exit(2); }
    b->n = fread(b->b, 1, sizeof b->b, f); fclose(f);
}

static void put(Fail *f, int64_t kind, const char *msg) {
    f->kind = kind; snprintf(f->msg, sizeof f->msg, "%s", msg ? msg : "(null)");
}
static int64_t pdf_kind(const char *k) { return k ? (int64_t)k[0] * 256 + k[1] : 0; }

/* Thread t's failing call; 0 when it wrongly succeeds. */
static int attempt(int t, Fail *f) {
    static const uint8_t junk[] = "this is no container at all, just some text";
    static const uint8_t nopages[] = "%PDF-1.4\n1 0 obj\n<< /Type /Catalog >>\nendobj\ntrailer\n<< /Root 1 0 R >>\n";
    const int odd = t & 1;
    const int glue = !strncmp(g_mode, "glue", 4);
    const char *mod = g_mode + 4;
    const uint8_t *d = junk; size_t n = sizeof junk - 1;
    if (!strcmp(mod, "zip")  && odd) { d = g_zip1.b; n = g_zip1.n; }
    if (!strcmp(mod, "xlsx") && odd) { d = g_zip2.b; n = g_zip2.n; }
    if (!strcmp(mod, "pdf")  && odd) { d = nopages;  n = sizeof nopages - 1; }
    if (glue) {
        int64_t in = tk_bytes_pack(d, n);
        int64_t r = !strcmp(mod, "zip") ? tk_zip_open_w(in)
                  : !strcmp(mod, "xlsx") ? tk_xlsx_open_w(in) : tk_pdf_open_w(in);
        int64_t *box = (int64_t *)(intptr_t)tk_current_error;
        if (r || !box) return 0;
        put(f, box[0], (const char *)(intptr_t)box[1]);
        return 1;
    }
    if (!strcmp(mod, "zip")) {
        if (zip_open_mem(d, n)) return 0;
        put(f, zip_lasterr_kind(), zip_lasterr());
    } else if (!strcmp(mod, "xlsx")) {
        if (xlsx_open_mem(d, n)) return 0;
        put(f, xlsx_lasterr_kind(), xlsx_lasterr());
    } else {
        char path[64]; snprintf(path, sizeof path, "/nonexistent/thread%d.pdf", t);
        if (odd ? pdf_open_mem(d, n) != NULL : pdf_open_file(path) != NULL) return 0;
        put(f, pdf_kind(pdf_lasterr_kind()), pdf_lasterr());
    }
    return 1;
}

static void *worker(void *arg) {
    int t = (int)(intptr_t)arg;
    pthread_mutex_lock(&go_m);
    while (!go) pthread_cond_wait(&go_c, &go_m);
    pthread_mutex_unlock(&go_m);
    for (int i = 0; i < ITERS; i++) {
        Fail f = { -9, "accepted" };
        if (!attempt(t, &f) || f.kind != g_want[t].kind || strcmp(f.msg, g_want[t].msg))
            if (!g_bad[t]++) snprintf(g_first[t], sizeof g_first[t], "got \"%s\", want \"%s\"", f.msg, g_want[t].msg);
    }
    return NULL;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    g_mode = argv[1]; slurp(argv[2], &g_zip1); slurp(argv[3], &g_zip2);
    for (int t = 0; t < NT; t++)
        if (!attempt(t, &g_want[t])) { fprintf(stderr, "thread %d's input was accepted\n", t); return 2; }
    if (!strcmp(g_want[0].msg, g_want[1].msg)) { fprintf(stderr, "both inputs fail alike: %s\n", g_want[0].msg); return 2; }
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
python3 - <<'PY'
import zipfile
with zipfile.ZipFile("bad.zip", "w") as z: z.writestr("../up.txt", "x")
with zipfile.ZipFile("plain.zip", "w") as z: z.writestr("a.txt", "x")
PY

# build <out> <cflags...>
build() {
    local out="$1"; shift
    local set flg l; local OBJ=() LF=()
    set="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
           --objects zip xlsx pdf -- "$@" 2>"${out}.ls")" || return 1
    while IFS= read -r l; do [ -n "$l" ] && OBJ+=("$l"); done <<< "${set}"
    flg="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags zip xlsx pdf 2>/dev/null)" || flg=""
    while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${flg}"
    "${CC}" "$@" -o "${out}" probe.c "${OBJ[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm > "${out}.cc" 2>&1
}
# bounded <secs> <cmd...>: run, kill after secs (rc 137 when killed)
bounded() {
    local secs="$1"; shift
    "$@" & local pid=$!
    ( sleep "${secs}"; kill -9 "${pid}" 2>/dev/null ) & local wd=$!
    wait "${pid}"; local rc=$?
    kill "${wd}" 2>/dev/null; wait "${wd}" 2>/dev/null
    return "${rc}"
}

if ! build "${WORK}/probe" -std=c99 -D_GNU_SOURCE -I"${S}"; then
    fail "probe: build"; cat probe.ls probe.cc 2>/dev/null | sed 's/^/      | /' | head -10
    echo "C2672: ${PASS} passed, ${FAIL} failed"; exit 1
fi
MODES=(corezip corexlsx corepdf gluezip gluexlsx gluepdf)
n=0
for m in "${MODES[@]}"; do
    n=$((n + 1))
    label="${n} ${m}: each thread's failure is its own"
    if bounded 240 ./probe "${m}" bad.zip plain.zip > out.txt 2> err.txt; then pass "${label}"
    else fail "${label}: $(cat out.txt)"; sed 's/^/      | /' err.txt | cut -c1-260 | head -4; fi
done

if build "${WORK}/probe_tsan" -std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1; then
    tsok=1
    for m in "${MODES[@]}"; do
        if ! TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 600 ./probe_tsan "${m}" bad.zip plain.zip >/dev/null 2>"tsan_${m}.err" \
           || grep -q "WARNING: ThreadSanitizer" "tsan_${m}.err"; then
            tsok=0
            fail "7 TSan (${m})"; sed 's/^/      | /' "tsan_${m}.err" | head -8
        fi
    done
    [ "${tsok}" -eq 1 ] && pass "7 zip, xlsx and pdf, core and glue, under TSan: no race"
else
    echo "  SKIP: 7 TSan (this compiler does not build -fsanitize=thread here)"
fi
echo "------------------------------------------------------------"
echo "C2672: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
