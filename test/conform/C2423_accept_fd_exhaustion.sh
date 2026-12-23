#!/usr/bin/env bash
# C2423_accept_fd_exhaustion.sh -- a server whose descriptor table is full
# neither spins nor goes silent: it refuses each waiting connection, says so
# once in a structured line, and serves again when descriptors free (story
# 127.597; docs/about/design.md: no silent failure, errors are reported in
# a structured form).
#
# THE DEFECT.  accept() fails EMFILE/ENFILE without dequeuing the waiting
# connection, so the listener stays readable.  http.c's serve_accept_loop()
# went straight back to poll() (100% CPU, nothing written, the client left
# waiting); router.c's router_serve() did `continue` on a blocking accept()
# (the same spin); tls.c's tls_listen() broke out of its loop and returned,
# so the server stopped listening without a word.
#
# THE FIX (src/stdlib/tk_accept.h).  Each loop holds a reserve descriptor.
# On EMFILE/ENFILE it closes it, accepts the waiting connection into the
# freed slot, refuses it (HTTP: 503 + Connection: close; TLS: a close) and
# takes the reserve back.  "DIAGNOSTIC: kind=accept_fd_exhausted" starts an
# episode, "DIAGNOSTIC: kind=accept_resumed ... refused=K" ends it.
#
# HOW IT IS PROVOKED, WITH NO TIMER.  A C probe forks the server (http_serve,
# router_serve or tls_listen on port 0) into a child with RLIMIT_NOFILE 64.
# A helper thread in the child finds the listener (a bound, unconnected TCP
# socket that accepts a connection and closes it), reports its port, and on the parent's command fills the descriptor table exactly
# (dup() until EMFILE) or frees one descriptor.  Every step waits on an
# event -- a reply byte, a response, a DIAGNOSTIC line -- and the run is under
# conform_timing.sh's hang guard, which only a hang reaches.
#
# WHAT IS ASSERTED, per server:
#   a. with the table full, three connections are each refused at once:
#      a 503 response for http and router, end of stream for tls (the old
#      loops left them waiting: the hang guard's kill, or for tls a refused
#      connect once the server had returned).  DARWIN: the kernel itself
#      discards a connection whose accept() failed EMFILE (measured on 25.6:
#      the listener is not readable afterwards, the client reads EOF), so
#      there http and router see end of stream and never spun; on Linux the
#      connection stays queued and each must be a 503;
#   b. exactly one accept_fd_exhausted line, naming the server and EMFILE;
#   c. after one descriptor is freed the next connection is served (http:
#      404 from the real handler, router: 200 "hi") or, for tls, accepted,
#      and one accept_resumed line whose refused= equals the 503s received;
#   d. the child's CPU time over the whole run, from the kernel's rusage at
#      wait4(), is under 2 s (a spin burns the guard's whole wait);
#   e. (127.693) neither probe process outlives the one that started it: with
#      the probe SIGKILLed its server exits, and with the test shell gone both
#      do, even while the server has not been found (the state that leaked:
#      three servers, two on all interfaces, were still listening 12 hours
#      after a run was killed).  A watcher thread in each process polls for
#      its starter, needing no descriptor; an alarm() bounds it anyway.
#      Section e uses the probe's "hold" argument, which never finds the port.
#
# Negative control: C2423_STDLIB=<a src/stdlib tree, with its stdlib/ .tki
# tree at ../../stdlib> and TK_CONFORM_RUN_SECS=10.  At fddf326b
# (integrate/wave-ff-1223): on Linux http and router time out waiting for
# the first response with the child spinning (a, d) and print no line (b,
# c); on every platform tls fails a-c, as tls_listen has returned and its
# port refuses connections.
#
# For e: remove the two `watch_starter` calls: 3 failures, "still running".
#
# Story: 127.597, 127.693
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
S="${C2423_STDLIB:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2423_XXXXXX")"
# The probes run in the background and are waited for, so a signal's trap runs
# at once instead of after the probe; they see this shell go and exit by
# themselves (127.693), whichever way it went.
trap 'rm -rf "${WORK}"' EXIT
trap 'exit 129' HUP; trap 'exit 130' INT; trap 'exit 143' TERM
cd "${WORK}" || exit 1
echo "C2423: accept() under descriptor exhaustion refuses, reports, resumes (127.597)"
echo "------------------------------------------------------------"

cat > probe.c <<'EOF'
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include "http.h"
#include "router.h"
#include "tls.h"
#include "capabilities.h"

#define LIMIT 64
static int g_ctl = -1, g_rep = -1;
static int g_guard_ms = 120000;

/* 127.693: exit when the process that started this one is gone.  The server
 * is stopped by its parent's SIGKILL, which never comes if the parent is
 * killed first, so each process watches its starter itself: the server its
 * parent (a changed getppid()), the parent the test shell, by pid, since a
 * subshell stands between them.  No descriptor: the server has none to spare. */
static pid_t g_starter; static int g_by_ppid; static pid_t g_server;
static void *watcher(void *arg) {
    (void)arg;
    while (g_by_ppid ? getppid() == g_starter
                     : (kill(g_starter, 0) == 0 || errno != ESRCH)) poll(NULL, 0, 100);
    if (g_server > 0) kill(g_server, SIGKILL);
    _exit(97);
}
static void watch_starter(pid_t starter, int by_ppid) {
    pthread_t th;
    g_starter = starter; g_by_ppid = by_ppid;
    if (starter > 0 && pthread_create(&th, NULL, watcher, NULL) != 0) _exit(96);
}

/* ── child ──────────────────────────────────────────────────────────── */
/* Is fd a bound, unconnected TCP socket (a listener, or about to be)?
 * SO_ACCEPTCONN would say "listening" outright, but Darwin does not have it. */
static int candidate(int fd) {
    int type = 0; socklen_t tl = sizeof type;
    struct sockaddr_in a, p; socklen_t al = sizeof a, pl = sizeof p;
    if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) != 0 || type != SOCK_STREAM) return 0;
    if (getsockname(fd, (struct sockaddr *)&a, &al) != 0 || a.sin_family != AF_INET || !a.sin_port) return 0;
    if (getpeername(fd, (struct sockaddr *)&p, &pl) == 0 || errno != ENOTCONN) return 0;
    return ntohs(a.sin_port);
}
/* The server is listening AND idle: a connection to it is accepted, and the
 * server's close of it (end of stream here) means the descriptor it used is
 * free again before the table is filled. */
static int listening_idle(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return 0; }
    shutdown(s, SHUT_WR);
    char b[256];
    while (read(s, b, sizeof b) > 0) { }
    close(s);
    return 1;
}
static int g_hold;                          /* section e: never find the port */
static void *helper(void *arg) {
    (void)arg;
    int port = 0;
    while (g_hold) poll(NULL, 0, 10);
    while (!port) {                         /* the listener appearing is the event */
        for (int fd = 3; fd < LIMIT && !port; fd++) {
            int p = candidate(fd);
            if (p && listening_idle(p)) port = p;
        }
        if (!port) poll(NULL, 0, 10);
    }
    char msg[32]; int n = snprintf(msg, sizeof msg, "%d\n", port);
    if (write(g_rep, msg, (size_t)n) != n) _exit(90);
    static int held[LIMIT]; int nheld = 0;
    char c;
    while (read(g_ctl, &c, 1) == 1) {
        if (c == 'F') { int d; while ((d = dup(g_ctl)) >= 0) held[nheld++] = d; }
        else if (c == 'R' && nheld) close(held[--nheld]);
        if (write(g_rep, "K", 1) != 1) _exit(91);
    }
    _exit(0);
}
static TkRouteResp h_hi(TkRouteCtx ctx) { (void)ctx; return router_resp_ok("hi", "text/plain"); }
static void tls_cb(TlsConn c) { tls_close(c); }

static void child(const char *mode) {
    char *grant[] = { (char *)"probe", (char *)"--allow-net", NULL };   /* the binds are gated */
    tk_cap_init(2, grant);
    struct rlimit rl = { LIMIT, LIMIT };
    if (setrlimit(RLIMIT_NOFILE, &rl) != 0) _exit(92);
    pthread_t th;
    if (pthread_create(&th, NULL, helper, NULL) != 0) _exit(93);
    if (!strcmp(mode, "http")) {
        http_serve(0);
    } else if (!strcmp(mode, "router")) {
        TkRouter *r = router_new();
        router_get(r, "/hi", h_hi);
        router_serve(r, "127.0.0.1", 0);
    } else {
        TlsKeypairResult kp = tls_gen_self_signed("localhost", 1);
        if (kp.is_err) _exit(94);
        TlsConfig cfg; memset(&cfg, 0, sizeof cfg);
        cfg.cert_pem = kp.cert_pem; cfg.key_pem = kp.key_pem;
        tls_listen(0, cfg, tls_cb);
    }
    fprintf(stderr, "SERVER-RETURNED\n");
    _exit(95);
}

/* ── parent ─────────────────────────────────────────────────────────── */
static char g_err[16384]; static size_t g_errn;
static int g_errfd = -1;
/* Read the child's stderr until `want` appears (or, want NULL, what is there). */
static int err_until(const char *want) {
    for (;;) {
        g_err[g_errn] = '\0';
        if (want && strstr(g_err, want)) return 1;
        struct pollfd pf = { g_errfd, POLLIN, 0 };
        int n = poll(&pf, 1, want ? g_guard_ms : 0);
        if (n <= 0) return want ? 0 : 1;
        ssize_t r = read(g_errfd, g_err + g_errn, sizeof g_err - 1 - g_errn);
        if (r <= 0) return want ? 0 : 1;
        g_errn += (size_t)r;
    }
}
static int cmd(char c) {
    char k;
    if (write(g_ctl, &c, 1) != 1) return 0;
    struct pollfd pf = { g_rep, POLLIN, 0 };
    if (poll(&pf, 1, g_guard_ms) <= 0) return 0;
    return read(g_rep, &k, 1) == 1 && k == 'K';
}
static int dial(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { close(s); return -1; }
    return s;
}
/* Send a request (http/router) and read to end of stream; "" on EOF/reset. */
static int exchange(int port, int send_req, char *out, size_t cap) {
    int s = dial(port);
    if (s < 0) { snprintf(out, cap, "connect refused"); return -1; }
    const char req[] = "GET /hi HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
    if (send_req) (void)send(s, req, sizeof req - 1, 0);
    size_t n = 0;
    for (;;) {
        struct pollfd pf = { s, POLLIN, 0 };
        if (poll(&pf, 1, g_guard_ms) <= 0) { close(s); snprintf(out, cap, "no answer (hang guard)"); return -2; }
        ssize_t r = recv(s, out + n, cap - 1 - n, 0);
        if (r <= 0) break;
        n += (size_t)r;
        if (n >= cap - 1) break;
    }
    out[n] = '\0';
    close(s);
    return 0;
}
static int count(const char *hay, const char *needle) {
    int c = 0; for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) c++;
    return c;
}

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    const char *mode = argv[1];             /* MODE [GUARD-SECS [SHELL-PID [hold]]] */
    if (argc > 2) g_guard_ms = atoi(argv[2]) * 1000;
    g_hold = argc > 4;
    int is_tls = !strcmp(mode, "tls");
    signal(SIGPIPE, SIG_IGN);
    int ctl[2], rep[2], ep[2];
    if (pipe(ctl) || pipe(rep) || pipe(ep)) return 3;
    pid_t self = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        watch_starter(self, 1);
        alarm((unsigned)(g_guard_ms / 1000 * 20));   /* fork() clears run_test.sh's */
        close(ctl[1]); close(rep[0]); close(ep[0]);
        dup2(ep[1], 2); close(ep[1]);
        g_ctl = ctl[0]; g_rep = rep[1];
        child(mode);
    }
    g_server = pid;
    if (argc > 3) watch_starter((pid_t)atoi(argv[3]), 0);
    close(ctl[0]); close(rep[1]); close(ep[1]);
    g_ctl = ctl[1]; g_rep = rep[0]; g_errfd = ep[0];
    if (g_hold) { printf("%d %d\n", (int)self, (int)pid); fflush(stdout); }

    char line[32] = {0}; size_t ln = 0; int port = 0;
    while (ln < sizeof line - 1) {
        struct pollfd pf = { g_rep, POLLIN, 0 };
        if (poll(&pf, 1, g_guard_ms) <= 0 || read(g_rep, line + ln, 1) != 1) break;
        if (line[ln++] == '\n') { port = atoi(line); break; }
    }
    if (!port) {
        int st0 = 0;
        kill(pid, SIGKILL); waitpid(pid, &st0, 0);
        while (g_errn < sizeof g_err - 1) {   /* the child is gone: read to EOF */
            ssize_t r = read(g_errfd, g_err + g_errn, sizeof g_err - 1 - g_errn);
            if (r <= 0) break;
            g_errn += (size_t)r;
        }
        g_err[g_errn] = '\0';
        printf("no-listener (child status 0x%x)\n%s", st0, g_err);
        return 1;
    }

    int ok_a = 1, ok_c = 0, n503 = 0;
    char buf[4096];
    if (!cmd('F')) { printf("fill-failed\n"); ok_a = 0; }
    for (int i = 0; i < 3 && ok_a; i++) {
        /* Refused at once: a 503 (http, router), or end of stream -- the
         * server's close (tls), or on Darwin the kernel's, which discards a
         * connection whose accept() failed EMFILE instead of keeping it. */
        int rc = exchange(port, !is_tls, buf, sizeof buf);
        int is503 = rc == 0 && !strncmp(buf, "HTTP/1.1 503", 12);
        n503 += is503;
        if (!(rc == 0 && (buf[0] == '\0' || (!is_tls && is503)))) {
            char *e = strstr(buf, "\r\n"); if (e) *e = '\0';
            printf("a: connection %d not refused: %s\n", i + 1, buf); ok_a = 0;
        }
    }
    if (ok_a) printf("a: 3 refused, %d with a 503\n", n503);
    err_until(NULL);
    char exh[64]; snprintf(exh, sizeof exh, "kind=accept_fd_exhausted server=%s errno=EMFILE", is_tls ? "tls" : mode);
    printf("b: %d exhausted line(s)%s\n", count(g_err, "kind=accept_fd_exhausted"), strstr(g_err, exh) ? " naming the server" : "");
    if (cmd('R')) {
        if (is_tls) {
            int s = dial(port);
            ok_c = s >= 0 && err_until("kind=accept_resumed");
            if (s >= 0) close(s);
            printf("c: %s\n", ok_c ? "accepted" : "not accepted");
        } else {
            exchange(port, 1, buf, sizeof buf);
            char *e = strstr(buf, "\r\n"); if (e) *e = '\0';
            err_until("kind=accept_resumed");
            printf("c: served %s\n", buf);
        }
    } else printf("c: free-failed\n");
    /* refused=K counts the connections the server itself refused: every
     * 503, and for tls every close (Darwin's kernel refuses them first). */
    char res[64]; snprintf(res, sizeof res, "kind=accept_resumed server=%s refused=", is_tls ? "tls" : mode);
    const char *rp = strstr(g_err, res);
    printf("c: %d resumed line(s)%s\n", count(g_err, "kind=accept_resumed"),
           rp && (is_tls || atoi(rp + strlen(res)) == n503) ? " counting the refusals" : "");
    kill(pid, SIGKILL);
    struct rusage ru; int st;
    wait4(pid, &st, 0, &ru);
    double cpu = ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
    printf("d: cpu %s\n", cpu < 2.0 ? "under 2 s" : "2 s or more (spinning)");
    if (strstr(g_err, "SERVER-RETURNED")) printf("server returned\n");
    fprintf(stderr, "%s", g_err);
    return 0;
}
EOF

OSSL_CFLAGS=""; OSSL_LIBS=""
if pkg-config --exists openssl 2>/dev/null; then
    OSSL_CFLAGS="$(pkg-config --cflags openssl)"; OSSL_LIBS="$(pkg-config --libs openssl)"
else
    for pfx in /opt/homebrew /opt/homebrew/opt/openssl /usr/local/opt/openssl; do
        if [ -f "${pfx}/include/openssl/ssl.h" ]; then
            OSSL_CFLAGS="-I${pfx}/include"; OSSL_LIBS="-L${pfx}/lib -lssl -lcrypto"; break
        fi
    done
    if [ -z "${OSSL_LIBS}" ] && [ -f /usr/include/openssl/ssl.h ]; then OSSL_LIBS="-lssl -lcrypto"; fi
fi
if [ -z "${OSSL_LIBS}" ]; then
    echo "CONFORM-SKIP: OpenSSL not installed (tls.listen and the http TLS path need it)"; exit 0
fi
# -Werror: the three loops' code is compiled here with the warnings on.
PCF=(-std=c99 -D_GNU_SOURCE -DTK_HAVE_OPENSSL -Wall -Wextra -Werror -Wno-deprecated-declarations -I"${S}" ${OSSL_CFLAGS})
PLINK="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --cc "${CC}" \
        --objects http router tls -- "${PCF[@]}" 2>probe.ls)" || PLINK=""
PLS=(); while IFS= read -r l; do [ -n "$l" ] && PLS+=("$l"); done <<< "${PLINK}"
if [ -z "${PLINK}" ]; then
    fail "probe: stdlib link set failed"; sed 's/^/      | /' probe.ls | head -5
    echo "C2423: ${PASS} passed, ${FAIL} failed"; exit 1
fi
LFL="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --stdlib "${S}" --tkc "${TKC}" --flags http router tls 2>/dev/null)" || LFL=""
LF=(); while IFS= read -r l; do [ -n "$l" ] && LF+=("$l"); done <<< "${LFL}"
if ! tk_build "${CC}" "${PCF[@]}" -o probe probe.c "${PLS[@]}" ${LF[@]+"${LF[@]}"} ${OSSL_LIBS} -lz -lpthread -lm >probe.cl 2>&1; then
    fail "probe: compile"; sed 's/^/      | /' probe.cl | head -10
    echo "C2423: ${PASS} passed, ${FAIL} failed"; exit 1
fi

GUARD="$(( TK_RUN_SECS / 5 > 5 ? TK_RUN_SECS / 5 : 5 ))"
for m in http router tls; do
    tk_run ./probe "${m}" "${GUARD}" "$$" > "out_${m}.txt" 2> "err_${m}.txt" & wait "$!"; rc=$?
    out="$(cat "out_${m}.txt")"
    show() { sed 's/^/      | /' "out_${m}.txt"; grep DIAGNOSTIC "err_${m}.txt" | sed 's/^/      ! /' | head -6; }
    if [ "${rc}" -ne 0 ]; then fail "${m}: probe rc $(tk_rc "${rc}")"; show; continue; fi
    # Linux keeps the connection queued when accept() fails EMFILE (the
    # spin), so there the server must answer each one with its 503.
    want_a="a: 3 refused, [0-3] with a 503"
    [ "$(uname -s)" = Linux ] && [ "${m}" != tls ] && want_a="a: 3 refused, 3 with a 503"
    grep -qx "${want_a}" <<< "${out}" \
        && pass "${m} a: three connections refused at once with the table full" \
        || { fail "${m} a: not refused (want '${want_a}')"; show; }
    grep -qx "b: 1 exhausted line(s) naming the server" <<< "${out}" \
        && pass "${m} b: one accept_fd_exhausted line, naming ${m} and EMFILE" \
        || { fail "${m} b: exhausted line"; show; }
    case "${m}" in
        http)   want="c: served HTTP/1.1 404 Not Found" ;;
        router) want="c: served HTTP/1.1 200 OK" ;;
        tls)    want="c: accepted" ;;
    esac
    if grep -qx "${want}" <<< "${out}" && grep -qx "c: 1 resumed line(s) counting the refusals" <<< "${out}"; then
        pass "${m} c: served again once a descriptor freed; one accept_resumed counting the refusals"
    else fail "${m} c: resume (want '${want}')"; show; fi
    grep -qx "d: cpu under 2 s" <<< "${out}" \
        && pass "${m} d: no spin (child CPU under 2 s)" \
        || { fail "${m} d: cpu"; show; }
done

# e. (127.693) kill the starter; the servers and probes must go by themselves.
# held NAME SHELL-PID: start a probe that never finds its port; sets HP HS to
# the probe's and its server's pid.
held() {
    # its own guard outlasts gone's wait, so only the watcher can end it in time
    ./probe http "$(( TK_RUN_SECS * 2 ))" "$2" hold > "$1" 2>/dev/null &
    disown "$!"                                    # no "Killed" job report
    tk_wait_until "$!" tk_nonempty "$1" || return 1
    read -r HP HS < "$1"
}
# gone NAME PID: PID exits; if it does not, say so and stop it (it is ours).
gone() {
    if tk_wait_exit "$2"; then pass "$1"
    else fail "$1: pid $2 still running"; kill -9 "$2" 2>/dev/null; fi
}
if held e1 "$$"; then
    kill -9 "${HP}"
    gone "e: the probe SIGKILLed: its server exits" "${HS}"
else fail "e: probe did not start"; fi
sleep 1000 & shell=$!                              # stands for the test shell
disown "${shell}"
if held e2 "${shell}"; then
    kill -9 "${shell}"
    gone "e: the test shell gone: the probe exits" "${HP}"
    gone "e: the test shell gone: its server exits" "${HS}"
else fail "e: probe did not start"; kill -9 "${shell}" 2>/dev/null; fi

echo "------------------------------------------------------------"
echo "C2423: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
