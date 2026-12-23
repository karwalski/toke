---
title: std.sse
slug: sse
section: reference/stdlib
order: 32
---

**Status: Implemented** -- C runtime backing.

The `std.sse` module provides Server-Sent Events (SSE) support. Emit structured events or raw data to a connected client over a long-lived HTTP connection.

## Types

### $ssectx

| Field | Type | Meaning |
|-------|------|---------|
| id | u64 | SSE connection identifier |
| open | bool | Whether the connection is still open |

### $sseevent

| Field | Type | Meaning |
|-------|------|---------|
| id | $str | Event ID for client-side tracking; `""` means not set |
| event | $str | Event type name; `""` means not set |
| data | $str | Event payload |
| retry | u64 | Reconnection interval in milliseconds; `0` means not set |

A field that is not set writes no line (127.666; until then `id:""` and
`event:""` wrote empty `id: ` and `event: ` lines). For `id` this matters: a
client that receives an empty `id` line forgets its last event ID, and sends no
`Last-Event-ID` when it reconnects. `data` is always written: `data:""` is one
empty `data: ` line, which is an event with an empty payload.

### $sseerr

| Field | Type | Meaning |
|-------|------|---------|
| msg | $str | Error description |

`sse.emit` and `sse.emitdata` return `void!E`: the `$ok`/`$err` arm is chosen on the call's status, and the `$err` arm binds the record, so `e.msg` says why (127.588; until then it died `RT005: nil dereference`). A closed context is `sse.emit: context is closed`; a failed write names the connection. Inside a function declared `!$sseerr`, the postfix `!` propagates a failure with the same record and lets a success through (127.637; until then a failure was dropped and a success was propagated as an error).

## Functions

| Function | Parameters | Return | Description |
|----------|-----------|--------|-------------|
| `sse.emit` | `ctx: $ssectx; event: $sseevent` | `void!$sseerr` | Emit a structured SSE event |
| `sse.emitdata` | `ctx: $ssectx; data: $str` | `void!$sseerr` | Emit a data-only event (no type or id) |
| `sse.close` | `ctx: $ssectx` | `void` | Close the SSE connection |
| `sse.keepalive` | `ctx: $ssectx; intervalms: u64` | `void` | Emit one `: keepalive` comment. `intervalms` is the cadence the caller's own loop is keeping; this function schedules nothing |

One `sse.emit` or `sse.emitdata` is one unit on the stream: the formatted
block is written whole, in a loop that holds a lock on the descriptor, so an
event from another task comes before or after it and never splits it
(127.576; `docs/spec/semantics.md` 7.1.8). On descriptor 1 (a standalone
program's stdout) it lands between two whole `io.print` calls. Until 127.576
it was one write(2): a short write was reported as a failure with part of
the block already sent, and a peer that had closed raised `SIGPIPE`.

## Usage

```toke
m=app;
i=sse:std.sse;
i=log:std.log;

f=streamhandler():void{
  let ctx=$ssectx{id:1;open:true};
  let ev=$sseevent{id:"1";event:"update";data:"{\"count\":42}";retry:3000};
  mt sse.emit(ctx;ev) {$ok:v v;$err:e log.warn("emit failed";@())};
  sse.keepalive(ctx;15000);
};
```

## Combined Example

```toke
m=app;
i=sse:std.sse;
i=str:std.str;
i=time:std.time;
i=log:std.log;

f=handlestream():void{
  let ctx=$ssectx{id:1;open:true};
  lp(let i=0;i<5;i=i+1){
    let ts=time.format(time.now();"%H:%M:%S");
    let ev=$sseevent{
      id:str.fromint(i);
      event:"tick";
      data:ts;
      retry:0
    };
    mt sse.emit(ctx;ev) {$ok:v v;$err:e log.warn("emit failed";@())};
  };

  mt sse.emitdata(ctx;"done") {$ok:v v;$err:e log.warn("final emit failed";@())};
  sse.close(ctx);
};
```

## Dependencies

None.
