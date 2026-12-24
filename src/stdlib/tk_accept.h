/* SPDX-License-Identifier: MIT */
/*
 * tk_accept.h -- accept() on a server's listener without spinning or going
 * silent when the descriptor table is full (story 127.597).
 *
 * THE PROBLEM.  accept() fails with EMFILE (this process is at
 * RLIMIT_NOFILE) or ENFILE (the system table is full) WITHOUT taking the
 * pending connection off the queue, so the listener stays readable.  The
 * three accept loops reacted three ways, all wrong:
 *   http.c serve_accept_loop()  poll() -> accept() fails -> poll() returns at
 *                               once: 100% CPU, nothing written, until a
 *                               descriptor frees (which in a one-connection-
 *                               at-a-time worker may be never);
 *   router.c router_serve()     blocking accept() fails -> `continue`: the
 *                               same spin;
 *   tls.c tls_listen()          accept() fails -> break: the server returns
 *                               and stops listening, with no word said.
 *
 * THE BEHAVIOUR (one rule for the three loops).  The classic reserve
 * descriptor: each loop holds one spare descriptor.  When accept() fails with
 * EMFILE or ENFILE the loop closes the spare, accepts the waiting connection
 * into the slot that frees, refuses it (plain HTTP: a 503 with
 * `Connection: close`; TLS: a close, as no handshake can be afforded) and
 * takes the spare back (when the spare can be taken back beside that
 * connection, a descriptor has freed meanwhile, and it is served instead).
 * Each pending connection is therefore one event and
 * one refusal, the listener stops being readable, and the loop sleeps in
 * poll()/accept() until the next connection: no spin, no timer.  The client
 * learns at once that the server is out of descriptors instead of waiting in
 * a backlog that nothing is draining.  When descriptors free, the next
 * accept() succeeds and the server serves as before.
 *
 * Every episode is reported on stderr, once at each end, in the server's
 * DIAGNOSTIC form (stderr is unbuffered; nothing is written per refusal):
 *
 *   DIAGNOSTIC: kind=accept_fd_exhausted server=S errno=EMFILE limit=N
 *   DIAGNOSTIC: kind=accept_resumed server=S refused=K
 *
 * S is http, router or tls; N the soft RLIMIT_NOFILE; K the connections
 * refused during the episode.
 *
 * WAIT FIRST, THEN ACCEPT (127.720).  The listener must be non-blocking and
 * accept() called only once it is readable.  Linux's accept() takes a
 * descriptor before it looks for a connection, so on a blocking listener a
 * full table fails EMFILE at once with nobody connecting (the loop spins),
 * and a call already blocked holds a descriptor taken before the table
 * filled (that connection is served, not refused).  http.c polls the listener
 * with its self-pipe; the loops with nothing else to wait on (router.c,
 * tls.c) use tk_accept_wait() below.
 *
 * NO SPARE.  If the spare cannot be taken back (another thread of the
 * process took the slot first) or the failure is ENOBUFS/ENOMEM (kernel
 * memory, which no descriptor frees), there is no event to wait for: the
 * loop waits TK_ACCEPT_BACKOFF_MS on its wakeup source (the http loop's
 * self-pipe, so a SIGTERM still lands at once) and tries again, taking the
 * spare first.  A bounded wait in that case only -- it is never the normal
 * path, and it is a wait, not a verdict.
 *
 * Single-owner: a TkAcceptGuard belongs to the one thread running its accept
 * loop.  Pre-fork workers each have their own (it is created in the loop).
 */
#ifndef TK_ACCEPT_H
#define TK_ACCEPT_H

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define TK_ACCEPT_BACKOFF_MS 100

/* The plain-HTTP refusal: the server is up but cannot take this connection. */
#define TK_ACCEPT_REFUSAL_503 \
    "HTTP/1.1 503 Service Unavailable\r\nContent-Type: text/plain\r\n" \
    "Content-Length: 40\r\nConnection: close\r\nRetry-After: 1\r\n\r\n" \
    "server out of file descriptors; refused\n"

typedef struct {
    int                spare;      /* the reserve descriptor, -1 when none   */
    int                exhausted;  /* 1 while an episode is in progress      */
    unsigned long long refused;    /* connections refused in this episode    */
    const char        *server;     /* "http" / "router" / "tls"              */
    const char        *refusal;    /* bytes written before the close, or NULL */
    size_t             refusal_len;
} TkAcceptGuard;

/* The spare is a duplicate of stderr (or stdin, or /dev/null when both are
 * closed): what it refers to does not matter, only that it holds a slot.
 * Close-on-exec, so a handler that runs a program does not leak it. */
static inline int tk_accept_take_spare(void)
{
    int fd = fcntl(STDERR_FILENO, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 0);
    if (fd < 0) fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    return fd;
}

static inline void tk_accept_guard_init(TkAcceptGuard *g, const char *server,
                                        const char *refusal)
{
    g->spare     = tk_accept_take_spare();
    g->exhausted = 0;
    g->refused   = 0;
    g->server    = server;
    g->refusal   = refusal;
    g->refusal_len = 0;   /* a C literal: counted once, here */
    while (refusal && refusal[g->refusal_len]) g->refusal_len++;
}

static inline void tk_accept_guard_close(TkAcceptGuard *g)
{
    if (g->spare >= 0) close(g->spare);
    g->spare = -1;
}

static inline void tk_accept_report_start(TkAcceptGuard *g, int err)
{
    struct rlimit rl;
    char lim[32];
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
        snprintf(lim, sizeof lim, "%llu", (unsigned long long)rl.rlim_cur);
    else
        snprintf(lim, sizeof lim, "unlimited");
    fprintf(stderr, "DIAGNOSTIC: kind=accept_fd_exhausted server=%s errno=%s limit=%s\n",
            g->server,
            err == EMFILE ? "EMFILE" : err == ENFILE ? "ENFILE"
          : err == ENOBUFS ? "ENOBUFS" : "ENOMEM", lim);
    fflush(stderr);
}

/* A connection was accepted: end the episode, if one is in progress. */
static inline void tk_accept_report_end(TkAcceptGuard *g)
{
    if (!g->exhausted) return;
    fprintf(stderr, "DIAGNOSTIC: kind=accept_resumed server=%s refused=%llu\n",
            g->server, g->refused);
    fflush(stderr);
    g->exhausted = 0;
    g->refused   = 0;
}

/* Refuse the connection on fd: say why (best effort, never blocking, never
 * SIGPIPE), stop sending, take what the client already sent so the close is
 * a FIN rather than a reset that could discard the answer, and close. */
static inline void tk_accept_refuse(TkAcceptGuard *g, int fd)
{
#ifdef SO_NOSIGPIPE
    int on = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
#ifdef MSG_NOSIGNAL
    const int fl = MSG_NOSIGNAL | MSG_DONTWAIT;
#else
    const int fl = MSG_DONTWAIT;
#endif
    if (g->refusal) (void)send(fd, g->refusal, g->refusal_len, fl);
    (void)shutdown(fd, SHUT_WR);
    char sink[4096];
    for (int i = 0; i < 4 && recv(fd, sink, sizeof sink, MSG_DONTWAIT) > 0; i++) { }
    close(fd);
}

/*
 * tk_accept -- accept() on srv through the guard.
 *
 * Returns the accepted descriptor, or -1 with errno set.  On -1 the caller
 * goes back to waiting for the listener (EAGAIN, EINTR, ECONNABORTED: as
 * before), except that *wait_ms is set > 0 when the loop must first wait
 * that long on its wakeup source (the no-spare case above); it is 0
 * otherwise.  EMFILE/ENFILE are handled here and returned as EAGAIN: the
 * pending connection has been refused, so the listener is not left readable.
 */
static inline int tk_accept(TkAcceptGuard *g, int srv, struct sockaddr *addr,
                            socklen_t *alen, int *wait_ms)
{
    const socklen_t cap = alen ? *alen : 0;
    *wait_ms = 0;
    if (g->spare < 0) g->spare = tk_accept_take_spare();
    int fd = accept(srv, addr, alen);
    if (fd >= 0) {
        tk_accept_report_end(g);
        return fd;
    }
    int err = errno;
    if (err != EMFILE && err != ENFILE && err != ENOBUFS && err != ENOMEM) {
        errno = err;
        return -1;
    }
    if (!g->exhausted) {
        g->exhausted = 1;
        tk_accept_report_start(g, err);
    }
    if ((err == EMFILE || err == ENFILE) && g->spare >= 0) {
        close(g->spare);
        g->spare = -1;
        /* Only if a connection is still waiting: on a blocking listener an
         * accept() with none would block holding no spare, and then refuse a
         * connection that arrived after descriptors freed. */
        struct pollfd pf;
        pf.fd = srv; pf.events = POLLIN; pf.revents = 0;
        if (poll(&pf, 1, 0) > 0 && (pf.revents & POLLIN)) {
            if (alen) *alen = cap;
            int c = accept(srv, addr, alen);
            if (c >= 0) {
                /* Descriptors may have freed since the first accept() failed.
                 * If the spare can be taken back beside this connection they
                 * have, and the connection is served, not refused. */
                g->spare = tk_accept_take_spare();
                if (g->spare >= 0) { tk_accept_report_end(g); return c; }
                tk_accept_refuse(g, c);
                g->refused++;
            }
        }
        if (g->spare < 0) g->spare = tk_accept_take_spare();
        if (g->spare >= 0) { errno = EAGAIN; return -1; }
    }
    *wait_ms = TK_ACCEPT_BACKOFF_MS;
    errno = EAGAIN;
    return -1;
}

/* Set or clear O_NONBLOCK; 0, or -1 with errno set. */
static inline int tk_accept_set_nonblock(int fd, int on)
{
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0) return -1;
    return fcntl(fd, F_SETFL, on ? (fl | O_NONBLOCK) : (fl & ~O_NONBLOCK));
}

/* accept() failures that belong to one connection, or to a signal, and not to
 * the listener: wait for the next connection.  Linux passes an error already
 * pending on the new socket through accept(); accept(2) lists these and says
 * to retry them. */
static inline int tk_accept_transient(int e)
{
    if (e == EINTR || e == EAGAIN || e == EWOULDBLOCK || e == ECONNABORTED) return 1;
#ifdef EPROTO
    if (e == EPROTO) return 1;
#endif
#ifdef __linux__
    if (e == ENETDOWN || e == ENOPROTOOPT || e == EHOSTDOWN || e == ENONET ||
        e == EHOSTUNREACH || e == EOPNOTSUPP || e == ENETUNREACH || e == EPERM) return 1;
#endif
    return 0;
}

/*
 * tk_accept_wait -- the next connection on srv, for a loop that waits on
 * nothing else (127.720; "WAIT FIRST, THEN ACCEPT" above).
 *
 * srv must have been made non-blocking with tk_accept_set_nonblock().
 * Returns a blocking descriptor (BSD and Darwin copy O_NONBLOCK from the
 * listener), or -1 with errno set when accept() fails for a reason that
 * waiting does not cure.  Exhaustion, a signal and a connection that went away
 * before it was accepted are handled here.
 */
static inline int tk_accept_wait(TkAcceptGuard *g, int srv,
                                 struct sockaddr *addr, socklen_t *alen)
{
    const socklen_t cap = alen ? *alen : 0;
    for (;;) {
        struct pollfd pf;
        pf.fd = srv; pf.events = POLLIN; pf.revents = 0;
        if (poll(&pf, 1, -1) < 0) {
            if (errno == EINTR || errno == EAGAIN) continue;
            return -1;
        }
        int wait_ms = 0;
        if (alen) *alen = cap;
        int fd = tk_accept(g, srv, addr, alen, &wait_ms);
        if (fd >= 0) {
            (void)tk_accept_set_nonblock(fd, 0);
            return fd;
        }
        int e = errno;
        if (wait_ms) { (void)poll(NULL, 0, wait_ms); continue; }  /* "NO SPARE" */
        if (tk_accept_transient(e)) continue;
        errno = e;
        return -1;
    }
}

#endif /* TK_ACCEPT_H */
