---
title: std.task (withdrawn)
slug: task
section: reference/stdlib
order: 65
---

**Status: Withdrawn** (127.572, ADR-0017). Importing `std.task` is
[E2038](/docs/reference/errors/#e2038).

toke has one concurrency construct, `sc`, which is part of the language and
needs no import. A block `sc{..}` groups tasks, `sc f(x)` starts the call
`f(x)` as a task and yields its handle, `h()` waits for that task and gives its
result, and every way out of the block waits for the tasks it started.

| `std.task` | `sc` |
|---|---|
| `i=task:std.task;` | nothing |
| `let s=task.scope();` | `sc{` |
| `let h=task.spawn(s;&f);` | `let h=sc f();`, or `sc f(x;y)` with arguments |
| `let rc=task.awaitall(s);` | nothing: the block's `}` joins |
| `let r=task.result(h);`, an `i64` | `h()`, of `f`'s own return type, inside the block |
| `let c=task.cancel(s);` | none: every task started runs to its end |

```toke
m=example;
i=io:std.io;
f=square(x:i64):i64{<x*x};
f=main():i64{
  sc{
    let a=sc square(6);
    let b=sc square(7);
    io.println("\(a()) \(b())")
  };
  <0
};
```

This prints `36 49`. The rules are in section 7.1 of the
[semantics](/docs/spec/semantics/).
