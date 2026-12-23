#!/usr/bin/env bash
# C2361_yaml_fromjson_bound_edges.sh -- the exact edges of yaml_from_json's
# output bound and depth limit, in C (story 127.577; C2360 drives
# yaml.fromjson from toke).
#
# The bound: the YAML may be at most 1 MiB + 64 bytes per input byte, and never
# more than 256 MiB, and no value may be nested more than 256 levels deep.
# Past either yaml_from_json_r returns YAML_ERR_TOOLARGE (the $toolarge
# variant) with no document and yaml_from_json returns NULL -- never a
# truncated document.
#
# WHAT THIS CHECKS (driver built twice: under ASan+UBSan for the edges, and
# plain -O2 for the memory figures, which ASan would inflate):
#   1. boundary: a document whose YAML is EXACTLY the bound converts, and its
#      length is the bound; the same document with one element `"x" ` changed
#      to `"xy"` (one more YAML byte, same input length) is refused;
#   2. the depth limit: 256 nested arrays convert, 257 are refused with the
#      depth message (and so is 257 levels of objects); 127.600: an empty
#      innermost level counts, so 256 nested arrays around nothing convert
#      and 257 are refused (they converted before), with the offset of the
#      257th '[';
#   3. the ceiling: a 4.5 MB array of one-byte elements 60 deep, whose YAML
#      (~275 MB, ratio ~61) is under the 64x ratio but over 256 MiB, is
#      refused, and refused before the output is allocated (max RSS growth
#      < 32 MiB);
#   4. the 60,511-byte amplification input: refused in well under a second of
#      CPU, max RSS growth < 32 MiB (15.5 MB of YAML before 127.577);
#   5. a NULL input gives "" (unchanged); 127.600: input that is not JSON is
#      YAML_ERR_PARSE with no document and the offset of the first byte that
#      is not JSON (`[1@]` -> byte 2; it returned "- 1\n- " before), also for
#      trailing bytes, a trailing comma, a raw control character in a string
#      and a bad escape; RFC 8259 forms that are JSON still convert.
#
# Negative control: C2361_STDLIB=<dir> with main's pre-127.577 yaml.c/yaml.h
# does not build (no yaml_from_json_r / YAML_ERR_TOOLARGE).
#
# Story: 127.577, 127.600
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
CC="${CC:-cc}"
S="${C2361_STDLIB:-${REPO_ROOT}/src/stdlib}"
ART="${REPO_ROOT}/test/fuzz/corpus-adversarial/yaml_fromjson_indent_amplification_127577.json"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2361_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -f "${ART}" ]; then echo "FAIL: adversarial input missing: ${ART}"; exit 1; fi

echo "C2361: yaml_from_json output bound edges and strictness (127.577, 127.600)"
echo "---------------------------------------------------"

cat > "${WORK}/t.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include "yaml.h"

#define FLOOR ((size_t)1 << 20)
#define RATIO 64
#define CEIL  ((size_t)1 << 28)
static const char *MSG = "yaml.fromjson: the YAML would exceed the output bound "
                         "(1 MiB + 64 bytes per input byte, at most 256 MiB)";
static const char *DMSG = "yaml.fromjson: the JSON nests more than 256 levels deep";
static int bad = 0;
static void ok(int c, const char *what) { printf("%s %s\n", c ? "OK" : "BAD", what); if (!c) bad++; }
static size_t bound(size_t l) { size_t b = FLOOR + RATIO * l; return b > CEIL ? CEIL : b; }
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

/* D nested arrays around K string elements, the first s of them `"xy"` and
 * the rest `"x" ` (4 bytes either way), then W trailing spaces.
 *   Input  L = 2D + 5K - 1 + W
 *   YAML   O = 3(D-1) + (D-1)(D-2) + K(2D+2) + s - 1
 * (the outer D-1 levels write "\n", 2k spaces and "- " each; an element
 * D deep writes "\n", 2(D-1) spaces, "- " and its text; the leading
 * newline is trimmed). */
#define D 200
#define K 20000
static char *edge_doc(size_t s, size_t W) {
    size_t L = 2 * D + 5 * (size_t)K - 1 + W;
    char *d = malloc(L + 1), *q = d;
    memset(q, '[', D); q += D;
    for (size_t k = 0; k < K; k++) {
        if (k) *q++ = ',';
        memcpy(q, k < s ? "\"xy\"" : "\"x\" ", 4); q += 4;
    }
    memset(q, ']', D); q += D;
    memset(q, ' ', W); q += W;
    *q = 0;
    return d;
}

static void edges(void) {
    size_t O0 = 3 * (D - 1) + (size_t)(D - 1) * (D - 2) + (size_t)K * (2 * D + 2) - 1;
    size_t L0 = 2 * D + 5 * (size_t)K - 1;
    /* W spaces raise the bound by 64 each; s swaps raise the YAML by 1 each */
    size_t over = O0 - (FLOOR + RATIO * L0);
    size_t W = (over + RATIO - 1) / RATIO;
    size_t s = FLOOR + RATIO * (L0 + W) - O0;
    char *a = edge_doc(s, W);
    size_t L = strlen(a), O = O0 + s;
    ok(O0 > FLOOR + RATIO * L0 && s < RATIO && O == bound(L),
       "edge document's YAML is exactly the bound (arithmetic)");
    StrYamlResult r = yaml_from_json_r(a);
    ok(!r.is_err && r.ok && strlen(r.ok) == bound(L),
       "YAML exactly at the bound converts, length == 1 MiB + 64 x input");
    free(a);
    a = edge_doc(s + 1, W);
    ok(strlen(a) == L, "one-byte-over document: same input length");
    r = yaml_from_json_r(a);
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !r.ok && r.err.msg && !strcmp(r.err.msg, MSG),
       "one byte over the bound: YAML_ERR_TOOLARGE with the documented message, no document");
    ok(yaml_from_json(a) == NULL, "one byte over the bound: yaml_from_json returns NULL");
    free(a);
}

static char *nest(int d, char open, const char *mid, char close) {
    size_t m = strlen(mid), per = open == '{' ? 5 : 1;
    char *s = malloc(d * (per + 1) + m + 1), *q = s;
    for (int i = 0; i < d; i++) { if (open == '{') { memcpy(q, "{\"k\":", 5); q += 5; } else *q++ = open; }
    memcpy(q, mid, m); q += m;
    for (int i = 0; i < d; i++) *q++ = close;
    *q = 0;
    return s;
}

static void depth(void) {
    char *a = nest(256, '[', "1", ']');
    StrYamlResult r = yaml_from_json_r(a);
    /* edge_doc's formula with D = 256, K = 1 and a one-byte element */
    ok(!r.is_err && r.ok && strlen(r.ok) == (size_t)(3 * 255 + 255 * 254 + (2 * 256 + 1) + 1 - 1),
       "256 nested arrays convert (the whole document)");
    free(a);
    a = nest(257, '[', "1", ']');
    r = yaml_from_json_r(a);
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !r.ok && !strcmp(r.err.msg, DMSG),
       "257 nested arrays: YAML_ERR_TOOLARGE with the depth message");
    free(a);
    a = nest(257, '{', "1", '}');
    r = yaml_from_json_r(a);
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !strcmp(r.err.msg, DMSG),
       "257 nested objects: YAML_ERR_TOOLARGE with the depth message");
    free(a);
    /* 127.600: the empty innermost level counts */
    a = nest(256, '[', "", ']');
    r = yaml_from_json_r(a);
    ok(!r.is_err && r.ok && strlen(r.ok) == (size_t)(3 * 255 + 255 * 254 + 2 - 1),
       "256 nested arrays around nothing convert (innermost `[]`)");
    free(a);
    a = nest(257, '[', "", ']');
    size_t at = 0;
    r = yaml_from_json_at(a, &at);
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !r.ok && !strcmp(r.err.msg, DMSG)
       && at == 256,
       "257 nested arrays around nothing: refused at byte 256 (converted before 127.600)");
    free(a);
}

/* 127.600: not JSON -> YAML_ERR_PARSE, no document, the offset and why. */
static void notjson(const char *in, size_t want_at, const char *why) {
    char what[160];
    size_t at = 99999;
    StrYamlResult r = yaml_from_json_at(in, &at);
    char want[160];
    snprintf(want, sizeof want, "yaml.fromjson: not valid JSON: %s", why);
    snprintf(what, sizeof what, "not JSON %s: YAML_ERR_PARSE at byte %zu, '%s'", in, want_at, why);
    for (char *q = what; *q; q++) if ((unsigned char)*q < 0x20) *q = '?';
    ok(r.is_err && r.err.kind == YAML_ERR_PARSE && !r.ok && r.err.msg
       && !strcmp(r.err.msg, want) && at == want_at, what);
    if (!(r.is_err && at == want_at))
        printf("NOTE   got is_err=%d at=%zu msg=%s\n", r.is_err, at, r.err.msg ? r.err.msg : "-");
    ok(yaml_from_json(in) == NULL, "  ... and yaml_from_json returns NULL");
}

static void good(const char *in, const char *want) {
    char what[160];
    StrYamlResult r = yaml_from_json_r(in);
    snprintf(what, sizeof what, "JSON %s converts", in);
    for (char *q = what; *q; q++) if ((unsigned char)*q < 0x20) *q = '?';
    ok(!r.is_err && r.ok && !strcmp(r.ok, want), what);
}

static void strict(void) {
    notjson("[1@]", 2, "expected ',' or ']'");
    notjson("", 0, "empty input");
    notjson("  ", 2, "empty input");
    notjson("[1,2,]", 5, "expected a value");
    notjson("{\"a\":1,}", 7, "expected a string key");
    notjson("{\"a\" 1}", 5, "expected ':' after a key");
    notjson("{\"a\":1} x", 8, "unexpected bytes after the value");
    notjson("[1] [2]", 4, "unexpected bytes after the value");
    notjson("01", 1, "unexpected bytes after the value");
    notjson("1.", 2, "expected a digit after '.' in a number");
    notjson("1e", 2, "expected a digit in a number's exponent");
    notjson("-", 1, "expected a digit in a number");
    notjson("[tru]", 1, "expected true, false or null");
    notjson("\"a\nb\"", 2, "control character in a string");
    notjson("\"a\\qb\"", 2, "invalid escape in a string");
    notjson("\"\\u12\"", 1, "\\u needs four hex digits");
    notjson("\"abc", 4, "unterminated string");
    notjson("[1", 2, "expected ',' or ']'");
    notjson("{'a':1}", 1, "expected a string key");
    good("  42 \n", "42");
    good("\"x\\u00e9\\n\"", "\"x\xc3\xa9\\n\"");   /* 127.640: escapes decoded; quoted for the newline */
    good("[-0.5e+3,0,1E9,true,false,null]", "- -0.5e+3\n- 0\n- 1E9\n- true\n- false\n- null");
}

static void misc(void) {
    StrYamlResult r = yaml_from_json_r(NULL);
    ok(!r.is_err && r.ok && !strcmp(r.ok, ""), "NULL input: \"\", not an error (unchanged)");
    r = yaml_from_json_r("[1@]");   /* C2285: fj=-1 since 127.600 */
    ok(r.is_err && r.err.kind == YAML_ERR_PARSE && !r.ok,
       "malformed element: YAML_ERR_PARSE, no document (\"- 1\\n- \" before 127.600)");
    r = yaml_from_json_r("{\"name\":\"Alice\",\"age\":30}");
    ok(!r.is_err && r.ok && !strcmp(r.ok, "name: Alice\nage: 30"), "documented example converts");
}

/* 4.5 MB of one-byte elements 60 deep: ratio ~61 (under 64x), but ~275 MB of
 * YAML, over the 256 MiB ceiling. */
static void ceiling(int mem) {
    size_t n = 2250000;
    char *d = malloc(2 * 60 + 2 * n + 1), *q = d;
    memset(q, '[', 60); q += 60;
    for (size_t k = 0; k < n; k++) { if (k) *q++ = ','; *q++ = '1'; }
    memset(q, ']', 60); q += 60;
    *q = 0;
    size_t L = strlen(d);
    long before = rss_kib();
    StrYamlResult r = yaml_from_json_r(d);
    long grew = rss_kib() - before;
    ok(FLOOR + RATIO * L > CEIL, "ceiling input: under the 64x ratio part of the bound");
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !strcmp(r.err.msg, MSG),
       "ceiling input (~275 MB of YAML): refused by the 256 MiB ceiling");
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
    StrYamlResult r = yaml_from_json_r(a);
    double cpu = (double)(clock() - c0) / CLOCKS_PER_SEC;
    long grew = rss_kib() - before;
    ok(r.is_err && r.err.kind == YAML_ERR_TOOLARGE && !strcmp(r.err.msg, MSG),
       "60,511-byte array nested 256 deep: YAML_ERR_TOOLARGE");
    if (mem) {
        printf("NOTE 60,511-byte input: %.3f s CPU, max RSS grew %ld KiB\n", cpu, grew);
        ok(grew < 32 * 1024, "60,511-byte input: max RSS growth < 32 MiB (15.5 MB of YAML before 127.577)");
        ok(cpu < 2.0, "60,511-byte input: under 2 s of CPU");
    }
    free(a);
}

int main(int argc, char **argv) {
    int mem = argc > 2 && !strcmp(argv[2], "mem");
    if (!mem) { edges(); depth(); misc(); strict(); }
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

# 127.295: yaml.c's results are sealed strings (str.c's string heap), so the
# driver takes std.yaml's link set from stdlib_link_set.sh as objects.
build() {  # $1 out, rest: flags
    local out="$1"; shift
    local LINKSET LINK=()
    LINKSET="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --cc "${CC}" \
            --objects yaml -- "$@")" || return 1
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

echo "---------------------------------------------------"
echo "C2361: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ] && [ "${PASS}" -gt 0 ]
