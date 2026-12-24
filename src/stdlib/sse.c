/* SPDX-License-Identifier: MIT */
/*
 * sse.c — Implementation of the std.sse standard library module.
 *
 * Implements the Server-Sent Events wire format as defined by the W3C
 * EventSource specification.  Events are returned as heap-allocated
 * null-terminated strings; callers are responsible for freeing them.
 *
 * No external dependencies beyond libc.
 *
 * malloc is permitted here: this is a stdlib boundary, not arena-managed
 * compiler code.  Callers own the returned pointers.
 *
 * 127.295 (S1 step 5, runtime-abi §3.1): inputs (event name, id, data) are
 * measured with tk_strlen.  The formatted events stay malloc'd on purpose:
 * they never reach toke -- sse_glue.c writes each one to the stream and
 * frees it -- and a sealed string is never freed, so sealing them would grow
 * the string heap by one event per emit for the life of the stream.
 *
 * Story: 15.1.2
 */

#include "sse.h"
#include "tk_strhdr.h"
#include <stdlib.h>
#include <string.h>
#include "tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */
#include <stdio.h>

/* -----------------------------------------------------------------------
 * Internal context
 * ----------------------------------------------------------------------- */

struct TkSseCtx {
    int closed;
};

/* -----------------------------------------------------------------------
 * Helpers
 * ----------------------------------------------------------------------- */

/*
 * next_line — the end of the line that starts at p (before end), with *next
 * set to the start of the following line, or NULL when this is the last one.
 *
 * 127.684: a line ends at CR LF, LF or CR, the three line endings the WHATWG
 * event-stream rules give a client.  Splitting at LF alone put a lone CR on
 * the wire inside a data line, where the client ends the line and reads what
 * follows as a field of its own ("a\revent: forged").
 */
static const char *next_line(const char *p, const char *end, const char **next)
{
    while (p < end && *p != '\n' && *p != '\r') p++;
    if (p == end) *next = NULL;
    else          *next = p + (*p == '\r' && p + 1 < end && p[1] == '\n' ? 2 : 1);
    return p;
}

/*
 * data_block_size — calculate the number of bytes needed to render all
 * data: lines for the given data string (not including the trailing blank
 * line that terminates the event).
 *
 * Each logical line becomes "data: <line>\n".
 */
static size_t data_block_size(const char *data)
{
    const size_t prefix_len = 6; /* strlen("data: ") */
    const char *end = data + tk_strlen(data);
    size_t total = 0;
    for (const char *p = data, *next; p; p = next)
        total += prefix_len + (size_t)(next_line(p, end, &next) - p) + 1;
    return total;
}

/*
 * append_data_lines — write all "data: <line>\n" entries for data into buf,
 * advancing *pos past the written bytes.
 */
static void append_data_lines(char *buf, size_t *pos, const char *data)
{
    const char *end = data + tk_strlen(data);
    for (const char *p = data, *next; p; p = next) {
        size_t line_len = (size_t)(next_line(p, end, &next) - p);
        memcpy(buf + *pos, "data: ", 6);
        *pos += 6;
        memcpy(buf + *pos, p, line_len);
        *pos += line_len;
        buf[(*pos)++] = '\n';
    }
}

/* 1 when s can be the value of a one-line field: no CR, LF or NUL. */
static int one_line(const char *s)
{
    size_t n = tk_strlen(s);
    return !memchr(s, '\n', n) && !memchr(s, '\r', n) && !memchr(s, '\0', n);
}

/* -----------------------------------------------------------------------
 * Public API
 * ----------------------------------------------------------------------- */

TkSseCtx *sse_new(void)
{
    TkSseCtx *ctx = (TkSseCtx *)malloc(sizeof(TkSseCtx));
    if (!ctx) return NULL;
    ctx->closed = 0;
    return ctx;
}

void sse_free(TkSseCtx *ctx)
{
    if (ctx) free(ctx);
}

const char *sse_event_error(const TkSseEvent *ev)
{
    if (ev->id && !one_line(ev->id))       return "id contains a line break or NUL";
    if (ev->event && !one_line(ev->event)) return "event contains a line break or NUL";
    return NULL;
}

const char *sse_emit(TkSseCtx *ctx, TkSseEvent ev)
{
    if (!ctx || ctx->closed) return NULL;
    if (sse_event_error(&ev)) return NULL;

    /* Calculate required buffer size. */
    size_t needed = 0;

    /* event: <name>\n */
    if (ev.event) {
        needed += 7 + tk_strlen(ev.event) + 1; /* "event: " + name + "\n" */
    }

    /* data: <line>\n  (one or more lines) */
    if (ev.data) {
        needed += data_block_size(ev.data);
    } else {
        /* Emit an empty data line so the event is valid SSE. */
        needed += 7; /* "data: \n" */
    }

    /* id: <id>\n */
    if (ev.id) {
        needed += 4 + tk_strlen(ev.id) + 1; /* "id: " + id + "\n" */
    }

    /* retry: <ms>\n  — "retry: " + 20 digits (2^64 - 1) + "\n" */
    if (ev.has_retry) {
        needed += 28;
    }

    /* trailing blank line */
    needed += 1;

    /* NUL terminator */
    needed += 1;

    char *buf = (char *)malloc(needed);
    if (!buf) return NULL;

    size_t pos = 0;

    /* event: */
    if (ev.event) {
        memcpy(buf + pos, "event: ", 7);
        pos += 7;
        size_t n = tk_strlen(ev.event);
        memcpy(buf + pos, ev.event, n);
        pos += n;
        buf[pos++] = '\n';
    }

    /* data: */
    if (ev.data) {
        append_data_lines(buf, &pos, ev.data);
    } else {
        memcpy(buf + pos, "data: \n", 7);
        pos += 7;
    }

    /* id: */
    if (ev.id) {
        memcpy(buf + pos, "id: ", 4);
        pos += 4;
        size_t n = tk_strlen(ev.id);
        memcpy(buf + pos, ev.id, n);
        pos += n;
        buf[pos++] = '\n';
    }

    /* retry: */
    if (ev.has_retry) {
        int written = snprintf(buf + pos, needed - pos, "retry: %llu\n",
                               (unsigned long long)ev.retry);
        if (written > 0) pos += (size_t)written;
    }

    /* blank line terminating the event */
    buf[pos++] = '\n';
    buf[pos]   = '\0';

    return buf;
}

const char *sse_emitdata(TkSseCtx *ctx, const char *data)
{
    TkSseEvent ev;
    ev.event = NULL;
    ev.data  = data;
    ev.id    = NULL;
    ev.retry = 0;
    ev.has_retry = 0;
    return sse_emit(ctx, ev);
}

const char *sse_keepalive(TkSseCtx *ctx)
{
    if (!ctx || ctx->closed) return NULL;
    static const char msg[] = ": keepalive\n\n";
    size_t len = sizeof msg - 1;
    char *buf = (char *)malloc(len + 1);
    if (!buf) return NULL;
    memcpy(buf, msg, len + 1);
    return buf;
}

const char *sse_close(TkSseCtx *ctx)
{
    if (ctx) ctx->closed = 1;
    return NULL;
}

int sse_is_closed(TkSseCtx *ctx)
{
    if (!ctx) return 1;
    return ctx->closed;
}
