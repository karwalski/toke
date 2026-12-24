/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_PROCESS_H
#define TK_STDLIB_PROCESS_H

/*
 * process.h — C interface for the std.process standard library module.
 *
 * Type mappings:
 *   Str         = const char *    (null-terminated UTF-8)
 *   [Str]       = StrArray        (borrowed from str.h)
 *   Handle      = ProcessHandle * (opaque, heap-allocated, caller frees)
 *   i32         = int32_t
 *   bool        = int             (0 = false, 1 = true)
 *   Handle!ProcessErr = SpawnResult
 *   i32!WaitErr       = WaitResult (127.596)
 *   Str!ProcessErr    = StdoutResult
 *
 * ProcessHandle is arena-unmanaged (stdlib boundary, malloc permitted).
 * Caller must free via process_handle_free().
 *
 * Story: 2.7.1  Branch: feature/stdlib-2.7-process-env
 */

#include <stdint.h>
#include <sys/types.h>

/* ProcessErr variant enum */
typedef enum {
    PROCESS_ERR_NONE       = 0,
    PROCESS_ERR_NOT_FOUND  = 1,  /* executable not found */
    PROCESS_ERR_PERMISSION = 2,  /* permission denied */
    PROCESS_ERR_IO         = 3,  /* pipe / read / wait I/O error */
    /* 127.596: wait only (toke $waiterr.$signaled) -- the child was ended
     * by a signal; WaitResult.sig is its number. */
    PROCESS_ERR_SIGNALED   = 4
} ProcessErrKind;

/* Opaque handle wrapping pid + stdout read-end fd */
typedef struct {
    pid_t   pid;
    int     stdout_fd;   /* read end of stdout pipe; -1 once EOF is read */
    int     stderr_fd;   /* read end of stderr pipe; -1 once EOF is read */
    int     stdin_fd;    /* write end of stdin pipe; -1 if closed */
    int     exited;      /* 1 once waitpid has been called */
    /* 127.596: how the child ended, kept apart.  exit_code is its exit
     * status (0..255) when it exited; term_signal is the signal that ended
     * it (0 when it exited).  Until 127.596 a signal was stored as
     * exit_code = -signal, which collided with wait's -1 "no handle". */
    int32_t exit_code;
    int32_t term_signal;
    /* 127.615: 1 when the child was given up on by a wait that failed (the
     * waitpid after process_timeout's SIGKILL): the handle is done with, but
     * how the child ended is unknown, so every later wait answers $io rather
     * than the exit_code 0 the record would otherwise hold. */
    int     wait_failed;
    /* 121.29 (REL-03): output drained while waiting or writing stdin, kept
     * until process_stdout / process_stderr return it.  *_done: that stream
     * has been returned; later calls return "". */
    char   *outbuf;  size_t outlen;  size_t outcap;  int out_done;
    char   *errbuf;  size_t errlen;  size_t errcap;  int err_done;
} ProcessHandle;

/* Result types */
typedef struct { ProcessHandle *ok; int is_err; ProcessErrKind err_kind; const char *err_msg; } SpawnResult;
/* WaitResult (127.596): ok is the exit status 0..255.  is_err with
 * err_kind PROCESS_ERR_SIGNALED: the child was ended by signal `sig`
 * (err_msg NULL); with PROCESS_ERR_IO: the wait itself failed. */
typedef struct { int32_t        ok; int is_err; ProcessErrKind err_kind; const char *err_msg; int32_t sig; } WaitResult;
typedef struct { const char    *ok; int is_err; ProcessErrKind err_kind; const char *err_msg; } StdoutResult;

/* Additional result types for story 28.5.2 */
typedef struct { uint64_t ok; int is_err; ProcessErrKind err_kind; const char *err_msg; } U64ProcessResult;
typedef struct { int      ok; int is_err; ProcessErrKind err_kind; const char *err_msg; } BoolProcessResult;

/* StdoutResult is also used for stderr reads */
typedef StdoutResult StrProcessResult;

/*
 * process_spawn — fork+exec cmd[0] with cmd[1..] as arguments.
 * cmd must be a NULL-terminated array of strings ([Str] in toke).
 * Returns SpawnResult.ok = heap-allocated ProcessHandle on success.
 */
SpawnResult   process_spawn(const char **cmd);

/*
 * process_wait — block until the process ends.  Its exit status, or (as an
 * error) the signal that ended it; see WaitResult.  Cached on the handle.
 */
WaitResult    process_wait(ProcessHandle *h);

/*
 * process_stdout — read all stdout output from the process.
 * Drains the pipe; returned string is heap-allocated.
 */
StdoutResult  process_stdout(ProcessHandle *h);

/*
 * process_kill — send SIGTERM to the process.
 * Returns 1 on success, 0 if the process could not be signalled.
 */
int           process_kill(ProcessHandle *h);

/*
 * process_handle_free — release all resources owned by the handle.
 */
void          process_handle_free(ProcessHandle *h);

/*
 * process_stdin_write — write len bytes of data to the child's stdin.
 * Returns number of bytes written, or error.
 * Story: 28.5.2
 */
U64ProcessResult   process_stdin_write(ProcessHandle *h, const char *data, uint64_t len);

/*
 * process_stderr — read all stderr output from the process.
 * Drains the pipe; returned string is heap-allocated.
 * Story: 28.5.2
 */
StrProcessResult   process_stderr(ProcessHandle *h);

/* process_exit_code: withdrawn (127.596).  It was process_wait under a
 * second name (toke process.exitcode, retired with it). */

/*
 * process_is_running — non-blocking check; returns 1 if still running.
 * Story: 28.5.2
 */
int                process_is_running(ProcessHandle *h);

/*
 * process_timeout — wait up to timeout_ms for the process to exit.
 * If the timeout expires, sends SIGKILL and waits for the process.
 * Answers as process_wait does (127.596: a killed child is the
 * PROCESS_ERR_SIGNALED error, sig SIGKILL -- no longer a negative code).
 * Story: 28.5.2
 */
WaitResult         process_timeout(ProcessHandle *h, uint64_t timeout_ms);

#endif /* TK_STDLIB_PROCESS_H */
