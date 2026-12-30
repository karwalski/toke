/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_SSE_H
#define TK_STDLIB_SSE_H

/*
 * sse.h — C interface for the std.sse standard library module.
 *
 * Type mappings:
 *   Str  = const char *  (null-terminated UTF-8)
 *   bool = int  (0 = false, 1 = true)
 *
 * SSE (Server-Sent Events) is a text-based streaming format defined by
 * the W3C EventSource specification.  This implementation buffers events
 * as heap-allocated strings; the caller owns every returned pointer.
 *
 * No external dependencies beyond libc.
 *
 * Story: 15.1.2
 */

#include <stdint.h>

/* SSE context: the open/closed state.  Its layout is public so that
 * sse_glue.c, whose state is in the toke $ssectx, can have one on its stack
 * (127.705). */
typedef struct TkSseCtx {
    int closed;
} TkSseCtx;

/*
 * TkSseEvent — describes a single SSE event block.
 *
 * Fields set to NULL (or has_retry == 0) are omitted from the output.
 *
 * 127.684: event and id are one line each on the wire, so a value holding a
 * CR, LF or NUL is refused (sse_event_error): written as it was, it put
 * fields, or a whole second event, of the caller's data on the stream.
 * 127.685: retry is the full u64 toke declares, with its own "set" flag; it
 * was an int, and 5000000000 went out as 705032704.
 */
typedef struct {
    const char *event;  /* event name, NULL = omitted                        */
    const char *data;   /* data field; CR LF, LF or CR → multiple data: lines */
    const char *id;     /* id field, NULL = omitted                          */
    uint64_t    retry;  /* retry interval in ms, when has_retry              */
    int         has_retry; /* 0 = no retry field                             */
} TkSseEvent;

/* sse_new — allocate and initialise a new SSE context.
 * Returns NULL on allocation failure. */
TkSseCtx   *sse_new(void);

/* sse_free — release all resources owned by ctx. */
void        sse_free(TkSseCtx *ctx);

/* sse_event_error — why sse_emit refuses ev ("id contains a line break or
 * NUL"), or NULL when it accepts it.  A string literal. */
const char *sse_event_error(const TkSseEvent *ev);

/* sse_emit — format ev as an SSE event block.
 * Returns a heap-allocated string the caller must free, or NULL on error
 * (sse_event_error, or no memory).
 * Has no effect (returns NULL) if the context is closed. */
const char *sse_emit(TkSseCtx *ctx, TkSseEvent ev);

/* sse_emitdata — shorthand: emit a data-only event.
 * Equivalent to sse_emit with only the data field set. */
const char *sse_emitdata(TkSseCtx *ctx, const char *data);

/* sse_keepalive — emit an SSE comment keepalive (": keepalive\n\n").
 * Returns a heap-allocated string the caller must free, or NULL on error. */
const char *sse_keepalive(TkSseCtx *ctx);

/* sse_close — mark the context as closed.
 * Always returns NULL (signals end-of-stream to the caller). */
const char *sse_close(TkSseCtx *ctx);

/* sse_is_closed — returns 1 if the context has been closed, 0 otherwise. */
int         sse_is_closed(TkSseCtx *ctx);

#endif /* TK_STDLIB_SSE_H */
