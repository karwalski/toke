/* SPDX-License-Identifier: MIT */
/*
 * task.c -- std.task standard library module.
 *
 * Structured concurrency using pthreads.  Provides:
 *   - scope (nursery) creation / destruction
 *   - spawn: submit a toke function value to run on a worker thread
 *   - awaitall: join every task in a scope
 *   - result: retrieve the i64 return value of a completed task
 *   - cancel: request cancellation of all tasks in a scope
 *
 * Thread pool: fixed size = number of online CPUs (sysconf).
 *
 * Story: 76.1.1a
 *
 * 127.549: compiled code spawns through tk_task_spawn_fv(scope, fn, fv): `fn`
 * is a C-ABI adapter the compiler emits per signature (@__tk_fvc_<key>, the
 * 127.548 machinery, here with no arguments), `fv` the function value.  The
 * task used to be the bare value called as `int64_t (*)(void)`: a bool task's
 * result was an i1 register whose upper bits x86-64 leaves undefined, an f64
 * task's result sat in a float register C never read, and a closure (env+1)
 * would have been called as code.  The adapter returns a defined i64 (zext of
 * a bool, the bits of an f64, a narrow int extended by its signedness).
 *
 * A closure outlives the spawning statement and runs on another thread, so
 * the task OWNS one reference to the value: the compiler hands it over +1,
 * and the worker releases it (tk_clos_release, an atomic count) once the
 * function has returned -- or at once when the task never runs (cancelled,
 * scope full or not a scope).  A plain function address is not counted, and
 * releasing it is a no-op.
 */

#include "task.h"
#include "tk_runtime.h"   /* 138.47: the handle registry (weak fallback below) */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
#include <unistd.h>

/* ── Limits ───────────────────────────────────────────────────────── */

#define TK_TASK_MAX_PER_SCOPE 256

/* ── Task descriptor ──────────────────────────────────────────────── */

typedef struct tk_task {
    pthread_t       thread;
    int64_t         (*fn)(int64_t); /* 127.549: C-ABI adapter, called as fn(fv); NULL: legacy */
    int64_t         fv;             /* the function value; a closure reference the task owns */
    int64_t         result;
    int             done;           /* 1 once the task function has returned */
    int             cancelled;
} tk_task;

/* ── Scope (nursery) ──────────────────────────────────────────────── */

typedef struct tk_scope {
    tk_task        *tasks[TK_TASK_MAX_PER_SCOPE];
    int             count;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    int             cancel_requested;
} tk_scope;

/* ── Thread-pool (lazy init, one pool for the process) ────────────── */

typedef struct tk_pool_job {
    tk_task              *task;
    struct tk_pool_job   *next;
} tk_pool_job;

typedef struct {
    pthread_t      *workers;
    int             nworkers;
    pthread_mutex_t mu;
    pthread_cond_t  cv;
    tk_pool_job    *head;
    tk_pool_job    *tail;
    int             shutdown;
    int             inited;
} tk_pool;

static tk_pool g_pool;
static pthread_once_t g_pool_once = PTHREAD_ONCE_INIT;

/* Worker thread: pull jobs from queue and execute them */
static void *pool_worker(void *arg)
{
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_pool.mu);
        while (!g_pool.head && !g_pool.shutdown)
            pthread_cond_wait(&g_pool.cv, &g_pool.mu);

        if (g_pool.shutdown && !g_pool.head) {
            pthread_mutex_unlock(&g_pool.mu);
            break;
        }

        tk_pool_job *job = g_pool.head;
        g_pool.head = job->next;
        if (!g_pool.head) g_pool.tail = NULL;
        pthread_mutex_unlock(&g_pool.mu);

        /* Execute the task */
        tk_task *t = job->task;
        if (!__atomic_load_n(&t->cancelled, __ATOMIC_ACQUIRE)) {
            t->result = t->fn ? t->fn(t->fv)
                              : ((int64_t (*)(void))(intptr_t)t->fv)();
        } else {
            t->result = -1;
        }
        if (t->fn) tk_clos_release(t->fv);   /* 127.549: the task's reference */
        /* 127.549: publish the result before the flag -- awaitall and
         * task.result read them from another thread */
        __atomic_store_n(&t->done, 1, __ATOMIC_RELEASE);
        free(job);
    }
    return NULL;
}

static void pool_init(void)
{
    memset(&g_pool, 0, sizeof g_pool);
    pthread_mutex_init(&g_pool.mu, NULL);
    pthread_cond_init(&g_pool.cv, NULL);

    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu < 1) ncpu = 1;
    if (ncpu > 64) ncpu = 64;

    g_pool.nworkers = (int)ncpu;
    g_pool.workers = (pthread_t *)calloc((size_t)ncpu, sizeof(pthread_t));
    if (!g_pool.workers) { g_pool.nworkers = 0; return; }

    for (int i = 0; i < g_pool.nworkers; i++)
        pthread_create(&g_pool.workers[i], NULL, pool_worker, NULL);

    g_pool.inited = 1;
}

static void pool_submit(tk_task *task)
{
    pthread_once(&g_pool_once, pool_init);

    tk_pool_job *job = (tk_pool_job *)malloc(sizeof(tk_pool_job));
    if (!job) {
        /* 127.549: never queued, so finish it here -- a task left not done
         * hung awaitall forever (and kept its closure) */
        task->result = -1;
        if (task->fn) tk_clos_release(task->fv);
        __atomic_store_n(&task->done, 1, __ATOMIC_RELEASE);
        return;
    }
    job->task = task;
    job->next = NULL;

    pthread_mutex_lock(&g_pool.mu);
    if (g_pool.tail) {
        g_pool.tail->next = job;
    } else {
        g_pool.head = job;
    }
    g_pool.tail = job;
    pthread_cond_signal(&g_pool.cv);
    pthread_mutex_unlock(&g_pool.mu);
}

/* ── Task handle tracking (simple global array for handle -> task*) ── */

#define TK_TASK_MAX_HANDLES 4096

static tk_task   *g_handles[TK_TASK_MAX_HANDLES];
static int        g_handle_count;
static pthread_mutex_t g_handle_mu = PTHREAD_MUTEX_INITIALIZER;

static int64_t handle_register(tk_task *t)
{
    pthread_mutex_lock(&g_handle_mu);
    if (g_handle_count >= TK_TASK_MAX_HANDLES) {
        pthread_mutex_unlock(&g_handle_mu);
        return -1;
    }
    int idx = g_handle_count++;
    g_handles[idx] = t;
    pthread_mutex_unlock(&g_handle_mu);
    return (int64_t)(idx + 1); /* 1-based so 0 can indicate error */
}

static tk_task *handle_lookup(int64_t handle)
{
    int idx = (int)(handle - 1);
    if (idx < 0 || idx >= TK_TASK_MAX_HANDLES) return NULL;
    return g_handles[idx];
}

/* ── 138.47: scopes are looked up, not read ───────────────────────────
 *
 * A scope crosses to toke as an i64 (task.tki declares every parameter
 * `i64`, so no checker rule can tell a scope from any other integer).
 * task.awaitall(5), task.cancel(5) and task.spawn(5;f) cast the integer to a
 * tk_scope and locked its mutex: SIGSEGV.  Every scope tk_task_scope makes is
 * now registered in the runtime's handle registry (tk_runtime.c, 138.45) and
 * each call looks its argument up first; a value that is not a live scope is
 * answered as the null scope is (-1).  Task handles already go through the
 * handle table above (task.result(5) answers -1).
 *
 * tk_runtime.c is linked into every program but not into the tkc binary,
 * whose curated link set includes this file (Makefile STDLIB_SRCS) and never
 * calls it; these weak pass-through definitions let that link resolve, and
 * the runtime's strong definitions replace them in every program. */
__attribute__((weak)) void *tk_handle_adopt(int kind, void *p) { (void)kind; return p; }
__attribute__((weak)) void *tk_handle_addr(int kind, int64_t v) { (void)kind; return (void *)(intptr_t)v; }
/* 127.549: the same arrangement for the closure release a finished task
 * makes; tk_runtime.c's definition (an atomic count) is the one programs use. */
__attribute__((weak)) void tk_clos_release(int64_t v) { (void)v; }
static tk_scope *scope_in(int64_t v) { return (tk_scope *)tk_handle_addr(TK_HK_TASKSCOPE, v); }

/* ── Public API ───────────────────────────────────────────────────── */

/* task.scope():i64 */
int64_t tk_task_scope(void)
{
    /* Ensure pool is initialised */
    pthread_once(&g_pool_once, pool_init);

    tk_scope *s = (tk_scope *)calloc(1, sizeof(tk_scope));
    if (!s) return 0;
    pthread_mutex_init(&s->mu, NULL);
    pthread_cond_init(&s->cv, NULL);
    if (!tk_handle_adopt(TK_HK_TASKSCOPE, s)) {   /* 138.47 */
        pthread_mutex_destroy(&s->mu);
        pthread_cond_destroy(&s->cv);
        free(s);
        return 0;
    }
    return (int64_t)(intptr_t)s;
}

/* Queue a task.  `fn` NULL is the legacy C entry (tk_task_spawn): `fv` is
 * then a C function address called as int64_t (*)(void).  Otherwise `fn` is
 * the compiler's adapter and the task owns one reference to `fv`, released
 * here on every path that does not queue it. */
static int64_t spawn_task(int64_t scope, int64_t (*fn)(int64_t), int64_t fv)
{
    tk_scope *s = scope_in(scope);   /* 138.47 */
    if (!s || !fv) {
        if (fn) tk_clos_release(fv);
        return -1;
    }

    pthread_mutex_lock(&s->mu);
    if (s->count >= TK_TASK_MAX_PER_SCOPE || s->cancel_requested) {
        pthread_mutex_unlock(&s->mu);
        if (fn) tk_clos_release(fv);
        return -1;
    }

    tk_task *t = (tk_task *)calloc(1, sizeof(tk_task));
    if (!t) {
        pthread_mutex_unlock(&s->mu);
        if (fn) tk_clos_release(fv);
        return -1;
    }

    t->fn = fn;
    t->fv = fv;
    t->done = 0;
    t->cancelled = 0;
    t->result = 0;

    s->tasks[s->count++] = t;
    pthread_mutex_unlock(&s->mu);

    int64_t handle = handle_register(t);

    /* Submit to thread pool */
    pool_submit(t);

    return handle;
}

/* task.spawn(scope:i64; fn:i64):i64 as compiled code calls it (127.549):
 * `fn` the C-ABI adapter, `fv` the function value (+1, owned by the task). */
int64_t tk_task_spawn_fv(int64_t scope, int64_t fn, int64_t fv)
{
    if (!fn) { tk_clos_release(fv); return -1; }
    return spawn_task(scope, (int64_t (*)(int64_t))(intptr_t)fn, fv);
}

/* Legacy C entry (tk_task_spawn_w): `fn` a C function int64_t (*)(void).
 * Compiled toke code never calls this; it calls tk_task_spawn_fv. */
int64_t tk_task_spawn(int64_t scope, int64_t fn)
{
    return spawn_task(scope, NULL, fn);
}

/* task.awaitall(scope:i64):i64 */
int64_t tk_task_awaitall(int64_t scope)
{
    tk_scope *s = scope_in(scope);   /* 138.47 */
    if (!s) return -1;

    /* Spin-wait (with yield) for all tasks to complete.
     * A production implementation would use the condvar, but for
     * Phase 1 simplicity we poll with sched_yield. */
    for (;;) {
        int all_done = 1;
        pthread_mutex_lock(&s->mu);
        for (int i = 0; i < s->count; i++) {
            if (!__atomic_load_n(&s->tasks[i]->done, __ATOMIC_ACQUIRE)) { all_done = 0; break; }
        }
        pthread_mutex_unlock(&s->mu);
        if (all_done) break;
        sched_yield();
    }

    return 0;
}

/* task.result(handle:i64):i64 */
int64_t tk_task_result(int64_t handle)
{
    tk_task *t = handle_lookup(handle);
    if (!t) return -1;
    if (!__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) return -1;   /* not yet finished */
    return t->result;
}

/* task.cancel(scope:i64):i64 */
int64_t tk_task_cancel(int64_t scope)
{
    tk_scope *s = scope_in(scope);   /* 138.47 */
    if (!s) return -1;

    pthread_mutex_lock(&s->mu);
    s->cancel_requested = 1;
    for (int i = 0; i < s->count; i++)
        __atomic_store_n(&s->tasks[i]->cancelled, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&s->mu);

    return 0;
}

/* ══ 127.571 (ADR-0017 D6): the runtime of the `sc` construct ═══════════════
 *
 * Compiled code reaches these four entry points only through the lowering of
 * `sc{..}`, `sc E` and `h()`; their names (tk_sc_*) are not ones the
 * tk_<mod>_<method> naming fallback can produce, so no toke call reaches them.
 * This is a pool of its own, separate from std.task's above (which 127.572
 * withdraws), so the two never share a queue or a limit.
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

#include <stdio.h>

enum { SC_QUEUED = 0, SC_RUNNING = 1, SC_DONE = 2 };
enum { SC_F_FALLIBLE = 1,   /* the call is T!E: its error state crosses */
       SC_F_FNVAL = 2,      /* T is a function value: the task holds a reference */
       SC_F_REF = 4 };      /* T is a str or a record */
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
__attribute__((weak)) int64_t tk_sc_arg(int64_t v) { return v; }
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
    /* `mt g(){..;$err:e e}` answers the error box itself, freed below */
    if (t->flags & SC_F_REF) t->result = tk_sc_arg(t->result);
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
