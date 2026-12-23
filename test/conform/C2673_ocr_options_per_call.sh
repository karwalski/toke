#!/usr/bin/env bash
# C2673_ocr_options_per_call.sh -- std.ocr's settings belong to one call
# (story 127.646; design.md: "no hidden state, no global mutable state";
# ADR-0017: `sc` tasks run on pool threads).
#
# THE DEFECT.  ocr.setlanguages and ocr.setfast wrote process-wide statics in
# ocr.c that every recognition read, so a task could recognise in a language
# or at a level another task had just set, and ocr_languages() cleared and
# refilled a static list while another thread searched it: a supported
# language was refused, and TSan reports the races.
#
# THE RULE NOW.  Every recognition takes an $ocropts{langs;fast} argument.
# ocr.setlanguages and ocr.setfast are gone.  A language the engine does not
# have is the call's own $nolanguage, with the tag in its message.
#
# WHAT IS ASSERTED:
#   1. toke: $nolanguage names the tag; a supported language, spaces and all,
#      gets past the language check; "" and a literal 0 options value;
#      a host with no recogniser answers $noengine to each;
#   2. toke: ocr.setlanguages, ocr.setfast and a call without options do not
#      compile;
#   3. C, 8 threads, each with its own options on a 3x3 image: an odd thread's
#      own unknown tag is what its $nolanguage names, and an even thread's
#      "en-US" is always supported ($toosmall, the image's own failure);
#   4. optional, when the compiler builds -fsanitize=thread: 3 with no race.
#
# Negative control: C2673_STDLIB=<a tree at a48914e2>/src/stdlib builds the
# probe against ocr_set_languages/ocr_set_fast: 3 fails ("en-US" refused, on
# macOS) and 4 reports the race.  1 fails and the setters of 2 compile;
# 2's call without options passes with this tree's tkc, whose tables hold the
# new arity, and fails with TKC=<that tree's tkc>.
#
# Story: 127.646
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2673_STDLIB:-${REPO_ROOT}/src/stdlib}"
export TKC_STDLIB_DIR="${S}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2673_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2673: std.ocr settings belong to one call (127.646)"
echo "------------------------------------------------------------"

# ── 1. toke ──────────────────────────────────────────────────────────────
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=o:std.ocr;
f=why(r:$ocrerr):$str{
  <mt r {$noengine:m "noengine";$badimage:m "badimage";$toosmall:m "toosmall";$nolanguage:m "nolanguage|\(m)";$failed:m "failed|\(m)";$io:m "io"}
};
f=tiny(op:$ocropts):$str{
  <mt o.runsraw(@(0;0;0;0;0;0;0;0;0);3;3;1;op) {$ok:r "ok";$err:e why(e)}
};
f=main():i64{
  io.println(if(o.isavailable()){"engine"}el{"none"});
  io.println(tiny($ocropts{langs:"en-US,xx-YY";fast:false}));
  io.println(tiny($ocropts{langs:"en";fast:true}));
  io.println(tiny($ocropts{langs:" fr-FR , en-US ";fast:true}));
  io.println(tiny($ocropts{langs:"";fast:false}));
  io.println(mt o.text(@(1;2;3);0) {$ok:r "ok";$err:e why(e)});
  <0
};
TOKE
if ! "${TKC}" --out p p.tk > p.log 2>&1; then
    fail "1 toke: compile"; head -3 p.log | cut -c1-300 | sed 's/^/        /'
else
    got="$(./p 2>&1)"
    case "${got}" in
    engine*) want="engine
nolanguage|language 'xx-YY' is not supported by this recogniser
nolanguage|language 'en' is not supported by this recogniser
toosmall
toosmall
failed|ocr.text: null options" ;;
    *)       want="none
noengine
noengine
noengine
noengine
failed|ocr.text: null options" ;;
    esac
    if [ "${got}" = "${want}" ]; then pass "1 toke: \$nolanguage names the tag; supported tags and \"\" pass; null options refused"
    else fail "1 toke"; printf '%s\n' "${got}" | sed 's/^/        /'; fi
fi

# ── 2. the setters, and a call without options ───────────────────────────
refused() {
    printf 'm=q;\ni=o:std.ocr;\nf=main():i64{\n  %s;\n  <0\n};\n' "$2" > q.tk
    if "${TKC}" --check q.tk > q.log 2>&1; then fail "2 $1: compiles"
    elif grep -q "\"error_code\":\"$3\"" q.log; then pass "2 $1: $3"
    else fail "2 $1: $(head -c 200 q.log)"; fi
}
refused "ocr.setlanguages is gone" 'o.setlanguages("en-US")' E4027
refused "ocr.setfast is gone" 'o.setfast(true)' E4027
refused "ocr.runs without options" 'mt o.runs(@(1;2)) {$ok:r 0;$err:e 0}' E4026

# ── 3-4. C ───────────────────────────────────────────────────────────────
cat > probe.c <<'EOF'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ocr.h"
#define NT    8
#define ITERS 150
static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0, avail = 0;
static int g_bad[NT];
static char g_first[NT][300];

/* One recognition with these settings; the failure it reports. */
static void call(const char *langs, int fast, int dim, const uint8_t *px)
{
#ifdef OCR_LANGUAGES_SIZE
    TkOcrOpts o = { langs, fast };
    ocr_page_free(ocr_recognize_raw(px, (uint32_t)dim, (uint32_t)dim, 1, &o));
#else
    ocr_set_fast(fast);
    if (ocr_set_languages(langs))
        ocr_page_free(ocr_recognize_raw(px, (uint32_t)dim, (uint32_t)dim, 1));
#endif
}

static void *worker(void *arg)
{
    int t = (int)(intptr_t)arg;
    static const uint8_t px[16];
    char tag[16], want[32];
    snprintf(tag, sizeof tag, "xx-T%d", t);
    if (t & 1) snprintf(want, sizeof want, "'%s'", tag);
    else       snprintf(want, sizeof want, "3x3");
    pthread_mutex_lock(&go_m);
    while (!go) pthread_cond_wait(&go_c, &go_m);
    pthread_mutex_unlock(&go_m);
    for (int i = 0; i < ITERS; i++) {
        call(t & 1 ? tag : "en-US", (t >> 1) & 1, 3, px);
        TkOcrErr need = !avail ? OCR_ERR_NOENGINE : t & 1 ? OCR_ERR_NOLANGUAGE : OCR_ERR_TOOSMALL;
        if (ocr_lasterr_code() != need || (avail && !strstr(ocr_lasterr(), want)))
            if (!g_bad[t]++) snprintf(g_first[t], sizeof g_first[t], "%s: %s", ocr_lasterr_kind(), ocr_lasterr());
    }
    return NULL;
}

int main(void)
{
    pthread_t th[NT];
    int total = 0;
    avail = ocr_is_available();
    for (int t = 0; t < NT; t++) pthread_create(&th[t], NULL, worker, (void *)(intptr_t)t);
    pthread_mutex_lock(&go_m); go = 1; pthread_cond_broadcast(&go_c); pthread_mutex_unlock(&go_m);
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
    for (int t = 0; t < NT; t++)
        if (g_bad[t]) { total += g_bad[t]; fprintf(stderr, "thread %d: %d bad, first: %s\n", t, g_bad[t], g_first[t]); }
    printf("%d bad\n", total);
    return total ? 1 : 0;
}
EOF
# build <out> <cflags...>
build() {
    local out="$1"; shift
    local set flg l; local OBJ=() LF=()
    set="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
           --objects ocr -- "$@" 2>"${out}.ls")" || return 1
    while IFS= read -r l; do [ -n "$l" ] && OBJ+=("$l"); done <<< "${set}"
    flg="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags ocr 2>/dev/null)" || flg=""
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
    fail "3 probe: build"; cat probe.ls probe.cc 2>/dev/null | sed 's/^/      | /' | head -10
elif bounded 400 ./probe > out.txt 2> err.txt; then pass "3 eight threads: each call used its own settings"
else fail "3 eight threads: $(cat out.txt)"; sed 's/^/      | /' err.txt | cut -c1-200 | head -8; fi
if build "${WORK}/probe_tsan" -std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1; then
    if TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 600 ./probe_tsan > /dev/null 2> tsan.err \
       && ! grep -q "WARNING: ThreadSanitizer" tsan.err; then pass "4 the same under TSan: no race"
    else fail "4 TSan"; sed 's/^/      | /' tsan.err | head -8; fi
else
    echo "  SKIP: 4 TSan (this compiler does not build -fsanitize=thread here)"
fi
echo "------------------------------------------------------------"
echo "C2673: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
