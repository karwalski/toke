#!/usr/bin/env bash
# C2410_output_write_atomicity.sh -- one output call is one unit: N threads
# writing long lines through the same stdlib writer, at the same time, never
# tear a line (story 127.576; docs/spec/semantics.md 7.1.8, ADR-0017 owner
# resolution 7).
#
# THE CLAIM.  Concurrent tasks' output interleaves in an unspecified order,
# but the text of one write -- one io.println, one os.write, one file.append
# -- is never interleaved with another task's.  The audit (127.576) found the
# claim held for io.print / io.println / io.eprint / io.eprintln (one stdio
# call each, and POSIX locks a FILE for the length of one call) and failed
# for:
#   (1) os.write: a loop of write(2) calls with no lock.  A pipe or socket
#       takes part of a long buffer, and another thread's write lands before
#       the rest.  On fd 1 / fd 2 it also wrote straight past stdio's buffer,
#       so it landed inside a line io.print had half flushed.
#   (2) the typed JSON printers (json.print of a string or an array:
#       tk_json_print_arr & co.): one putchar / printf per element.
#   (3) file.write / file.append: fputs through a stdio buffer, so a long
#       content left in several write(2) calls; two appends to one file
#       interleaved, and two writes of one path left a mix of both.
#       file.writebytes: the same for the truncate-then-write race.
#   (4) net.write: one write(2), so a short write left the rest for a second
#       call that another thread's bytes could precede; and tk_send_all (ws,
#       router), which looped with no lock.
#
# THE FIX.  src/stdlib/tk_fdlock.h: one mutex per descriptor, held across a
# writer's whole loop of write(2)/send(2) calls; on fd 1 / fd 2 it also holds
# the stdio lock of stdout / stderr and flushes it first, so an os.write lands
# between two whole io.print calls.  The JSON printers hold flockfile(stdout)
# across their calls.  file.write / file.append / file.writebytes take
# flock(LOCK_EX) on a regular file for the whole write (truncating under the
# lock, not at open) and write the content with direct write(2) calls.
#
# WHAT IS ASSERTED (a C probe calls the glue from N pthreads; each line is a
# single repeated byte, one byte per thread, so a torn line shows a second
# byte or a wrong length; every run is bounded, 124 = hung and killed)
#   1-5.  stdout to a pipe: io.print, io.println, os.write(1), the three mixed
#         on one stream, json.print of an [i64] array.
#   6-9.  stderr to a pipe: io.eprint, io.eprintln, os.write(2), mixed.
#   10.   stdout to a regular file, mixed writers.
#   11.   file.append: N threads append long lines to one file.
#   12.   file.write: N threads rewrite one path with contents of different
#         bytes and lengths; after each round the file is one writer's whole
#         content.  13. file.writebytes: the same.
#   14.   net.write on one end of a socketpair; 15. tk_send_all (ws.send,
#         router) the same.
#   16.   optional, when the compiler builds -fsanitize=thread: the mixed
#         stdout case under TSan reports no race (skipped otherwise).
#
# Negative control: C2410_STDLIB=<a src/stdlib tree, with its stdlib/ .tki
# tree at ../../stdlib> builds the probe against it.  With main's tree
# (09fa1acf, 2026-11-29) cases 3-5 and 8-16 fail (16: the torn lines, not a
# TSan report); 1, 2, 6 and 7 pass -- the four io.* calls were already one
# stdio call each.  A failing case can pass on a run where the kernel happens
# to take every buffer whole; on Darwin each failed every run here.
#
# A toke-level version (N `sc` tasks calling io.println) belongs to the
# structured-concurrency runtime (127.571 / 127.572); this probe stands in
# for it until then.
#
# Story: 127.576
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2410_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2410_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2410: one output call is never torn by another thread's (127.576)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "file.h"
#include "tk_nosigpipe.h"

int64_t tk_io_print_w(int64_t s);
int64_t tk_io_println_w(int64_t s);
int64_t tk_io_eprint_w(int64_t s);
int64_t tk_io_eprintln_w(int64_t s);
int64_t tk_os_write_w(int64_t fd, int64_t data);
int64_t tk_net_write_w(int64_t conn, int64_t data);
void    tk_json_print_arr(int64_t *data);

#define NT     8
#define LINES  24
#define LEN    20000      /* > stdio's buffer and a pipe's capacity share */
#define ROUNDS 25

static pthread_mutex_t go_m = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  go_c = PTHREAD_COND_INITIALIZER;
static int go = 0;
static const char *g_mode, *g_path;
static int g_fd = -1;

static void wait_go(void) {
    pthread_mutex_lock(&go_m);
    while (!go) pthread_cond_wait(&go_c, &go_m);
    pthread_mutex_unlock(&go_m);
}

/* A line of LEN copies of 'A'+t, with or without the newline. */
static char *mkline(int t, size_t n, int nl) {
    char *s = malloc(n + 2);
    memset(s, 'A' + t, n);
    if (nl) { s[n] = '\n'; s[n + 1] = 0; } else s[n] = 0;
    return s;
}

static void one(int t, const char *w, int fd) {
    char *nl = mkline(t, LEN, 1), *bare = mkline(t, LEN, 0);
    if (!strcmp(w, "mixed")) w = (t % 3 == 0) ? "print" : (t % 3 == 1) ? "println" : "oswrite";
    if (!strcmp(w, "emixed")) w = (t % 3 == 0) ? "eprint" : (t % 3 == 1) ? "eprintln" : "oswrite";
    for (int i = 0; i < LINES; i++) {
        if      (!strcmp(w, "print"))    tk_io_print_w((int64_t)(intptr_t)nl);
        else if (!strcmp(w, "println"))  tk_io_println_w((int64_t)(intptr_t)bare);
        else if (!strcmp(w, "eprint"))   tk_io_eprint_w((int64_t)(intptr_t)nl);
        else if (!strcmp(w, "eprintln")) tk_io_eprintln_w((int64_t)(intptr_t)bare);
        else if (!strcmp(w, "oswrite"))  tk_os_write_w(fd, (int64_t)(intptr_t)nl);
        else if (!strcmp(w, "netwrite")) tk_net_write_w(fd, (int64_t)(intptr_t)nl);
        else if (!strcmp(w, "sendall"))  (void)tk_send_all(fd, nl, LEN + 1);
        else if (!strcmp(w, "append"))   (void)file_append(g_path, nl);
        else if (!strcmp(w, "jsonarr")) {
            /* [t,t,...,t]: a length-prefixed i64 array, data[-1] = length */
            int64_t *raw = malloc(sizeof(int64_t) * (LEN / 2 + 1));
            raw[0] = LEN / 2;
            for (int k = 1; k <= LEN / 2; k++) raw[k] = t;
            tk_json_print_arr(raw + 1);
            free(raw);
        }
    }
    free(nl); free(bare);
}

static void *worker(void *arg) {
    int t = (int)(intptr_t)arg;
    wait_go();
    one(t, g_mode, g_fd);
    return NULL;
}

/* file.write / file.writebytes: every round, all threads rewrite one path;
 * the file must then be exactly one thread's content. */
static void *rewriter(void *arg) {
    int t = (int)(intptr_t)arg;
    char *c = mkline(t, (size_t)LEN + (size_t)t * 1500, 0);
    wait_go();
    if (!strcmp(g_mode, "write")) (void)file_write(g_path, c);
    else (void)file_writebytes(g_path, (const uint8_t *)c, (uint64_t)strlen(c));
    free(c);
    return NULL;
}

static void run(void *(*fn)(void *)) {
    pthread_t th[NT];
    go = 0;
    for (int t = 0; t < NT; t++) pthread_create(&th[t], NULL, fn, (void *)(intptr_t)t);
    pthread_mutex_lock(&go_m); go = 1; pthread_cond_broadcast(&go_c); pthread_mutex_unlock(&go_m);
    for (int t = 0; t < NT; t++) pthread_join(th[t], NULL);
}

/* Every line is one byte repeated `want` times ('A'..'A'+NT-1), or, for the
 * JSON array, "[d,d,...,d]" with LEN/2 elements; each thread has LINES lines. */
static int check(const char *buf, size_t n, int json) {
    int count[NT] = {0}, bad = 0;
    size_t i = 0, lineno = 0;
    while (i < n) {
        const char *e = memchr(buf + i, '\n', n - i);
        size_t len = e ? (size_t)(e - (buf + i)) : n - i;
        const char *l = buf + i;
        int ok = 1, t = -1;
        lineno++;
        if (json) {
            if (len != (size_t)(LEN / 2) * 2 + 1 || l[0] != '[' || l[len - 1] != ']') ok = 0;
            else {
                t = l[1] - '0';
                for (size_t k = 1; k + 1 < len && ok; k++)
                    if (l[k] != ((k % 2) ? (char)('0' + t) : ',')) ok = 0;
            }
        } else {
            t = l[0] - 'A';
            if (len != LEN) ok = 0;
            for (size_t k = 0; k < len && ok; k++) if (l[k] != l[0]) ok = 0;
        }
        if (!ok || t < 0 || t >= NT) {
            if (bad < 3) fprintf(stderr, "torn line %zu: %zu bytes, starts \"%.12s\"\n", lineno, len, l);
            bad++;
        } else count[t]++;
        i += len + 1;
    }
    for (int t = 0; t < NT; t++)
        if (count[t] != LINES) {
            if (bad < 3) fprintf(stderr, "thread %d: %d whole lines, want %d\n", t, count[t], LINES);
            bad++;
        }
    return bad;
}

static char *slurp(int fd, size_t *n) {
    size_t cap = 1 << 20, len = 0;
    char *b = malloc(cap);
    for (;;) {
        if (len == cap) b = realloc(b, cap *= 2);
        ssize_t r = read(fd, b + len, cap - len);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        len += (size_t)r;
    }
    *n = len;
    return b;
}

struct rd { int fd; char *buf; size_t n; };
static void *reader(void *arg) { struct rd *r = arg; r->buf = slurp(r->fd, &r->n); return NULL; }

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    g_mode = argv[1];
    if (!strcmp(g_mode, "check") || !strcmp(g_mode, "checkjson")) {
        size_t n; char *b = slurp(0, &n);
        int bad = check(b, n, g_mode[5] == 'j');
        printf("%d bad\n", bad);
        return bad ? 1 : 0;
    }
    if (!strcmp(g_mode, "write") || !strcmp(g_mode, "writebytes")) {
        g_path = argv[2];
        int torn = 0;
        for (int r = 0; r < ROUNDS; r++) {
            run(rewriter);
            int fd = open(g_path, O_RDONLY);
            size_t n; char *b = slurp(fd, &n); close(fd);
            int t = n ? b[0] - 'A' : -1, ok = (t >= 0 && t < NT && n == (size_t)LEN + (size_t)t * 1500);
            for (size_t k = 0; k < n && ok; k++) if (b[k] != b[0]) ok = 0;
            if (!ok) { if (torn < 3) fprintf(stderr, "round %d: %zu bytes, a mix of writers\n", r, n); torn++; }
            free(b);
        }
        printf("%d torn\n", torn);
        return torn ? 1 : 0;
    }
    if (!strcmp(g_mode, "netwrite") || !strcmp(g_mode, "sendall")) {
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) { perror("socketpair"); return 2; }
        int small = 4096;   /* a small send buffer makes short writes certain */
        (void)setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
        (void)setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
        struct rd r = { sv[1], NULL, 0 };
        pthread_t rt; pthread_create(&rt, NULL, reader, &r);
        g_fd = sv[0];
        run(worker);
        close(sv[0]);
        pthread_join(rt, NULL);
        int bad = check(r.buf, r.n, 0);
        printf("%d bad\n", bad);
        return bad ? 1 : 0;
    }
    if (!strcmp(g_mode, "append")) g_path = argv[2];
    if (argc > 2 && !strcmp(argv[2], "fd2")) g_fd = 2; else g_fd = 1;
    run(worker);
    fflush(stdout);
    return 0;
}
EOF

PCF=(-std=c99 -D_GNU_SOURCE -I"${S}")
PLINK="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects io os file net json -- "${PCF[@]}" 2>probe.ls)" || PLINK=""
PLS=(); while IFS= read -r l; do [ -n "$l" ] && PLS+=("$l"); done <<< "${PLINK}"
if [ -z "${PLINK}" ]; then
    fail "probe: stdlib link set failed"; sed 's/^/      | /' probe.ls | head -5
    echo "C2410: ${PASS} passed, ${FAIL} failed"; exit 1
fi
LFL="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags io os file net json 2>/dev/null)" || LFL=""
LF=(); while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${LFL}"
if ! "${CC}" "${PCF[@]}" -o probe probe.c "${PLS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >probe.cl 2>&1; then
    fail "probe: compile"; sed 's/^/      | /' probe.cl | head -10
    echo "C2410: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# bounded <secs> <cmd...>: run, kill after secs (rc 124)
bounded() {
    local secs="$1"; shift
    "$@" & local pid=$!
    ( sleep "${secs}"; kill -9 "${pid}" 2>/dev/null ) & local wd=$!
    wait "${pid}"; local rc=$?
    kill "${wd}" 2>/dev/null; wait "${wd}" 2>/dev/null
    return "${rc}"
}

# stream <label> <probe args> <check|checkjson> <stdout|stderr> <pipe|file>
stream() {
    local label="$1" args="$2" chk="$3" which="$4" sink="$5" rc
    rm -f out.txt
    if [ "${which}" = stdout ]; then
        if [ "${sink}" = pipe ]; then bounded 60 bash -c "./probe ${args} | cat > out.txt"
        else bounded 60 bash -c "./probe ${args} > out.txt"; fi
    else
        bounded 60 bash -c "./probe ${args} 2>&1 >/dev/null | cat > out.txt"
    fi
    rc=$?
    if [ "${rc}" -ne 0 ]; then fail "${label}: probe rc ${rc}"; return; fi
    if ./probe "${chk}" < out.txt > chk.txt 2> chkerr.txt; then pass "${label}"
    else fail "${label}: $(cat chk.txt)"; sed 's/^/      | /' chkerr.txt | head -3; fi
}

stream "1 io.print, stdout pipe"            "print"          check     stdout pipe
stream "2 io.println, stdout pipe"          "println"        check     stdout pipe
stream "3 os.write(1), stdout pipe"         "oswrite"        check     stdout pipe
stream "4 mixed print/println/os.write(1)"  "mixed"          check     stdout pipe
stream "5 json.print [i64], stdout pipe"    "jsonarr"        checkjson stdout pipe
stream "6 io.eprint, stderr pipe"           "eprint fd2"     check     stderr pipe
stream "7 io.eprintln, stderr pipe"         "eprintln fd2"   check     stderr pipe
stream "8 os.write(2), stderr pipe"         "oswrite fd2"    check     stderr pipe
stream "9 mixed eprint/eprintln/os.write(2)" "emixed fd2"    check     stderr pipe
stream "10 mixed writers, stdout regular file" "mixed"       check     stdout file

rm -f app.txt
if bounded 60 ./probe append "${WORK}/app.txt" && ./probe check < app.txt > chk.txt 2> chkerr.txt; then
    pass "11 file.append, N threads, one file"
else fail "11 file.append: $(cat chk.txt 2>/dev/null)"; sed 's/^/      | /' chkerr.txt | head -3; fi

for m in write writebytes; do
    n=12; [ "${m}" = writebytes ] && n=13
    if bounded 120 ./probe "${m}" "${WORK}/rw.txt" > chk.txt 2> chkerr.txt; then pass "${n} file.${m}: each round one writer's content"
    else fail "${n} file.${m}: $(cat chk.txt)"; sed 's/^/      | /' chkerr.txt | head -3; fi
done

for m in netwrite sendall; do
    n=14; [ "${m}" = sendall ] && n=15
    if bounded 60 ./probe "${m}" > chk.txt 2> chkerr.txt; then pass "${n} ${m} on a socketpair"
    else fail "${n} ${m}: $(cat chk.txt)"; sed 's/^/      | /' chkerr.txt | head -3; fi
done

# 16: TSan, when this compiler can build it.
TS=(-std=c99 -D_GNU_SOURCE -I"${S}" -fsanitize=thread -g -O1)
TSRC="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects io os file net json -- "${TS[@]}" 2>/dev/null)" || TSRC=""
TSS=(); while IFS= read -r l; do [ -n "$l" ] && TSS+=("$l"); done <<< "${TSRC}"
if [ -n "${TSRC}" ] && "${CC}" "${TS[@]}" -o probe_tsan probe.c "${TSS[@]}" ${LF[@]+"${LF[@]}"} -lpthread -lm >tsan.cl 2>&1 \
   && ./probe_tsan print >/dev/null 2>&1; then
    if TSAN_OPTIONS="halt_on_error=1 exitcode=66" bounded 120 bash -c "./probe_tsan mixed 2>tsan.err | cat > out.txt"; then
        if ! grep -q "WARNING: ThreadSanitizer" tsan.err && ./probe check < out.txt >/dev/null 2>&1; then pass "16 mixed stdout under TSan: no race, no torn line"
        else fail "16 TSan"; grep -A6 "WARNING: ThreadSanitizer" tsan.err | sed 's/^/      | /' | head -12; fi
    else fail "16 TSan run rc $?"; grep -A6 "WARNING: ThreadSanitizer" tsan.err | sed 's/^/      | /' | head -12; fi
else
    echo "  SKIP: 16 TSan (this compiler does not build -fsanitize=thread here)"
fi

echo "------------------------------------------------------------"
echo "C2410: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
