/* SPDX-License-Identifier: MIT */
/*
 * task.c -- the runtime of the `sc` construct (ADR-0017 D6; 127.571).
 *
 * Runtime-internal: no toke module names it.  It used to back std.task as
 * well, which 127.572 withdrew.  A program that starts a task links it
 * without an import (stdlib_deps.c, "#sc").
 *
 * A task is a function value the compiler builds (the call thunk of `sc E`),
 * run through a C-ABI adapter (@__tk_fvc_<key>, 127.548) so that its result
 * is a defined i64: zext of a bool, the bits of an f64, a narrow int extended
 * by its signedness.  The task owns one reference to the value and releases
 * it (tk_clos_release, an atomic count) once the call has returned (127.549).
 */

#include "task.h"
#include "tk_runtime.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

/* tk_runtime.c is linked into every program but not into the tkc binary,
 * whose link set includes this file (Makefile STDLIB_SRCS) and never calls
 * it; the weak definitions here let that link resolve, and the runtime's
 * strong ones replace them in every program. */
__attribute__((weak)) void tk_clos_release(int64_t v) { (void)v; }

/* ══ How it works ══════════════════════════════════════════════════════════
 *
 * Compiled code reaches these four entry points only through the lowering of
 * `sc{..}`, `sc E` and `h()`; their names (tk_sc_*) are not ones the
 * tk_<mod>_<method> naming fallback can produce, so no toke call reaches them.
 *
 *   tk_sc_open()                     a new scope (one per entry into `sc{`)
 *   tk_sc_start(scope, fn, fv, flags) queue the task fn(fv); returns the task
 *   tk_sc_read(task)                 join that task; its widened result
 *   tk_sc_close(scope)               join every task of the scope, free them
 *
 * Properties (ADR-0017 D6), each relied on by the lowering:
 *   - No fixed limits.  A scope's task list grows (doubling) and a task is a
 *     pointer local to its scope, never an index into a process table, so
 *     neither 256 per scope nor 4096 per process applies.  A descriptor that
 *     cannot be allocated is RT011, never a silent sentinel.
 *   - No busy-wait.  A reader or closer waits on the scope's condition
 *     variable, which every finishing task of the scope broadcasts.
 *   - Helping join.  A reader whose task is still queued runs it itself; a
 *     closer runs every still-queued task of its scope itself before it
 *     waits.  So a join always makes progress even when every worker is
 *     blocked in a nested scope: a program cannot deadlock on its own joins
 *     (handles cannot be passed or captured, E4083, so there are no cycles).
 *     TK_SC_WORKERS=<n> (0..64) sets the pool size (the default is one per
 *     processor); 0 runs every task inline at its read or at the close,
 *     which the conformance tests use.
 *   - Claiming.  A task is run by exactly one thread: the one whose
 *     compare-and-swap moves it from QUEUED to RUNNING.  The queue keeps its
 *     entry either way, so a task carries two references (its scope's and
 *     the queue's) and is freed when the second is dropped.
 *   - Errors cross explicitly (O3).  A fallible task's error slot and box
 *     live in its thread's thread-local error state (127.101/127.109), which
 *     the next task on that thread reuses.  The runner gives the task a box
 *     of its own (tk_err_push), copies the outcome into the descriptor
 *     (tk_err_take) before it takes another job, and the read
 *     restores them into the reader's own state (tk_err_put), so `!` and `mt`
 *     after `h()` see what a direct call would have left.
 *   - An inline run preserves the joiner's error state (tk_err_pop).  A
 *     closer runs on the edge just before a `ret` that has already set the
 *     caller's error slot (127.185); a task run inline there would otherwise
 *     clobber it.
 *     O4 (an inline run must also mask the thread's region stack) is owed to
 *     ADR-0016, which has no region stack yet.
 *   - Fork.  Pool threads do not survive fork(); a pthread_atfork child
 *     handler resets the pool to "not started" (its next start creates new
 *     workers) and forgets the parent's queue, whose tasks are the parent's
 *     to run; helping join completes the child's scopes regardless.
 *     A task that was RUNNING on a parent worker at the moment of the fork
 *     is not running in the child; ADR-0017 D6 accepts that limit.
 */

enum { SC_QUEUED = 0, SC_RUNNING = 1, SC_DONE = 2 };
enum { SC_F_FALLIBLE = 1,   /* the call is T!E: its error state crosses */
       SC_F_FNVAL = 2 };    /* T is a function value: the task holds a reference */
#define SC_STACK_BYTES (8u << 20)   /* a main thread's stack: recursion that runs
                                     * in a direct call must run in a task (the
                                     * Darwin default for a thread is 512 KB) */

typedef struct tk_sctask {
    int64_t          (*fn)(int64_t);  /* the C-ABI adapter (127.548), called as fn(fv) */
    int64_t          fv;              /* the call thunk: a closure the task owns (+1) */
    int64_t          result;          /* the widened i64 result */
    int64_t          err_slot;        /* O3: the error slot after the call */
    void            *err_box;         /* O3: a private copy of the error box, or NULL */
    int64_t          err_len;
    int              flags;           /* SC_F_* */
    int              state;           /* SC_QUEUED -> SC_RUNNING -> SC_DONE (atomic) */
    int              refs;            /* the scope's + the queue's (atomic) */
    struct tk_scscope *scope;
    struct tk_sctask *qnext;          /* the pool queue's link */
} tk_sctask;

typedef struct tk_scscope {
    tk_sctask      **tasks;
    int64_t          count, cap;
    pthread_mutex_t  mu;
    pthread_cond_t   cv;
} tk_scscope;

static struct {
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    tk_sctask      *head, *tail;
    int             started;   /* workers created (reset in a forked child) */
    int             nworkers;
} g_sc = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, NULL, 0, 0 };

/* tk_runtime.c's error-state transfer (strong there); these weak no-ops let
 * the tkc binary, which links this file without tk_runtime.c, resolve. */
__attribute__((weak)) int64_t tk_err_take(void **copy, int64_t *len)
{ *copy = NULL; *len = 0; return 0; }
__attribute__((weak)) void tk_err_put(int64_t slot, const void *copy, int64_t len)
{ (void)slot; (void)copy; (void)len; }
__attribute__((weak)) int tk_err_push(tk_err_saved *sv) { (void)sv; return 1; }
__attribute__((weak)) void tk_err_pop(const tk_err_saved *sv) { (void)sv; }

/* RT011 (ADR-0017 D4.4): a task's descriptor could not be allocated. */
static void sc_trap_rt011(const char *what)
{
    fprintf(stderr, "RT011: out of memory allocating %s for an sc task\n", what);
    exit(1);
}

static void sc_unref(tk_sctask *t)
{
    if (__atomic_sub_fetch(&t->refs, 1, __ATOMIC_ACQ_REL) == 0) {
        free(t->err_box);
        free(t);
    }
}

/* Run a claimed task on this thread and publish its result. */
static void sc_run(tk_sctask *t)
{
    tk_err_saved sv;
    if (!tk_err_push(&sv)) sc_trap_rt011("an error box");
    t->result = t->fn(t->fv);
    if (t->flags & SC_F_FALLIBLE) t->err_slot = tk_err_take(&t->err_box, &t->err_len);
    tk_err_pop(&sv);
    tk_clos_release(t->fv);   /* the task's reference to its thunk */
    tk_scscope *s = t->scope;
    pthread_mutex_lock(&s->mu);
    __atomic_store_n(&t->state, SC_DONE, __ATOMIC_RELEASE);
    pthread_cond_broadcast(&s->cv);
    pthread_mutex_unlock(&s->mu);
}

static int sc_claim(tk_sctask *t)
{
    int want = SC_QUEUED;
    return __atomic_compare_exchange_n(&t->state, &want, SC_RUNNING, 0,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}

static void *sc_worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_sc.mu);
        while (!g_sc.head) pthread_cond_wait(&g_sc.cv, &g_sc.mu);
        tk_sctask *t = g_sc.head;
        g_sc.head = t->qnext;
        if (!g_sc.head) g_sc.tail = NULL;
        pthread_mutex_unlock(&g_sc.mu);
        if (sc_claim(t)) sc_run(t);
        sc_unref(t);   /* the queue's reference */
    }
    return NULL;
}

static void sc_atfork_child(void)
{
    pthread_mutex_init(&g_sc.mu, NULL);
    pthread_cond_init(&g_sc.cv, NULL);
    g_sc.head = g_sc.tail = NULL;   /* the parent's tasks: the parent runs them */
    g_sc.started = 0;
    g_sc.nworkers = 0;
}

/* Called with g_sc.mu held. */
static void sc_pool_start(void)
{
    static int atfork_done;
    if (!atfork_done) { pthread_atfork(NULL, NULL, sc_atfork_child); atfork_done = 1; }
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    const char *ev = getenv("TK_SC_WORKERS");
    if (ev && *ev) n = strtol(ev, NULL, 10);
    if (n < 0) n = 0;
    if (n > 64) n = 64;
    g_sc.started = 1;
    g_sc.nworkers = 0;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, SC_STACK_BYTES);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    for (long i = 0; i < n; i++) {
        pthread_t th;
        if (pthread_create(&th, &at, sc_worker, NULL) != 0) break;   /* helping join covers it */
        g_sc.nworkers++;
    }
    pthread_attr_destroy(&at);
}

int64_t tk_sc_open(void)
{
    tk_scscope *s = (tk_scscope *)calloc(1, sizeof *s);
    if (!s) sc_trap_rt011("a scope");
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    return (int64_t)(intptr_t)s;
}

int64_t tk_sc_start(int64_t scope, int64_t fn, int64_t fv, int64_t flags)
{
    tk_scscope *s = (tk_scscope *)(intptr_t)scope;
    tk_sctask *t = (tk_sctask *)calloc(1, sizeof *t);
    if (!t) sc_trap_rt011("a task descriptor");
    t->fn = (int64_t (*)(int64_t))(intptr_t)fn;
    t->fv = fv;
    t->flags = (int)flags;
    t->state = SC_QUEUED;
    t->refs = 2;
    t->scope = s;
    if (s->count == s->cap) {
        int64_t ncap = s->cap ? s->cap * 2 : 8;
        tk_sctask **nt = (tk_sctask **)realloc(s->tasks, (size_t)ncap * sizeof *nt);
        if (!nt) sc_trap_rt011("a scope's task list");
        s->tasks = nt; s->cap = ncap;
    }
    s->tasks[s->count++] = t;   /* only the starting thread appends */
    pthread_mutex_lock(&g_sc.mu);
    if (!g_sc.started) sc_pool_start();
    if (g_sc.nworkers > 0) {
        if (g_sc.tail) g_sc.tail->qnext = t; else g_sc.head = t;
        g_sc.tail = t;
        pthread_cond_signal(&g_sc.cv);
    } else {
        t->refs = 1;   /* nothing would ever take it off the queue */
    }
    pthread_mutex_unlock(&g_sc.mu);
    return (int64_t)(intptr_t)t;
}

/* Wait for a claimed-elsewhere task without spinning. */
static void sc_wait(tk_sctask *t)
{
    tk_scscope *s = t->scope;
    pthread_mutex_lock(&s->mu);
    while (__atomic_load_n(&t->state, __ATOMIC_ACQUIRE) != SC_DONE)
        pthread_cond_wait(&s->cv, &s->mu);
    pthread_mutex_unlock(&s->mu);
}

int64_t tk_sc_read(int64_t task)
{
    tk_sctask *t = (tk_sctask *)(intptr_t)task;
    if (sc_claim(t)) sc_run(t);
    else sc_wait(t);
    if (t->flags & SC_F_FALLIBLE) tk_err_put(t->err_slot, t->err_box, t->err_len);
    return t->result;
}

void tk_sc_close(int64_t scope)
{
    tk_scscope *s = (tk_scscope *)(intptr_t)scope;
    if (!s) return;   /* a slot never opened on this path */
    for (int64_t i = 0; i < s->count; i++)
        if (sc_claim(s->tasks[i])) sc_run(s->tasks[i]);
    for (int64_t i = 0; i < s->count; i++) sc_wait(s->tasks[i]);
    for (int64_t i = 0; i < s->count; i++) {
        if (s->tasks[i]->flags & SC_F_FNVAL) tk_clos_release(s->tasks[i]->result);
        sc_unref(s->tasks[i]);
    }
    free(s->tasks);
    pthread_mutex_destroy(&s->mu);
    pthread_cond_destroy(&s->cv);
    free(s);
}
