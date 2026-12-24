/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_TASK_H
#define TK_STDLIB_TASK_H

/*
 * task.h -- C interface for the std.task standard library module.
 *
 * Structured concurrency primitives: scope (nursery), spawn, await,
 * result retrieval, and cancellation.  All handles are opaque i64
 * values matching the toke compiler's uniform ABI.
 *
 * Implementation uses pthreads with a fixed-size thread pool.
 *
 * Story: 76.1.1a
 */

#include <stdint.h>

/* task.scope():i64 -- create a new task scope (nursery), return handle */
int64_t tk_task_scope(void);

/* task.spawn(scope:i64; fn:i64):i64 as compiled code lowers it (127.549):
 * fn is a C-ABI adapter int64_t (*)(int64_t fv), fv the function value; the
 * task owns one reference to fv (a closure) and releases it when done. */
int64_t tk_task_spawn_fv(int64_t scope, int64_t fn, int64_t fv);

/* Legacy C entry: fn is a C function int64_t (*)(void).  Not called by
 * compiled toke code. */
int64_t tk_task_spawn(int64_t scope, int64_t fn);

/* task.awaitall(scope:i64):i64 -- block until all tasks in scope complete; 0=ok */
int64_t tk_task_awaitall(int64_t scope);

/* task.result(handle:i64):i64 -- get result of completed task */
int64_t tk_task_result(int64_t handle);

/* task.cancel(scope:i64):i64 -- cancel all tasks in scope; 0=ok */
int64_t tk_task_cancel(int64_t scope);

/* 127.571 (ADR-0017 D6): the runtime of the `sc` construct.  Reached only
 * from the lowering of `sc{..}` (open/close), `sc E` (start) and `h()`
 * (read); see task.c. */
int64_t tk_sc_open(void);
int64_t tk_sc_start(int64_t scope, int64_t fn, int64_t fv, int64_t flags);
int64_t tk_sc_read(int64_t task);
void    tk_sc_close(int64_t scope);

#endif /* TK_STDLIB_TASK_H */
