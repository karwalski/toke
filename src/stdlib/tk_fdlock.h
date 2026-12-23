#ifndef TK_FDLOCK_H
#define TK_FDLOCK_H
/*
 * tk_fdlock.h -- one output call to a descriptor is one unit (story 127.576;
 * docs/spec/semantics.md 7.1.8, ADR-0017 owner resolution 7).
 *
 * A writer that loops over write(2) / send(2) -- because a pipe or socket
 * takes part of a long buffer -- must not let another thread's write land
 * between two of its calls, or a line is torn.  The kernel does not promise
 * that: a pipe write is atomic only up to PIPE_BUF bytes (512 on Darwin,
 * 4096 on Linux), and a stream socket makes no promise at all.  So every
 * stdlib writer of a descriptor holds that descriptor's mutex for its whole
 * loop:
 *
 *   tk_fd_lock(fd)    take fd's mutex.  For fd 1 / fd 2 it also takes the
 *                     stdio lock of stdout / stderr and flushes that stream,
 *                     so the bytes land after everything io.print & co. have
 *                     already been given, never inside a line stdio has half
 *                     written out.  Lock order: the fd mutex, then the stdio
 *                     lock; no stdio writer takes an fd mutex, so there is no
 *                     cycle.
 *   tk_fd_unlock(fd)  release in the reverse order.
 *
 * One mutex PER DESCRIPTOR, not a striped table: with stripes, a write
 * blocked on a full pipe (fd 5, whose reader is another task) would hold the
 * stripe that task needs to write fd 69 -- a deadlock the program did not
 * write.  Mutexes live in chunks of 1024, allocated the first time a
 * descriptor in that range writes, for descriptors below 65536; a higher one
 * shares the mutex of fd % 65536 (documented in docs/stdlib/os.md).  An
 * allocation failure leaves the write unlocked rather than failing it.
 *
 * The table is shared by every translation unit that includes this header:
 * its globals are weak definitions (as capabilities.c's baked-grant symbols
 * are), so the linker keeps one copy whether the program links os.c, net.c,
 * ws.c or all of them -- and a harness that links ws.c alone still builds.
 *
 * The lock serialises writers in THIS process.  Another process writing the
 * same pipe or socket is bound only by what the kernel promises (PIPE_BUF).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#define TK_FDLOCK_CHUNK  1024
#define TK_FDLOCK_CHUNKS 64      /* descriptors below 65536 get their own */

__attribute__((weak)) pthread_mutex_t  tk_fdlock_guard = PTHREAD_MUTEX_INITIALIZER;
__attribute__((weak)) pthread_mutex_t *tk_fdlock_chunk[TK_FDLOCK_CHUNKS];

static inline pthread_mutex_t *tk_fdlock_of(int fd)
{
    if (fd < 0) return NULL;
    unsigned u = (unsigned)fd % (TK_FDLOCK_CHUNK * TK_FDLOCK_CHUNKS);
    unsigned c = u / TK_FDLOCK_CHUNK;
    pthread_mutex_t *m = NULL;
    pthread_mutex_lock(&tk_fdlock_guard);
    if (!tk_fdlock_chunk[c]) {
        pthread_mutex_t *nc = (pthread_mutex_t *)malloc(sizeof *nc * TK_FDLOCK_CHUNK);
        if (nc) {
            for (unsigned i = 0; i < TK_FDLOCK_CHUNK; i++) pthread_mutex_init(&nc[i], NULL);
            tk_fdlock_chunk[c] = nc;
        }
    }
    if (tk_fdlock_chunk[c]) m = &tk_fdlock_chunk[c][u % TK_FDLOCK_CHUNK];
    pthread_mutex_unlock(&tk_fdlock_guard);
    return m;
}

static inline FILE *tk_fdlock_stdio(int fd)
{
    return fd == 1 ? stdout : fd == 2 ? stderr : NULL;
}

static inline void tk_fd_lock(int fd)
{
    pthread_mutex_t *m = tk_fdlock_of(fd);
    FILE *f = tk_fdlock_stdio(fd);
    if (m) pthread_mutex_lock(m);
    if (f) { flockfile(f); (void)fflush(f); }
}

static inline void tk_fd_unlock(int fd)
{
    pthread_mutex_t *m = tk_fdlock_of(fd);
    FILE *f = tk_fdlock_stdio(fd);
    if (f) funlockfile(f);
    if (m) pthread_mutex_unlock(m);
}

#endif /* TK_FDLOCK_H */
