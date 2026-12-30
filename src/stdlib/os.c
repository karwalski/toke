/* SPDX-License-Identifier: MIT */
/*
 * os.c — std.os standard library module.
 *
 * Thin POSIX syscall bridge: each function is a minimal wrapper around
 * the corresponding POSIX call, converting between i64 and native types.
 *
 * Story: 74.2.1
 */

#include "os.h"
#include "capabilities.h"   /* 124.4c2: fs/env capability gates */
#include "tk_exitfail.h"    /* 127.231: os.exit(0) keeps a recorded failure */
#include "tk_fdlock.h"      /* 127.576: one os.write is one unit */

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>

/* ── File operations ─────────────────────────────────────────────── */

int64_t tk_os_open(int64_t path, int64_t flags, int64_t mode) {
    /* 124.4c2: gate by access mode — reads need FS_READ, any write/create/
     * truncate/append needs FS_WRITE (O_RDWR needs both). */
    int af = (int)flags & O_ACCMODE;
    const char *p = (const char *)(intptr_t)path;
    if (af == O_RDONLY || af == O_RDWR) TK_REQUIRE_PATH(TK_CAP_FS_READ, p);
    if (af == O_WRONLY || af == O_RDWR ||
        ((int)flags & (O_CREAT | O_TRUNC | O_APPEND))) TK_REQUIRE_PATH(TK_CAP_FS_WRITE, p);
    /* AMB-07: do not follow a symlink on the final component. A caller who
     * genuinely needs to open a symlink must clear this via a future opt-out. */
    return (int64_t)open((const char *)(intptr_t)path,
                         (int)flags | O_NOFOLLOW, (mode_t)mode);
}

int64_t tk_os_close(int64_t fd) {
    return (int64_t)close((int)fd);
}

/* AMB-08: os.read(fd, count) -> str. Allocates and returns the bytes read (as a
 * caller-owned string), instead of the old (fd, buf:i64, count) form that cast a
 * caller-supplied integer straight to a buffer pointer (arbitrary OOB read/write
 * primitive). Mirrors file.read. Returns "" on error. Note: NUL-terminated, so
 * embedded-NUL binary data is a known limitation (a [byte] variant is a follow-up). */
/* 135.23: os.read is "ownership": "caller" too; its failure paths returned
 * the string literal "", which a caller that frees its result cannot free. */
static int64_t os_empty_owned(void);
int64_t tk_os_read(int64_t fd, int64_t count) {
    if (count < 0) return os_empty_owned();
    char *buf = malloc((size_t)count + 1);
    if (!buf) return os_empty_owned();
    ssize_t n = read((int)fd, buf, (size_t)count);
    if (n < 0) { free(buf); return os_empty_owned(); }
    buf[n] = '\0';
    return (int64_t)(intptr_t)buf;
}

/* AMB-08: os.write takes a str, never a caller-supplied pointer.
 *
 * 121.70 (3): os_write_all is the core; tk_os_write_w (os_glue.c) is the
 * toke-facing wrapper that reports its failure through the error slot.  The
 * old tk_os_write here made ONE write(2) and returned 0 on error, so:
 *   - a short write (a pipe or socket taking part of the buffer, a write
 *     interrupted after some bytes) silently dropped the rest; the caller
 *     had to compare the count with the length and loop, and nothing told
 *     it to;
 *   - EINTR (a signal before any byte moved) was a failure, not a retry;
 *   - a failure returned 0, which a write of "" also returns, so an error
 *     was indistinguishable from a zero-byte write.
 * This loops until every byte is written, retries EINTR, and reports the
 * errno with the count that did reach the descriptor.  EAGAIN on a
 * non-blocking descriptor is an error, not a retry: spinning on it would be
 * a busy-wait the caller did not ask for.
 *
 * 127.576: the loop runs under fd's lock (tk_fdlock.h), so another task's
 * os.write (or net.write, ws.send ...) to the same descriptor cannot land
 * between two of its write(2) calls, and on fd 1 / fd 2 it lands between two
 * whole io.print calls, not inside a line stdio has half written. */
OsWriteResult os_write_all(int fd, const char *s, size_t len) {
    OsWriteResult r = {0, 0};
    tk_fd_lock(fd);
    while ((size_t)r.written < len) {
        ssize_t n = write(fd, s + r.written, len - (size_t)r.written);
        if (n < 0) {
            if (errno == EINTR) continue;
            r.err = errno;
            break;
        }
        if (n == 0) {          /* no progress and no errno: do not spin */
            r.err = EIO;
            break;
        }
        r.written += (int64_t)n;
    }
    tk_fd_unlock(fd);
    return r;
}

int64_t tk_os_lseek(int64_t fd, int64_t offset, int64_t whence) {
    return (int64_t)lseek((int)fd, (off_t)offset, (int)whence);
}

int64_t tk_os_stat(int64_t path) {
    TK_REQUIRE_PATH(TK_CAP_FS_READ, (const char *)(intptr_t)path);
    struct stat st;
    int rc = stat((const char *)(intptr_t)path, &st);
    if (rc != 0) return (int64_t)-1;
    return (int64_t)st.st_size;
}

int64_t tk_os_unlink(int64_t path) {
    TK_REQUIRE_PATH(TK_CAP_FS_WRITE, (const char *)(intptr_t)path);
    return (int64_t)unlink((const char *)(intptr_t)path);
}

int64_t tk_os_rename(int64_t oldpath, int64_t newpath) {
    TK_REQUIRE_PATH(TK_CAP_FS_WRITE, (const char *)(intptr_t)oldpath);   /* 138.19: both ends */
    TK_REQUIRE_PATH(TK_CAP_FS_WRITE, (const char *)(intptr_t)newpath);
    return (int64_t)rename((const char *)(intptr_t)oldpath,
                           (const char *)(intptr_t)newpath);
}

int64_t tk_os_mkdir(int64_t path, int64_t mode) {
    TK_REQUIRE_PATH(TK_CAP_FS_WRITE, (const char *)(intptr_t)path);
    return (int64_t)mkdir((const char *)(intptr_t)path, (mode_t)mode);
}

int64_t tk_os_rmdir(int64_t path) {
    TK_REQUIRE_PATH(TK_CAP_FS_WRITE, (const char *)(intptr_t)path);
    return (int64_t)rmdir((const char *)(intptr_t)path);
}

int64_t tk_os_access(int64_t path, int64_t amode) {
    TK_REQUIRE_PATH(TK_CAP_FS_READ, (const char *)(intptr_t)path);
    return (int64_t)access((const char *)(intptr_t)path, (int)amode);
}

/* An empty caller-owned string: a caller that frees the result of a
 * "ownership": "caller" function must be able to free every result, the
 * failure results included (135.23). */
static int64_t os_empty_owned(void) {
    char *e = (char *)calloc(1, 1);
    /* Escapes as an i64 handle the caller frees; cppcheck does not follow
     * a pointer through an integer cast (127.439: false memleak). */
    /* cppcheck-suppress memleak */
    return (int64_t)(intptr_t)(e ? e : "");   /* "" only if calloc(1,1) fails */
}

/* 135.23: os.tki declares os.getcwd "ownership": "caller", and this returned
 * `static char buf[4096]` — a caller that freed it freed a static buffer, two
 * results aliased each other, and a working directory longer than 4095 bytes
 * came back as "".  Each call now returns its own heap string, grown until
 * the path fits; "" (also heap) when getcwd fails for any other reason. */
int64_t tk_os_getcwd(void) {
    size_t cap = 256;
    for (;;) {
        char *buf = (char *)malloc(cap);
        if (!buf) return os_empty_owned();
        if (getcwd(buf, cap)) return (int64_t)(intptr_t)buf;
        free(buf);
        if (errno != ERANGE || cap > ((size_t)1 << 20)) return os_empty_owned();
        cap *= 2;
    }
}

/* ── Process ─────────────────────────────────────────────────────── */

int64_t tk_os_getpid(void) {
    return (int64_t)getpid();
}

int64_t tk_os_exit(int64_t status) {
    /* 127.231: os.exit is _exit() and skips atexit handlers, so a recorded
     * failure (a failed test assertion, a server that did not start) would
     * be lost by os.exit(0).  tk_exitfail_before_exit() does nothing when
     * there is none; otherwise, for a status whose low 8 bits are 0 (0, 256,
     * ...; 127.536), it reports and exits 1. */
    tk_exitfail_before_exit((long long)status);
    if (tk_exit_report) tk_exit_report();   /* 127.529: TK_MEM_STATS */
    fflush(stdout);   /* 127.781: what io.println printed was lost to a pipe or a file */
    _exit((int)status);
    return 0; /* unreachable */
}

/* ── Environment ─────────────────────────────────────────────────── */

/* 121.75: each call returns its own heap copy ("ownership": "caller").  It
 * returned getenv()'s pointer into the process environment, which a later
 * os.setenv of the same name (or another thread's setenv/unsetenv) may free
 * or overwrite: the program's string then read the new value, or freed
 * memory.  An unset name returns an owned "" too, as os.read's failures do
 * (135.23) -- a caller that frees its result cannot free a literal. */
int64_t tk_os_getenv(int64_t name) {
    const char *key = (const char *)(intptr_t)name;
    const char *val = key ? getenv(key) : NULL;
    if (!val) return os_empty_owned();
    char *out = strdup(val);
    /* escapes as an i64 handle (127.439), see os_empty_owned */
    /* cppcheck-suppress memleak */
    return out ? (int64_t)(intptr_t)out : os_empty_owned();
}

int64_t tk_os_setenv(int64_t name, int64_t value) {
    TK_REQUIRE_ENV((const char *)(intptr_t)name);
    return (int64_t)setenv((const char *)(intptr_t)name,
                           (const char *)(intptr_t)value, 1);
}

/* ── Errno ───────────────────────────────────────────────────────── */

int64_t tk_os_errno(void) {
    return (int64_t)errno;
}

/* 121.22 (AMB-11): each call returns its own heap copy.  This returned
 * strerror()'s pointer, and for an errno the C library has no text for,
 * strerror() formats "Unknown error: N" into ONE static buffer: measured on
 * main (macOS), a = os.strerror(9999); b = os.strerror(9998) left a reading
 * "Unknown error: 9998" -- the second call rewrote the first result, and two
 * threads calling it race on that buffer.  strerror_r writes into ours.
 * Its two signatures: glibc with _GNU_SOURCE returns the text (which may not
 * be the buffer); POSIX/XSI (macOS, musl, BSD) returns 0 or an error. */
int64_t tk_os_strerror(int64_t errnum) {
    char buf[256];
    buf[0] = '\0';
    /* 127.439: text is set once per branch; initialising it to buf first was
     * a dead store on glibc (clang deadcode.DeadStores on Linux). */
#if defined(__GLIBC__) && defined(_GNU_SOURCE)
    const char *text = strerror_r((int)errnum, buf, sizeof buf);
    if (!text) text = "";
#else
    const char *text = buf;
    if (strerror_r((int)errnum, buf, sizeof buf) != 0 && buf[0] == '\0')
        snprintf(buf, sizeof buf, "Unknown error: %lld", (long long)errnum);
#endif
    char *out = strdup(text);
    /* escapes as an i64 handle (127.439), see os_empty_owned */
    /* cppcheck-suppress memleak */
    return out ? (int64_t)(intptr_t)out : os_empty_owned();
}

/* ── Constants ───────────────────────────────────────────────────── */

int64_t tk_os_o_rdonly(void)  { return (int64_t)O_RDONLY; }
int64_t tk_os_o_wronly(void)  { return (int64_t)O_WRONLY; }
int64_t tk_os_o_rdwr(void)    { return (int64_t)O_RDWR; }
int64_t tk_os_o_creat(void)   { return (int64_t)O_CREAT; }
int64_t tk_os_o_trunc(void)   { return (int64_t)O_TRUNC; }
int64_t tk_os_o_append(void)  { return (int64_t)O_APPEND; }
int64_t tk_os_o_nofollow(void){ return (int64_t)O_NOFOLLOW; }
int64_t tk_os_stdin_fd(void)  { return (int64_t)STDIN_FILENO; }
int64_t tk_os_stdout_fd(void) { return (int64_t)STDOUT_FILENO; }
int64_t tk_os_stderr_fd(void) { return (int64_t)STDERR_FILENO; }

/* ── 131.38: no-underscore call-name forwarders ─────────────────────────────
 * os.tki (114.22) declares os.ordonly, os.stdinfd, ... ; llvm.c's os table
 * only maps the legacy o_rdonly/stdin_fd spellings, so the documented
 * no-underscore names fell through to the generic tk_os_<method>_w resolver
 * and were unresolved at link time.  Forwarders make both spellings link. */
int64_t tk_os_ordonly_w(void)  { return tk_os_o_rdonly(); }
int64_t tk_os_owronly_w(void)  { return tk_os_o_wronly(); }
int64_t tk_os_ordwr_w(void)    { return tk_os_o_rdwr(); }
int64_t tk_os_ocreat_w(void)   { return tk_os_o_creat(); }
int64_t tk_os_otrunc_w(void)   { return tk_os_o_trunc(); }
int64_t tk_os_oappend_w(void)  { return tk_os_o_append(); }
/* 136.77: O_NOFOLLOW had a C constant (tk_os_o_nofollow, above) and no toke
 * surface -- no .tki export, no header, no doc -- unlike its siblings
 * ocreat/otrunc/oappend.  os.open already ORs O_NOFOLLOW into every open
 * (AMB-07, above), so passing it changes no behaviour; it is exported so a
 * flag set can be spelled and compared in full.  A flag value touches
 * nothing: the fs grant is taken by os.open itself. */
int64_t tk_os_onofollow_w(void) { return tk_os_o_nofollow(); }
int64_t tk_os_stdinfd_w(void)  { return tk_os_stdin_fd(); }
int64_t tk_os_stdoutfd_w(void) { return tk_os_stdout_fd(); }
int64_t tk_os_stderrfd_w(void) { return tk_os_stderr_fd(); }
