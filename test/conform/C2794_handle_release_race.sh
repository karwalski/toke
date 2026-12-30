#!/usr/bin/env bash
# C2794_handle_release_race.sh — of two threads that release one std handle at
# the same moment, one releases it (127.746).
#
# THE FAULT.  str.done, csv.close, zip.close, pdf.close and xlsx.close looked
#   their token up, dropped it, and freed the object without asking whether the
#   drop was theirs: a second thread that had looked it up freed it again, or
#   freed a newer object at the same address.
# WHAT IS ASSERTED.  A C harness over the shipped glue: two threads release one
#   handle in step, many times, for str, csv and zip; one of them gets it each
#   time (str), and ASan finds no second free.  And no release call in the glue
#   of a token kind drops without taking.
#
# Story: 127.746
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
SL="${REPO_ROOT}/src/stdlib"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_relrace_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > deps.tk <<'TOKE'
m=deps;
i=io:std.io;i=s:std.str;i=c:std.csv;i=z:std.zip;
f=main():i64{let b=s.buf();let r=c.reader(s.bytes("a,b");44);c.close(r);let q=z.open(s.bytes("x"));mt q{$ok:a z.close(a);$err:e io.println("n")};<0};
TOKE
cat > race.c <<'C'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tk_runtime.h"
#include "bytes_rt.h"
typedef int64_t I;
I tk_str_buf_w(void); I tk_str_add_w(I, I); I tk_str_done_w(I);
I tk_csv_reader_w(I, I); I tk_csv_close_w(I);
I tk_zip_open_w(I); I tk_zip_close_w(I);
static int at[2], kind, won;
static I h;
static void meet(int me, int s) {
    __atomic_store_n(&at[me], s, __ATOMIC_RELEASE);
    while (__atomic_load_n(&at[!me], __ATOMIC_ACQUIRE) < s) { }
}
static I make(void) {
    static const uint8_t eocd[22] = { 'P', 'K', 5, 6 };
    if (kind == 0) { I b = tk_str_buf_w(); tk_str_add_w(b, (I)(intptr_t)"hello"); return b; }
    if (kind == 1) return tk_csv_reader_w(tk_bytes_pack((const uint8_t *)"a,b\n1,2\n", 8), ',');
    return tk_zip_open_w(tk_bytes_pack(eocd, sizeof eocd));
}
static void *run(void *a) {
    int me = (int)(intptr_t)a, n = kind == 0 ? 60000 : 20000;
    for (int i = 0; i < n; i++) {
        if (!me) { h = make(); __atomic_store_n(&won, 0, __ATOMIC_SEQ_CST); }
        if (!me && !h) { puts("no handle"); fflush(stdout); _Exit(4); }
        meet(me, 3 * i + 1);
        if (kind == 0) {
            const char *s = (const char *)(intptr_t)tk_str_done_w(h);
            if (s[0]) __atomic_add_fetch(&won, 1, __ATOMIC_SEQ_CST);
        } else if (kind == 1) tk_csv_close_w(h);
        else tk_zip_close_w(h);
        meet(me, 3 * i + 2);
        if (!me && kind == 0 && won != 1) { printf("round %d: %d got it\n", i, won); fflush(stdout); _Exit(3); }
        meet(me, 3 * i + 3);
    }
    return 0;
}
int main(int argc, char **argv) {
    pthread_t t[2];
    kind = argc > 1 ? atoi(argv[1]) : 0;
    for (int i = 0; i < 2; i++) pthread_create(&t[i], 0, run, (void *)(intptr_t)i);
    for (int i = 0; i < 2; i++) pthread_join(t[i], 0);
    puts("clean");
    return 0;
}
C
CC_BIN="$(command -v clang || command -v cc)"
read -r -a DEPS <<< "$("${TKC}" --emit-deps deps.tk 2>/dev/null | tr '\n' ' ')"
if ! "${CC_BIN}" -std=c99 -D_GNU_SOURCE -O1 -g -fsanitize=address -iquote "${SL}" race.c "${DEPS[@]}" -lm -lz -lpthread -o race > cc.log 2>&1; then
    bad "the harness did not build"; grep -E 'error|undefined|Undefined' cc.log | head -5
else
    k=0
    for what in str.done csv.close zip.close; do
        got="$(ASAN_OPTIONS=detect_leaks=0 ./race ${k} 2>race.err)"; rc=$?
        if [ ${rc} -eq 0 ] && [ "${got}" = clean ]; then ok "${what}: two threads, one release"
        else bad "${what}: rc=${rc} ${got}"; grep -m2 -E 'ERROR|free' race.err | cut -c1-160; fi
        k=$((k + 1))
    done
fi
for g in str csv zip pdf xlsx; do
    if grep -q 'tk_handle_take(TK_HK_' "${SL}/${g}_glue.c" && ! grep -q 'tk_handle_drop(' "${SL}/${g}_glue.c"; then
        ok "${g}_glue.c releases by tk_handle_take"
    else bad "${g}_glue.c drops a handle it looked up"; fi
done
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
