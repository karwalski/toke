#!/usr/bin/env bash
# C2393_template_render_bound_edges.sh — the exact edges of a template
# render's bound, in C (story 127.579; C2392 drives tpl.render from toke).
#
# The bound: a render's output may be at most 1 MiB + 64 bytes per byte of
# input (the template, every registered partial, every var's key and value)
# and never more than 256 MiB, and its steps (one per node rendered, one per
# {{#each}} item visited) are held to the same number.  Past either every
# render function returns NULL -- never a truncated result -- and the _st
# forms report TMPL_ST_TOOLARGE.
#
# WHAT THIS CHECKS (driver built twice: under ASan+UBSan for the edges, and
# plain -O2 for the ceiling, which writes 256 MiB before it is refused):
#   1. output boundary: {{#each xs}}{{v}}{{/each}} with an unused var sizing
#      the input so the output is EXACTLY the bound renders, length == bound;
#      one whose output is the bound + 1 is refused (TMPL_ST_TOOLARGE, NULL
#      from tmpl_render, tmpl_renderhtml and tmpl_renderhtml_st alike);
#   2. step boundary: an {{#each}} nest that writes nothing, its steps
#      (1 + R(R + 2)) exactly the bound, renders ""; one step more is refused;
#   3. a partial's source counts as input, and its expansions are bounded;
#      a self-including partial still fails on depth (TMPL_ST_FAILED, not
#      TOOLARGE);
#   4. each list cache: two lists, one iterated twice and nested, render
#      exactly as written;
#   5. the ceiling (-O2): an input whose 64x part is over 256 MiB, rendering
#      300 MiB, is refused by the 256 MiB ceiling; RSS growth < 640 MiB.
#
# Negative control: C2393_STDLIB=<dir> with main 09fa1acf's src/stdlib does not
# build (no tmpl_renderhtml_st / TkTmplStatus).
#
# Story: 127.579
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
CC="${CC:-cc}"
S="${C2393_STDLIB:-${REPO_ROOT}/src/stdlib}"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2393_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

echo "C2393: template render bound edges (127.579)"
echo "---------------------------------------------"

cat > "${WORK}/t.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "template.h"

#define FLOOR ((size_t)1 << 20)
#define RATIO 64
#define CEIL  ((size_t)1 << 28)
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
static char *fill(size_t n, char c) { char *s = malloc(n + 1); memset(s, c, n); s[n] = 0; return s; }
/* a JSON list of r empty strings: 3r + 1 bytes */
static char *empties(size_t r) {
    char *s = malloc(3 * r + 2), *q = s; *q++ = '[';
    for (size_t i = 0; i < r; i++) { if (i) *q++ = ','; *q++ = '"'; *q++ = '"'; }
    *q++ = ']'; *q = 0; return s;
}

#define EACH_V "{{#each xs}}{{v}}{{/each}}"
/* output R*m; input = |EACH_V| + "xs" + (3R+1) + "v" + m + "pad" + p */
static void output_edge(int over) {
    const size_t T = strlen(EACH_V);
    size_t R = 0, m = 0, p = 0;
    for (size_t r = 300; r < 600 && !R; r++)
        for (size_t mm = 4000; mm < 4200; mm++) {
            size_t base = T + 2 + (3 * r + 1) + 1 + mm + 3;
            size_t o = r * mm;
            if (o < FLOOR + RATIO * base + (size_t)over) continue;
            size_t d = o - (size_t)over - FLOOR;
            if (d % RATIO) continue;
            if (d / RATIO < base) continue;
            R = r; m = mm; p = d / RATIO - base; break;
        }
    ok(R > 0, over ? "found a render one byte over the bound" : "found a render exactly at the bound");
    if (!R) return;
    char *xs = empties(R), *v = fill(m, 'a'), *pad = fill(p, 'p');
    TkTmplVar vars[3] = { {"xs", xs}, {"v", v}, {"pad", pad} };
    size_t in = T + 2 + strlen(xs) + 1 + m + 3 + p;
    ok(R * m == bound(in) + (size_t)over, "the render's output length is the bound (+1) by arithmetic");
    TkTmpl *t = tmpl_compile(EACH_V);
    TkTmplStatus st = TMPL_ST_FAILED;
    const char *a = tmpl_renderhtml_st(t, vars, 3, &st);
    const char *b = tmpl_render(t, vars, 3);
    const char *c = tmpl_renderhtml(t, vars, 3);
    if (!over) {
        ok(a && st == TMPL_ST_OK && strlen(a) == bound(in) && b && strlen(b) == bound(in) && c && strlen(c) == bound(in),
           "output exactly the bound: renders, length == 1 MiB + 64 x input");
    } else {
        ok(!a && st == TMPL_ST_TOOLARGE, "output one byte over the bound: NULL, TMPL_ST_TOOLARGE");
        ok(!b && !c, "one byte over: tmpl_render and tmpl_renderhtml return NULL too");
    }
    tmpl_free(t); free(xs); free(v); free(pad);
}

#define NEST "{{#each xs}}{{#each xs}}{{/each}}{{/each}}"
/* steps 1 + R(R + 2); input = |NEST| + "xs" + (3R+1) + "pad" + p */
static void step_edge(int over) {
    const size_t T = strlen(NEST);
    size_t R = 0, p = 0;
    for (size_t r = 900; r < 3000 && !R; r++) {
        size_t base = T + 2 + (3 * r + 1) + 3;
        size_t steps = 1 + r * (r + 2);
        if (steps < FLOOR + RATIO * base + (size_t)over) continue;
        size_t d = steps - (size_t)over - FLOOR;
        if (d % RATIO) continue;
        R = r; p = d / RATIO - base;
    }
    ok(R > 0, over ? "found a nest one step over the bound" : "found a nest exactly at the bound");
    if (!R) return;
    char *xs = empties(R), *pad = fill(p, 'p');
    TkTmplVar vars[2] = { {"xs", xs}, {"pad", pad} };
    TkTmpl *t = tmpl_compile(NEST);
    TkTmplStatus st = TMPL_ST_FAILED;
    const char *a = tmpl_renderhtml_st(t, vars, 2, &st);
    if (!over) ok(a && st == TMPL_ST_OK && a[0] == 0, "steps exactly the bound: renders \"\"");
    else       ok(!a && st == TMPL_ST_TOOLARGE, "one step over the bound: NULL, TMPL_ST_TOOLARGE");
    tmpl_free(t); free(xs); free(pad);
}

static void partials_and_cache(void) {
    char *body = fill(32768, 'b');
    tmpl_register_partial("c2393big", body);
    char *xs = empties(10000);
    TkTmplVar vars[1] = { {"xs", xs} };
    TkTmpl *t = tmpl_compile("{{#each xs}}{{>c2393big}}{{/each}}");
    TkTmplStatus st = TMPL_ST_FAILED;
    const char *r = tmpl_renderhtml_st(t, vars, 1, &st);
    ok(!r && st == TMPL_ST_TOOLARGE, "a 32 KiB partial x 10,000 items (328 MB): TMPL_ST_TOOLARGE");
    tmpl_free(t);
    t = tmpl_compile("{{>c2393big}}");
    r = tmpl_renderhtml_st(t, vars, 1, &st);
    ok(r && st == TMPL_ST_OK && strlen(r) == 32768, "the partial rendered once: unchanged");
    tmpl_free(t);
    tmpl_register_partial("c2393self", "x{{>c2393self}}");
    t = tmpl_compile("{{>c2393self}}");
    r = tmpl_renderhtml_st(t, NULL, 0, &st);
    ok(!r && st == TMPL_ST_FAILED, "a self-including partial: depth failure, TMPL_ST_FAILED (not TOOLARGE)");
    tmpl_free(t);
    free(body); free(xs);

    TkTmplVar lv[2] = { {"a", "[\"1\",\"2\"]"}, {"b", "[\"3\"]"} };
    t = tmpl_compile("{{#each a}}{{.}}{{/each}}|{{#each b}}{{.}}{{/each}}|"
                     "{{#each a}}{{@index}}({{#each a}}{{.}}{{/each}}{{#each b}}{{.}}{{/each}}){{/each}}");
    r = tmpl_render(t, lv, 2);
    ok(r && !strcmp(r, "12|3|0(123)1(123)"), "each lists parsed once: two lists, nested and repeated, render as written");
    tmpl_free(t);
}

/* pad 4.5 MB + v 1 MiB: the 64x part is ~353 MB, over 256 MiB; 300 items of
 * v is 300 MiB, so the ceiling decides. */
static void ceiling(void) {
    char *xs = empties(300), *v = fill((size_t)1 << 20, 'a'), *pad = fill(4500000, 'p');
    TkTmplVar vars[3] = { {"xs", xs}, {"v", v}, {"pad", pad} };
    size_t in = strlen(EACH_V) + 2 + strlen(xs) + 1 + ((size_t)1 << 20) + 3 + 4500000;
    ok(FLOOR + RATIO * in > CEIL, "ceiling input: its 64x part is over 256 MiB");
    TkTmpl *t = tmpl_compile(EACH_V);
    long before = rss_kib();
    TkTmplStatus st = TMPL_ST_FAILED;
    const char *r = tmpl_renderhtml_st(t, vars, 3, &st);
    long grew = rss_kib() - before;
    ok(!r && st == TMPL_ST_TOOLARGE, "300 MiB render: refused by the 256 MiB ceiling");
    printf("NOTE ceiling render: max RSS grew %ld KiB\n", grew);
    ok(grew < 640 * 1024, "ceiling render: RSS growth < 640 MiB");
    tmpl_free(t); free(xs); free(v); free(pad);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "ceiling")) { ceiling(); return bad ? 1 : 0; }
    output_edge(0); output_edge(1);
    step_edge(0); step_edge(1);
    partials_and_cache();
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
            --objects template -- "$@")" || return 1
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

echo "---------------------------------------------"
echo "C2393: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ] && [ "${PASS}" -gt 0 ]
