#!/usr/bin/env bash
# C2341_toon_tojson_bound_edges.sh — the exact edges of toon_to_json's output
# bound, in C (story 127.546; C2340 drives toon.tojson from toke).
#
# The bound: the JSON may be at most 1 MiB + 64 bytes per input byte, and never
# more than 256 MiB.  Past it toon_to_json_r returns TOON_ERR_TOOLARGE (the
# $toolarge variant) with no document and toon_to_json returns NULL — never a
# truncated document.
#
# WHAT THIS CHECKS (driver built twice: under ASan+UBSan for the edges, and
# plain -O2 for the memory figures, which ASan would inflate):
#   1. boundary: a document whose JSON is EXACTLY the bound converts, and its
#      length is the bound; the same document with one value byte changed to
#      '"' (one more JSON byte, same input length) is refused;
#   2. the ceiling: an 8.4 MB sparse table whose JSON (~336 MB) is under the
#      64x ratio (~538 MB) but over 256 MiB is refused, and refused before the
#      output is allocated (max RSS growth < 32 MiB);
#   3. the 65,517-byte fields x rows input: refused in well under a second of
#      CPU, max RSS growth < 32 MiB (2.1 GB before 127.546);
#   4. toon_to_json_r's error carries TOON_ERR_TOOLARGE and the documented
#      message; a malformed header still gives "[]" and is not an error.
#
# Negative control: C2341_STDLIB=<dir> with main's pre-127.546 toon.c/toon.h
# does not build (no toon_to_json_r / TOON_ERR_TOOLARGE).
#
# Story: 127.546
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
CC="${CC:-cc}"
S="${C2341_STDLIB:-${REPO_ROOT}/src/stdlib}"
ART="${REPO_ROOT}/test/fuzz/corpus-adversarial/toon_tojson_fields_x_rows_127546.toon"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2341_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -f "${ART}" ]; then echo "FAIL: adversarial input missing: ${ART}"; exit 1; fi

echo "C2341: toon_to_json output bound edges (127.546)"
echo "-------------------------------------------------"

cat > "${WORK}/t.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include "toon.h"

#define FLOOR ((size_t)1 << 20)
#define RATIO 64
#define CEIL  ((size_t)1 << 28)
static const char *MSG = "toon.tojson: the JSON would exceed the output bound "
                         "(1 MiB + 64 bytes per input byte, at most 256 MiB)";
static int bad = 0;
static void ok(int c, const char *what) { printf("%s %s\n", c ? "OK" : "BAD", what); if (!c) bad++; }
static size_t bound(size_t l) { size_t b = FLOOR + RATIO * l; return b > CEIL ? CEIL : b; }
/* max RSS in KiB (ru_maxrss is bytes on macOS, KiB elsewhere) */
static long rss_kib(void) {
    struct rusage u; getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (long)(u.ru_maxrss / 1024);
#else
    return (long)u.ru_maxrss;
#endif
}
static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1); if (!b) { fclose(f); return NULL; }
    size_t got = fread(b, 1, (size_t)n, f); b[got] = 0; fclose(f); return b;
}

/* K one-letter fields; R rows "x"; the last row's first value is "x" + p 'y'.
 * Input  L = (2K + 3) + 2R + p.   JSON O = 1 + R(7K + 3) + p. */
static char *edge_doc(int K, size_t R, size_t p) {
    size_t L = (size_t)(2 * K + 3) + 2 * R + p;
    char *d = malloc(L + 1), *q = d;
    *q++ = '{';
    for (int k = 0; k < K; k++) { if (k) *q++ = ','; *q++ = 'a'; }
    *q++ = '}'; *q++ = ':'; *q++ = '\n';
    for (size_t r = 0; r < R; r++) {
        *q++ = 'x';
        if (r == R - 1) { memset(q, 'y', p); q += p; }
        *q++ = '\n';
    }
    *q = 0;
    return d;
}

static void edges(void) {
    const int K = 100;
    /* find R, p >= 1 with O == bound(L): O - bound = R*575 - 1061567 - 63p */
    size_t R = 0, p = 0;
    for (size_t r = 1; r < 100000; r++) {
        long long d = (long long)r * (7 * K + 3) + 1
                    - (long long)FLOOR - RATIO * (long long)(2 * K + 3 + 2 * r);
        if (d >= 63 && d % 63 == 0) { R = r; p = (size_t)(d / 63); break; }
    }
    char *a = edge_doc(K, R, p);
    size_t L = strlen(a), O = 1 + R * (7 * K + 3) + p;
    ok(O == bound(L), "edge document's JSON is exactly the bound (arithmetic)");
    StrToonResult r = toon_to_json_r(a);
    ok(!r.is_err && r.ok && strlen(r.ok) == bound(L),
       "JSON exactly at the bound converts, length == 1 MiB + 64 x input");
    a[L - 2] = '"';               /* last 'y' -> '"': one more JSON byte */
    r = toon_to_json_r(a);
    ok(r.is_err && r.err.kind == TOON_ERR_TOOLARGE && r.err.msg && !strcmp(r.err.msg, MSG),
       "one byte over the bound: TOON_ERR_TOOLARGE with the documented message");
    ok(toon_to_json(a) == NULL, "one byte over the bound: toon_to_json returns NULL");
    free(a);
}

static void misc(void) {
    StrToonResult r = toon_to_json_r("no header here\n");
    ok(!r.is_err && r.ok && !strcmp(r.ok, "[]"), "malformed header: \"[]\", not an error (unchanged)");
    r = toon_to_json_r("data[2]{id,name}:\n1|Alice\n2|Bob\n");
    ok(!r.is_err && r.ok && !strcmp(r.ok, "[{\"id\":1,\"name\":\"Alice\"},{\"id\":2,\"name\":\"Bob\"}]"),
       "documented example converts");
}

/* 40 fields of 34-byte names, rows of 39 '|': ratio ~41 (under 64x), but
 * 8.4 MB of input makes ~336 MB of JSON, over the 256 MiB ceiling. */
static void ceiling(int mem) {
    size_t rows = 210000;
    size_t L = 40 * 35 + 3 + rows * 40;
    char *d = malloc(L + 1), *q = d;
    *q++ = '{';
    for (int k = 0; k < 40; k++) { if (k) *q++ = ','; q += sprintf(q, "f%02d", k); memset(q, 'x', 31); q += 31; }
    *q++ = '}'; *q++ = ':'; *q++ = '\n';
    for (size_t r = 0; r < rows; r++) { memset(q, '|', 39); q += 39; *q++ = '\n'; }
    *q = 0;
    L = strlen(d);
    long before = rss_kib();
    StrToonResult r = toon_to_json_r(d);
    long grew = rss_kib() - before;
    ok(FLOOR + RATIO * L > CEIL, "ceiling input: under the 64x ratio part of the bound");
    ok(r.is_err && r.err.kind == TOON_ERR_TOOLARGE, "ceiling input (~336 MB of JSON): refused by the 256 MiB ceiling");
    if (mem) {
        printf("NOTE ceiling input: %zu bytes, max RSS grew %ld KiB\n", L, grew);
        ok(grew < 32 * 1024, "ceiling input: refused before the output is allocated (RSS growth < 32 MiB)");
    }
    free(d);
}

static void attack(const char *path, int mem) {
    char *a = slurp(path);
    if (!a) { ok(0, "read the adversarial input"); return; }
    long before = rss_kib();
    clock_t c0 = clock();
    StrToonResult r = toon_to_json_r(a);
    double cpu = (double)(clock() - c0) / CLOCKS_PER_SEC;
    long grew = rss_kib() - before;
    ok(r.is_err && r.err.kind == TOON_ERR_TOOLARGE, "65,517-byte fields x rows input: TOON_ERR_TOOLARGE");
    if (mem) {
        printf("NOTE 65,517-byte input: %.3f s CPU, max RSS grew %ld KiB\n", cpu, grew);
        ok(grew < 32 * 1024, "65,517-byte input: max RSS growth < 32 MiB (2.1 GB before 127.546)");
        ok(cpu < 2.0, "65,517-byte input: under 2 s of CPU (14 s wall before 127.546)");
    }
    free(a);
}

int main(int argc, char **argv) {
    int mem = argc > 2 && !strcmp(argv[2], "mem");
    if (!mem) { edges(); misc(); }
    attack(argv[1], mem);
    ceiling(mem);
    return bad ? 1 : 0;
}
C

report() {
    while IFS= read -r line; do
        case "${line}" in
            "OK "*)   pass "$1${line#OK }" ;;
            "BAD "*)  fail "$1${line#BAD }" ;;
            "NOTE "*) echo "  NOTE: ${line#NOTE }" ;;
            *)        echo "  ${line}" ;;
        esac
    done
}

# 127.295: toon.c's results are sealed strings (str.c's string heap), so the
# driver takes std.toon's link set from stdlib_link_set.sh as objects.
build() {  # $1 out, rest: flags
    local out="$1"; shift
    local LINKSET LINK=()
    LINKSET="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --cc "${CC}" \
            --objects toon -- "$@")" || return 1
    while IFS= read -r l; do LINK+=("$l"); done <<< "${LINKSET}"
    "${CC}" "$@" -o "${out}" "${WORK}/t.c" "${LINK[@]}" -lm -lpthread > "${out}.cc" 2>&1
}
SAN=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0"
if ! (cd "${WORK}" && mkdir -p san && cd san && build "${WORK}/t_san" -std=c99 -D_GNU_SOURCE -g -O1 "${SAN[@]}" -iquote "${S}" -I"${S}"); then
    fail "build (ASan): $(grep -a -m3 -E 'error' "${WORK}/t_san.cc" 2>/dev/null | head -c 400)"
else
    tk_run "${WORK}/t_san" "${ART}" > "${WORK}/san.out" 2>&1; rc=$?
    report "" < "${WORK}/san.out"
    if [ "${rc}" -ne 0 ] && ! grep -a -q '^BAD ' "${WORK}/san.out"; then
        fail "ASan driver exit $(tk_rc "${rc}") -- $(grep -a -m1 -E 'ERROR: AddressSanitizer|runtime error' "${WORK}/san.out" | head -c 300)"
    fi
fi
if ! (cd "${WORK}" && mkdir -p plain && cd plain && build "${WORK}/t_plain" -std=c99 -D_GNU_SOURCE -O2 -iquote "${S}" -I"${S}"); then
    fail "build (-O2): $(grep -a -m3 -E 'error' "${WORK}/t_plain.cc" 2>/dev/null | head -c 400)"
else
    tk_run "${WORK}/t_plain" "${ART}" mem > "${WORK}/plain.out" 2>&1; rc=$?
    report "-O2: " < "${WORK}/plain.out"
    if [ "${rc}" -ne 0 ] && ! grep -a -q '^BAD ' "${WORK}/plain.out"; then
        fail "-O2 driver exit $(tk_rc "${rc}")"
    fi
fi

echo "-------------------------------------------------"
echo "C2341: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ] && [ "${PASS}" -gt 0 ]
