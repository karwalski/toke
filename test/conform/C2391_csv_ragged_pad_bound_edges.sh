#!/usr/bin/env bash
# C2391_csv_ragged_pad_bound_edges.sh — the exact edges of opts.ragged "pad"'s
# bound, in C (story 127.578; C2390 drives it from toke).
#
# The bound: over a reader's life "pad" may add at most 1 Mi + 8 empty fields
# per input byte, and never more than 32 Mi.  The row that would pass it is
# refused — csv_reader_next returns no row, csv_lasterrkind() is "toolarge",
# csv_lasterrline() the row's line, and the reader ends.
#
# WHAT THIS CHECKS (driver built twice: under ASan+UBSan for the edges, and
# plain -O2 for the ceiling, which pads 32 Mi fields and is slow under ASan):
#   1. boundary: a document whose padding is EXACTLY the bound reads to eof,
#      every short row padded to the width with "" fields; the same document
#      with one more field to pad (the last row's two one-byte fields made
#      one two-byte field: same input length) refuses that last row with
#      "toolarge" on its line, after every earlier row was returned whole,
#      and the reader is at its end (a further read is still "toolarge");
#   2. the ceiling: an 8.4 MB input, whose 8-per-byte part (~68 Mi fields)
#      is over the ceiling, pads exactly 32 Mi fields and refuses the next
#      row; RSS stays bounded (each row is freed as it is read);
#   3. the bound is per reader: two readers over the same bytes each pad up
#      to it;
#   4. the lax csv_reader_new and the "report" policy pad nothing and are
#      unchanged.
#
# Negative control: C2391_STDLIB=<dir> with main 09fa1acf's src/stdlib (pre-
# 127.578): 5 passed, 5 failed -- the over-by-one document reads to eof, and the
# ceiling input pads every row until the -O2 driver's hang guard kills it.
#
# Story: 127.578
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
CC="${CC:-cc}"
S="${C2391_STDLIB:-${REPO_ROOT}/src/stdlib}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2391_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

echo "C2391: csv opts.ragged \"pad\" bound edges (127.578)"
echo "----------------------------------------------------"

cat > "${WORK}/t.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "csv.h"

#define FLOOR ((unsigned long long)1 << 20)
#define RATIO 8ULL
#define CEIL  ((unsigned long long)1 << 25)
static int bad = 0;
static void ok(int c, const char *what) { printf("%s %s\n", c ? "OK" : "BAD", what); if (!c) bad++; }
static unsigned long long bound(unsigned long long l) { unsigned long long b = FLOOR + RATIO * l; return b > CEIL ? CEIL : b; }
static long rss_kib(void) {
    struct rusage u; getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (long)(u.ru_maxrss / 1024);
#else
    return (long)u.ru_maxrss;
#endif
}
static void free_row(StrArray a) {
    for (uint64_t i = 0; i < a.len; i++) free((void *)a.data[i]);
    free((void *)a.data);
}
static TkCsvReader *open_pad(const char *d, size_t n, const char *policy) {
    TkCsvOpts o; csv_opts_defaults(&o); o.delim = ","; o.ragged = policy;
    return csv_reader_open(d, n, &o);
}

/* K one-letter columns; R rows "x"; a last row of j one-byte fields, or (over)
 * the same bytes as j-1 fields.  Input L = 2K + 2R + 2j.
 * Padded P = R(K-1) + (K-j), one more when over. */
static char *edge_doc(int K, unsigned long long R, int j, int over, size_t *len) {
    size_t L = (size_t)(2 * K) + 2 * R + 2 * (size_t)j;
    char *d = malloc(L + 1), *q = d;
    for (int k = 0; k < K; k++) { *q++ = 'a'; *q++ = (k == K - 1) ? '\n' : ','; }
    for (unsigned long long r = 0; r < R; r++) { *q++ = 'x'; *q++ = '\n'; }
    for (int i = 0; i < j; i++) { *q++ = 'x'; *q++ = (i == j - 1) ? '\n' : ','; }
    if (over) q[-2 * j + 1] = 'x';   /* first ',' of the last row -> 'x' */
    *q = 0; *len = L;
    return d;
}

static void edges(void) {
    const int K = 2000;
    unsigned long long R = 0; int J = 0;
    for (unsigned long long r = 1; r < 10000 && !R; r++)
        for (int j = 2; j < K; j++) {
            unsigned long long L = 2ULL * K + 2 * r + 2ULL * j;
            if (r * (K - 1) + (unsigned long long)(K - j) == bound(L)) { R = r; J = j; break; }
        }
    ok(R > 0, "found a document whose padding is exactly the bound");
    if (!R) return;
    for (int over = 0; over <= 1; over++) {
        size_t n; char *d = edge_doc(K, R, J, over, &n);
        TkCsvReader *r = open_pad(d, n, "pad");
        unsigned long long rows = 0, padded = 0; int whole = 1;
        for (;;) {
            StrArray a = csv_reader_next(r);
            if (!a.data) break;
            if (a.len != (uint64_t)K) whole = 0;
            if (rows > 0) {   /* data row: its own fields "x", then "" */
                uint64_t own = rows <= R ? 1 : (uint64_t)J;
                for (uint64_t i = 0; i < a.len; i++)
                    if (strcmp(a.data[i], i < own ? "x" : "")) whole = 0;
                padded += K - own;
            }
            rows++;
            free_row(a);
        }
        const char *kind = csv_lasterrkind();
        if (!over) {
            ok(!strcmp(kind, "eof") && rows == R + 2 && whole && padded == bound(n),
               "padding exactly the bound: every row, padded to the width, then eof");
        } else {
            ok(!strcmp(kind, "toolarge") && rows == R + 1 && whole,
               "one field over the bound: the earlier rows whole, the last row refused \"toolarge\"");
            ok(csv_lasterrline() == R + 2, "the refusal names the last row's line");
            ok(strstr(csv_lasterr(), "1 Mi + 8 per input byte, at most 32 Mi") != NULL,
               "the refusal carries the documented bound");
            ok(csv_reader_at_end(r), "the reader is at its end after the refusal");
            StrArray again = csv_reader_next(r);
            ok(!again.data && !strcmp(csv_lasterrkind(), "toolarge"),
               "a read past the refusal still answers \"toolarge\"");
        }
        csv_reader_free(r); free(d);
    }
}

/* 100,000 columns; rows "x": each pads 99,999.  8.4 MB of input makes the
 * ratio part ~68 Mi, so the 32 Mi ceiling decides: 335 rows pad
 * 33,499,665 <= 33,554,432 and row 336 would not fit. */
static void ceiling(void) {
    const int K = 100000; size_t R = 4100000;
    size_t L = 2 * (size_t)K + 2 * R;
    char *d = malloc(L + 1), *q = d;
    for (int k = 0; k < K; k++) { *q++ = 'a'; *q++ = (k == K - 1) ? '\n' : ','; }
    for (size_t r = 0; r < R; r++) { *q++ = 'x'; *q++ = '\n'; }
    *q = 0;
    ok(FLOOR + RATIO * L > CEIL, "ceiling input: its 8-per-byte part is over 32 Mi");
    long before = rss_kib();
    TkCsvReader *r = open_pad(d, L, "pad");
    unsigned long long rows = 0;
    for (;;) { StrArray a = csv_reader_next(r); if (!a.data) break; rows++; free_row(a); }
    long grew = rss_kib() - before;
    unsigned long long fit = CEIL / (K - 1);
    ok(!strcmp(csv_lasterrkind(), "toolarge") && rows == 1 + fit && csv_lasterrline() == 2 + fit,
       "ceiling input: pads 32 Mi fields at most, then \"toolarge\"");
    printf("NOTE ceiling input: %zu bytes, %llu rows read, max RSS grew %ld KiB\n", L, rows, grew);
    ok(grew < 128 * 1024, "ceiling input: RSS growth < 128 MiB (the input copy and one row)");
    csv_reader_free(r);

    /* 3. per reader: a second reader over the same bytes pads as far */
    r = open_pad(d, L, "pad");
    rows = 0;
    for (;;) { StrArray a = csv_reader_next(r); if (!a.data) break; rows++; free_row(a); }
    ok(rows == 1 + fit && !strcmp(csv_lasterrkind(), "toolarge"),
       "a second reader over the same bytes has its own bound");
    csv_reader_free(r);
    free(d);
}

static void others(void) {
    const char *d = "a,b,c\nx\ny,z\n";
    TkCsvReader *r = open_pad(d, strlen(d), "report");
    int n = 0, two = 0;
    for (;;) { StrArray a = csv_reader_next(r); if (!a.data) break; if (n == 2 && a.len == 2) two = 1; n++; free_row(a); }
    ok(n == 3 && two && !strcmp(csv_lasterrkind(), "eof") && csv_reader_ragged_count(r) == 2,
       "\"report\": rows as they stand, two reported, eof");
    csv_reader_free(r);
    r = csv_reader_new(d, strlen(d));
    n = 0; int one = 0;
    for (;;) { StrArray a = csv_reader_next(r); if (!a.data) break; if (n == 1 && a.len == 1) one = 1; n++; free_row(a); }
    ok(n == 3 && one, "lax csv_reader_new: nothing padded (unchanged)");
    csv_reader_free(r);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "ceiling")) { ceiling(); return bad ? 1 : 0; }
    edges();
    others();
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

build() {  # $1 out, rest: flags
    local out="$1"; shift
    local LINKSET LINK=()
    LINKSET="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --cc "${CC}" \
            --objects csv -- "$@")" || return 1
    while IFS= read -r l; do LINK+=("$l"); done <<< "${LINKSET}"
    "${CC}" "$@" -o "${out}" "${WORK}/t.c" "${LINK[@]}" -lm -lpthread > "${out}.cc" 2>&1
}
SAN=(-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
export ASAN_OPTIONS="detect_leaks=0:abort_on_error=0"
if ! (cd "${WORK}" && mkdir -p san && cd san && build "${WORK}/t_san" -std=c99 -D_GNU_SOURCE -g -O1 "${SAN[@]}" -iquote "${S}" -I"${S}"); then
    fail "build (ASan): $(grep -a -m3 -E 'error' "${WORK}/t_san.cc" 2>/dev/null | head -c 400)"
else
    tk_run "${WORK}/t_san" > "${WORK}/san.out" 2>&1; rc=$?
    report "" < "${WORK}/san.out"
    if [ "${rc}" -ne 0 ] && ! grep -a -q '^BAD ' "${WORK}/san.out"; then
        fail "ASan driver exit $(tk_rc "${rc}") -- $(grep -a -m1 -E 'ERROR: AddressSanitizer|runtime error' "${WORK}/san.out" | head -c 300)"
    fi
fi
if ! (cd "${WORK}" && mkdir -p plain && cd plain && build "${WORK}/t_plain" -std=c99 -D_GNU_SOURCE -O2 -iquote "${S}" -I"${S}"); then
    fail "build (-O2): $(grep -a -m3 -E 'error' "${WORK}/t_plain.cc" 2>/dev/null | head -c 400)"
else
    tk_run "${WORK}/t_plain" ceiling > "${WORK}/plain.out" 2>&1; rc=$?
    report "-O2: " < "${WORK}/plain.out"
    if [ "${rc}" -ne 0 ] && ! grep -a -q '^BAD ' "${WORK}/plain.out"; then
        fail "-O2 driver exit $(tk_rc "${rc}")"
    fi
fi

echo "----------------------------------------------------"
echo "C2391: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ] && [ "${PASS}" -gt 0 ]
