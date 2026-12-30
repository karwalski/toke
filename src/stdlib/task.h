/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_TASK_H
#define TK_STDLIB_TASK_H

/*
 * task.h -- the runtime of the `sc` construct (127.571, ADR-0017 D6).
 *
 * Reached only from the lowering of `sc{..}` (open/close), `sc E` (start) and
 * `h()` (read); see task.c.
 */

#include <stdint.h>

int64_t tk_sc_open(void);
int64_t tk_sc_start(int64_t scope, int64_t fn, int64_t fv, int64_t flags);
int64_t tk_sc_read(int64_t task);
void    tk_sc_close(int64_t scope);

#endif /* TK_STDLIB_TASK_H */
