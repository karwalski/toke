/* SPDX-License-Identifier: MIT */
/*
 * sse_glue.c — i64-ABI wrappers for std.sse (Story 136.32).
 *
 * std.sse is one of the six modules src/stdlib_deps.c registered with no glue
 * file at all: sse.c has implemented the W3C EventSource formatting since
 * story 15.1.2 and stdlib/sse.tki declares all four entry points, but nothing
 * mapped `sse.emit` to a symbol, so both examples on docs/stdlib/sse.md died
 * at link.
 *
 * ABI shapes
 * ----------
 * `$ssectx{id:u64; open:bool}` and `$sseevent{id;event;data;retry}` are
 * ordinary toke structs, so each crosses as a pointer to a block of i64
 * slots in field order — the same convention df_shape_impl and ml_glue.c use.
 * The C side wants a TkSseCtx*, which is opaque and carries the open/closed
 * flag, so a small process-local registry maps ctx id -> TkSseCtx*, created
 * on first use. Ids are connection identifiers, not pointers, so a toke
 * program that rebuilds `$ssectx{id:1;open:true}` twice addresses one stream.
 *
 * Formatted blocks are written to the file descriptor named by ctx.id, which
 * is what "SSE connection identifier" means for a server holding the socket;
 * id 0 means stdout, so the documented single-process examples emit where a
 * reader can see them.
 */
#include "sse.h"
#include "tk_strhdr.h"   /* 127.295: tk_strlen */
#include "tk_nosigpipe.h" /* 127.576: one event, one unit */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* 114.53/127.67: a wrapper reports failure through this flag as well as
 * through its return value. Defined in tk_runtime.c.
 *
 * Caveat found while verifying this file (story 136.32, filed separately):
 * the compiler currently lowers a call returning `void!$err` as a VOID call,
 * discards the result and substitutes a literal 0 before the arm test
 * (`%t = add i64 0, 0 ; void call result` / `icmp ne %t, 0`), so `mt
 * sse.emit(...)` takes the $err arm unconditionally no matter what this code
 * returns or sets. The event blocks themselves are written correctly. The
 * flag is maintained here so the arms come out right the moment the lowering
 * does. */
/* 127.101/127.504: the thread-local slot and tk_err_box, declared once
 * (runtime-abi.md §7). */
#include "tk_runtime.h"

/* Slot offsets in the toke struct blocks (field order from stdlib/sse.tki). */
#define SSECTX_ID    0
#define SSECTX_OPEN  1
#define SSEEV_ID     0
#define SSEEV_EVENT  1
#define SSEEV_DATA   2
#define SSEEV_RETRY  3

#define TK_SSE_MAX 64

typedef struct { int64_t id; TkSseCtx *ctx; } TkSseSlot;
static TkSseSlot g_sse[TK_SSE_MAX];
static int       g_sse_count = 0;

static TkSseCtx *ctx_for(int64_t id) {
    for (int i = 0; i < g_sse_count; i++)
        if (g_sse[i].id == id) return g_sse[i].ctx;
    if (g_sse_count >= TK_SSE_MAX) return NULL;
    TkSseCtx *c = sse_new();
    if (!c) return NULL;
    g_sse[g_sse_count].id  = id;
    g_sse[g_sse_count].ctx = c;
    g_sse_count++;
    return c;
}

/* 127.588: a `void!E` failure raises a real {msg} box (E is a one-field
 * record), so `$err:e` binds and `e.msg` says why.  The arm is still chosen
 * on the status word (-1 = $err, 0 = $ok; 127.95), but the payload is read
 * from the error slot, so every failure path must store the box.  Until
 * 2026-12-23 these stored the payload-less flag 1 or nothing at all, and the
 * compiler bound no payload for a `void!E` call, so `e.msg` died RT005. */
static int64_t sse_raise(const char *msg) {
    int64_t *box = (int64_t *)tk_err_box(1 * (int64_t)sizeof(int64_t));
    box[0] = (int64_t)(intptr_t)(msg && *msg ? msg : "sse: failed");
    tk_current_error = (int64_t)(intptr_t)box;
    return -1;
}

/* Write a formatted block to the connection fd, then release it. Returns 0 on
 * success and -1 on failure, which is the void!$sseerr convention used by
 * tk_ws_send_w. */
static int64_t sse_write(int64_t id, const char *block) {
    if (!block) return sse_raise("sse: out of memory");
    int fd = (int)id;
    if (fd <= 0) fd = 1;              /* 0 = stdout for standalone programs */
    size_t len = tk_strlen(block);   /* a malloc'd event: strlen fallback */
    /* 127.576: this was ONE write(2), and a short write was a failure with
     * part of the event already on the stream -- which another task's event
     * could then follow, mid-block.  tk_send_all writes every byte under the
     * descriptor's lock (tk_fdlock.h; on fd 1 after flushing stdout), with
     * MSG_NOSIGNAL on a socket, so one sse.emit is one block on the stream. */
    int ok = (tk_send_all(fd, block, len) == 0);
    free((void *)block);
    if (!ok) return sse_raise(tk_err_msg("sse: write to connection %lld failed", (long long)fd));
    tk_current_error = 0;
    return 0;
}

/* An optional $str field of $sseevent: NULL ("omitted" to sse_emit) for "". */
static const char *sse_opt_str(int64_t v) {
    const char *s = (const char *)(intptr_t)v;
    return (s && tk_strlen(s) > 0) ? s : NULL;
}

int64_t tk_sse_emit_w(int64_t ctx_h, int64_t ev_h) {
    if (!ctx_h || !ev_h) return sse_raise("sse.emit: null context or event");
    int64_t *c = (int64_t *)(intptr_t)ctx_h;
    int64_t *e = (int64_t *)(intptr_t)ev_h;
    if (!c[SSECTX_OPEN]) return sse_raise("sse.emit: context is closed");
    TkSseCtx *ctx = ctx_for(c[SSECTX_ID]);
    if (!ctx) return sse_raise("sse.emit: too many connections");

    TkSseEvent ev;
    /* 127.666: toke has no null $str, so "" is how a program says "no id" or
     * "no event name", as `retry:0` says "no retry".  Passed through, an empty
     * `id:` line resets the client's last event ID (WHATWG event stream), and
     * it reconnects without its resume position. */
    ev.id    = sse_opt_str(e[SSEEV_ID]);
    ev.event = sse_opt_str(e[SSEEV_EVENT]);
    ev.data  = (const char *)(intptr_t)e[SSEEV_DATA];
    /* retry is a u64, every value of which is written in full (127.685); 0
     * means "not set", which is how the documented `retry:0` example reads. */
    ev.retry = (uint64_t)e[SSEEV_RETRY];
    ev.has_retry = ev.retry != 0;

    /* 127.684: nothing is written for an event that is refused. */
    const char *why = sse_event_error(&ev);
    if (why) return sse_raise(tk_err_msg("sse.emit: %s", why));

    return sse_write(c[SSECTX_ID], sse_emit(ctx, ev));
}

int64_t tk_sse_emitdata_w(int64_t ctx_h, int64_t data) {
    if (!ctx_h || !data) return sse_raise("sse.emitdata: null context or data");
    int64_t *c = (int64_t *)(intptr_t)ctx_h;
    if (!c[SSECTX_OPEN]) return sse_raise("sse.emitdata: context is closed");
    TkSseCtx *ctx = ctx_for(c[SSECTX_ID]);
    if (!ctx) return sse_raise("sse.emitdata: too many connections");
    return sse_write(c[SSECTX_ID], sse_emitdata(ctx, (const char *)(intptr_t)data));
}

/*
 * sse.keepalive(ctx; intervalms) : void — emit ONE ": keepalive" comment.
 *
 * sse_keepalive() formats a single comment; a wrapper cannot own a timer, and
 * a caller that wants a cadence already has the loop. intervalms is therefore
 * the cadence the CALLER is keeping, not something this function schedules;
 * docs/stdlib/sse.md says so.
 */
int64_t tk_sse_keepalive_w(int64_t ctx_h, int64_t intervalms) {
    (void)intervalms;
    if (!ctx_h) return 0;
    int64_t *c = (int64_t *)(intptr_t)ctx_h;
    if (!c[SSECTX_OPEN]) return 0;
    TkSseCtx *ctx = ctx_for(c[SSECTX_ID]);
    if (!ctx) return 0;
    sse_write(c[SSECTX_ID], sse_keepalive(ctx));
    return 0;
}

int64_t tk_sse_close_w(int64_t ctx_h) {
    if (!ctx_h) return 0;
    int64_t *c = (int64_t *)(intptr_t)ctx_h;
    TkSseCtx *ctx = ctx_for(c[SSECTX_ID]);
    if (ctx) sse_close(ctx);          /* marks closed; always returns NULL */
    c[SSECTX_OPEN] = 0;
    return 0;
}
