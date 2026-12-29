# Known Limitations — toke compiler v0.4

Last updated: 2026-09-22 (empirically re-verified against the reference compiler)

This document lists known limitations, workarounds, and planned fixes for the
toke compiler v0.4 release. It covers the language, code generation, build
system, and runtime. Each entry marked "verified 2026-07-03" was confirmed by
compiling and *running* a minimal program (exit-code check), not just `--check`
— several prior entries were stale in both directions (bitwise operators are now
implemented; anonymous functions now compile but miscodegen).

---

## Language Limitations

### 1. Unit enum variants require payload types

Unit enum syntax like `t=$status{$active;$inactive}` is not supported. Variants
must have explicit payload types.

**Workaround:** Write `t=$status{$active:i64;$inactive:i64}` and use a
sentinel value (e.g. 0) as the payload.

**Planned fix:** Story 85.1.11 (backlog). Migration tooling may automate this
conversion in a future release.

### 2. Mutable reassignment requires `mut` binding

`let x=5; x=10` fails at compile time. The compiler does not allow
reassignment to an immutable binding.

**Workaround:** Use `let x=mut.5; x=10`.

**Planned fix:** None planned. This is intentional — mutability must be
declared explicitly.

### 3. Closures / anonymous functions — IMPLEMENTED (capture by value)

`fn(params){body}` anonymous functions now **compile and run correctly** (Epic
124.0a, 2026-07-04). The prior silent-wrong-value miscodegen is fixed: non-capturing
and capture-by-value closures, direct application `fn(x){<x+1}(7)`, binding + call
`let f=fn(..){..}; f(a)`, closures passed/returned, and **nested closures** all
produce correct values (verified `test/standalone/test_closures.tk`, 6/6). A closure
value is a heap box `{fn_ptr, captured…}` (the `{fn_ptr,env_ptr}` design of 76.1.9);
the lifted function is emitted at module scope and invoked via an indirect call.

**Remaining follow-ups (do not block use for the common i64/pointer case):**
- ~~The env is `malloc`'d and not freed until process exit~~ — since 124.0c the
  env is reference-counted and freed when its last reference is released
  (memory-model §2.5).
- Closures are **not yet type-checked** (`types.c` returns `TY_UNKNOWN` for a
  closure-valued call — call arity / arg / return types are unchecked). A soundness
  follow-up (its own ADR-adjacent story); codegen is correct.
- `f64` / array / map **closure params** aren't covered by the i64/pointer ABI yet.
- The lexer emits a **spurious `W1020` "Rust keyword 'fn'"** warning on the valid
  `fn(` closure form (harmless — it's a warning; a lexer fix is pending).

**Status:** Codegen correctness bug — tracked in **Epic 123.5**.

### 4. No generics or traits

There is no parametric polymorphism or trait/interface system. Functions and
types cannot be generic over type parameters.

**Workaround:** Write concrete implementations for each type, or use `i64`
(the universal toke scalar) where possible.

**Planned fix:** No timeline set. Generics are deferred indefinitely per the
spec (Section 24).

### 5. Option type via `T!$none` — WORKS (no `$some` wrapper)

`$none` exists as a built-in zero-field struct (`stdlib/option.tki`; `$none{}` is
a value; the `T!$none` convention reuses the error-union machinery). The prior
`$none`-arm miscodegen is **fixed** (Epic 124.0a, 2026-07-04): `mt find(0){$ok:v
v;$none:e 42}` now returns `42`, the `$ok` path returns the value, and an ok value
of `0` is correctly distinguished from `$none`. Root cause was the return path —
`<$none{}` stored `$none`'s zero box into `@tk_current_error` (colliding with the
"no error" sentinel); the fix stores a non-zero flag for `$none` returns.

**Remaining:** there is still no `$some` wrapper or distinct `$option<T>` type, and
closures/error-unions are not yet type-checked (see #3 follow-ups / ADR-0014).

### 6. No channels, mutexes or atomics; no cancellation

toke's one concurrency construct is the `sc` block with typed task handles
(`docs/spec/semantics.md` §7.1, ADR-0017): `sc work(x)` starts a call as a
task, `h()` reads its typed result, and every task is joined on every exit
from its block. Tasks share no mutable state and communicate only through
the arguments of their call and their result. Beyond that there are:

- **No channels, mutexes or atomics.** A pipeline between tasks is written as
  stages of `sc` blocks: a task that needs another's result reads it first
  and passes the value (`let a=h(); let k=sc next(a);`). Task handles cannot
  be passed or captured.
- **No cancellation** (ADR-0017 D3.5). Every task started runs to completion
  exactly once. On an early exit or an error the block still waits for every
  task it started, so a program that wants to stop early has to structure its
  tasks to finish early.

The side effects of concurrent tasks interleave in an unspecified order; each
single output write is atomic (semantics.md §7.1.8). For HTTP servers, ooke
uses pre-fork for scaling.

**Module-level `mut` bindings are not protected.** Every thread sees the same
module-level binding. A task whose call writes one, or reads one another
thread writes, is a data race that the compiler does not yet reject: two tasks
that each add to a module-level counter lose updates. Pass values as arguments
and combine the results that `h()` returns.

**A task's call needs a result type the checker knows.** A task of a stdlib
function whose interface states no result type is E9036. Many ordinary
functions are of this kind, `time.nowms`, `time.sleepms` and `http.body` among
them; the direct call works. Wrap the call in a function of your own that
declares its return type, `f=now():i64{<t.nowms()};`, and start that: `sc now()`
(127.728 tracks giving those interfaces a type).

**Status (2026-12-24):** the construct compiles and runs (127.569 parser,
127.570 checker, 127.571 lowering and runtime). `std.task` and the `spawn`
form are withdrawn (127.572); each use is E2038, which names what to write.

### 7. ~~Bitwise operators deferred~~ — IMPLEMENTED

`&` `|` `^` `<<` `>>` are implemented and verified at runtime (2026-07-03:
`5&3=1`, `5|2=7`, `5^3=6`, `1<<3=8`, `8>>1=4`). Precedence chain is
`BitOr → BitXor → BitAnd` (`src/parser.c` `parse_bitor`/`parse_bitxor`/
`parse_bitand`). Note single `|` is bitwise-OR (distinct from `||`). A dedicated
`~` (bitwise NOT) prefix operator is not confirmed here — use `(0-1) ^ x` if a
NOT is needed, or verify `~` separately.

### 8. `@wrapping` overflow annotation not implemented

`i64` and `u64` arithmetic uses checked overflow by default (traps on
overflow via RT002). The sized types `i8`/`i16`/`i32`/`u8`/`u16`/`u32` wrap
in two's complement instead — defined behaviour per ADR-0012 (c) and
`docs/spec/memory-model.md` §6.6 (corrected 2026-09-30, story 121.36: this
section used to say all integer arithmetic is checked). The `@wrapping`
opt-out annotation is specified but not yet implemented.

**Workaround:** None for `i64`/`u64`. For wrapping arithmetic, use a sized type.

**Planned fix:** Deferred to a future story (noted in 10.3.1b).

### 9. Expression-`if` is not accepted as an operand of a binary operator

Verified 2026-09-22 against `tkc` at `445f519` (story 127.21). Expression-`if`
works in bind, return and argument position (Epic 116.1), but an `if`/`el`
expression may not appear on either side of `+`, `-`, `*`, `/` or a comparison:

```toke
m=main;
f=main():i64{
  let c=true;
  let x=1+if(c){2}el{3};   /* E2002: unexpected token in expression, got 'if' */
  <x
};
```

The leading position fails the same way — `let b=if(c){1}el{0}>0;` stops at the
`>` with E2003 "missing semicolon", because the statement parser has already
taken the `if` as a statement-`if`.

**Workaround:** two rewrites, both `--check` clean.

Bind the `if` first, then use the binding as the operand:

```toke
m=main;
f=main():i64{
  let a=10;
  let c=true;
  let d=if(c){2}el{3};
  let x=a+d;
  <x
};
```

Or lift the whole expression into the branches — fewer bindings, more tokens
when the operand expression is large:

```toke
m=main;
f=main():i64{
  let a=10;
  let c=true;
  let x=if(c){a+2}el{a+3};
  <x
};
```

**Planned fix:** none — this is a deliberate, permanent limitation (owner
decision 2026-09-22, story 127.21). Accepting expression-`if` as a binary
operand means making `IfExpr` a `PrimaryExpr`, which would put the grammar's
backtrack-free property with at most 3 tokens of lookahead at risk. That
property is a headline property of the language and the reason constrained
decoding against `docs/spec/toke.gbnf` is cheap; it is worth more than the
ergonomics of an unbound expression-`if` operand. A documented limitation with
a mechanical rewrite is the accepted trade.

The syntax card (`toke-corpus/regen/syntax_card.md`, STILL BROKEN block) carries
the one-line form of this rule.

---

## Code Generation Limitations

### 1. ~~`as $str` on integers emits `inttoptr`~~ — RESOLVED

`n as $str` now calls `str_from_int` (via `tk_str_fromi64_w`) and returns the
decimal string (Story 101.R3b; verified 2026-07-07: `42 as $str` → `"42"`).

### 2. String interpolation `\(expr)` — numbers/strings work; composites error

`\(x)` correctly stringifies `str`, `i64`, narrow ints, `bool`, and `f64`
(via `tk_str_fromi64_w`/`tk_str_fromfloat_w`). Interpolating an **array** (and a
struct whose type the compiler can resolve) is now a **compile error**
(`E4032` — "cannot interpolate a composite value into a string") rather than the
previous silent garbage (123.5, 2026-07-07). **Residual:** a struct/map whose
static type resolves to unknown (`est==NULL`, e.g. some `.get()` results) still
falls through to the string path and can misbehave — this can't be tightened
without regressing real strings from `str.concat` (which also have `est==NULL`);
it needs interpolation-context type tracking (follow-up). Since 123.11-fu, E4032
fires under `--check` for direct literals (`\(@(1;2;3))`), struct field accesses
(`\(o.inner)`), annotated composites, **and bare array/map *locals*** (`\(arrVar)`
where `let arrVar=@(…)`) — the interp check resolves the identifier's array/map
literal init locally, without expanding the type checker's deliberately-conservative
global inference (so the E4031 blast radius is untouched). The only remaining
codegen-only case is a local bound to a call/match that returns a composite (its
type is not statically known).

**Workaround:** interpolate the elements/fields, or use `str.concat()`.

### 3. Match expressions are expression-only

Match (`mt`) is an expression that yields a value; it is not a side-effect
statement. **As of 116.1/A1, `if`/`el` is *also* an expression** (`let x=if(c){a}el{b}`,
`<if(c){a}el{b}`, with `el if` chaining) — the expression form requires an `el`
branch (a value on every path). `if` also still works as a plain statement, and
since 127.23 the statement form chains `el if (...)` exactly like the expression form.
Prefer the expression form over the old `let x=mut.0; if(c){x=a}el{x=b}` pattern.

### 4. ~~Return operator `<` cannot be used inside match arms~~ — RESOLVED

Fixed by 114.47: `<expr` in a match arm is an early return
(`emit_match_arm_body` emits the function return). Verified 2026-07-01:
`let r=mt st.toint(x){$ok:v v; $err:e <0}` returns `0` on the error arm.

### 5. Array append syntax creates a new array

`@(existing_arr; new_item)` creates a 2-element array literal, not an append
operation. It does not extend the existing array.

**Workaround:** Use `.push()` for appending to an existing array:
`existing_arr.push(new_item)`.

### 6. ~~`=` is equality, not assignment~~ — CHANGED (A3, 116.3)

As of v0.4 (Epic 116 / A3), **`=` is assignment/binding and `==` is equality**
(the conventional split — it removed the `=`-overload's unbounded loop-init
lookahead, the worst offender against the grammar's backtrack-free property;
see `docs/spec/toke-spec-v0.4.md` §E). `let x=5`, `x=10`, `lp(let i=0;i<n;i=i+1)` use
`=`; comparisons use `==` (`if(x==5)`). A bare `=` in expression position is a
compile error (E2002, "use `==`"). Migrate old sources with
`scripts/migrate_eq.py`.

### 7. ~~Struct field map access generates incorrect code~~ — RESOLVED

`.get()` on a map stored in a struct field now correctly routes to
`tk_map_get()` — verified 2026-07-07 for direct (`b.meta.get("k")`), extracted-
to-local, and nested (`o.inner.meta.get("k")`) access, all returning the right
value. The old `[]`-index path that caused the SIGBUS is unreachable: square-
bracket indexing was removed in v0.4 (`E1003`; use `.get()`). Reference: Story
56.10.4.

### 8. Cross-module function references not supported

`&mod.func` syntax for referencing a function from another module does not
work. Only local function references (`&name`) are supported.

**Workaround:** Create a local wrapper function that calls the imported
function, then reference the wrapper: `f=wrapper(){mod.func()}` and use
`&wrapper`.

**Reference:** Story 82.1.6.

---

## Build System Limitations

### 1. Separate compilation and manual linking

`tkc b.tk main.tk` builds several modules into one binary (114.40), so this
applies only to a build that compiles each module itself (`--emit-llvm`) and
links with its own clang command.

**Workaround:** link the stdlib C sources and flags `tkc --emit-deps` prints
for every module of the program, plus the flags it leaves to you; the recipe
is in `docs/compiler/build-deps.md`, "Linking a program yourself" (138.42).
The output is a list in sections (sources, `---`, flags, `---`, imported
modules), so it cannot be pasted onto a clang command line as it stands.

### 2. Interface files must be in CWD or search path

`.tki` files (module interfaces) must be in the current working directory or a
directory specified with the `-I` flag. The compiler does not search a standard
library path automatically.

**Workaround:** Use `-I /path/to/toke/stdlib` or symlink the stdlib directory
into your project.

### 3. Stdlib C files must be linked explicitly

The toke stdlib is implemented in C. You must link the required C source files
(e.g. `str_glue.c`, `collections_glue.c`, `collections.c`) when building your
program.

**Workaround:** link what `tkc --emit-deps` prints for each module (see 1
above). It always includes the core modules' sources (`str`, `collections`,
`args`), which the built-in array, map and string methods depend on.

### 4. No incremental compilation

Any change to any source file requires a full recompile. There is no dependency
tracking or caching of intermediate results.

**Planned fix:** No timeline set.

---

## Runtime Limitations

### 1. No garbage collection, and no release before exit

Values the runtime creates come from `malloc` or the S1 sealed-string heap and
are not freed while the program runs, except closure environments (124.0c) and
the number conversions inside a string interpolation (127.299). The operating
system reclaims everything at exit. There are no per-function or per-task
arenas, and `{arena}` blocks release nothing (`docs/spec/memory-model.md` §1,
amended by 127.524).

For long-running servers (e.g. ooke), memory therefore grows with every
request's allocation; memory-model §1.6 states the leak budget per workload.

**Planned fix:** release by `{arena}` blocks first, under an ADR (story
127.525). No GC is planned.

### 2. No stack overflow detection

Deep recursion will segfault without a meaningful error message. There is no
enforced recursion-frame limit at the compiler or runtime level.

**Workaround:** Avoid deep recursion. Convert recursive algorithms to iterative
versions using loops (`lp`).

### 3. ~~No array bounds checking~~ — RESOLVED (RT003)

Array/collection index access is now bounds-checked in codegen: an out-of-range
index traps `RT003: index N out of bounds for length M` and exits, rather than
segfaulting. Divide-by-zero traps `RT004`, and dereferencing a nil struct base
traps `RT005: nil dereference` (the map-`.get`-miss-returns-0 case). Under `-O2`
provably-in-range checks are eliminated. See [runtime-abi.md §9](runtime-abi.md)
and ADR-0012.

### 4. Capabilities are deny-by-default (ADR-0010)

A compiled program has **no** fs/net/env-write/process-spawn authority unless it
is granted — via `tkc.toml [capabilities]` / `--allow-*` at compile time (baked)
or `--allow-*` at run time. An ungranted sink fails closed with `CAP001`.
Consumed `--allow-*` flags are stripped from the program's own argv. Since story
138.19 a grant may be scoped to paths, `connect:` / `listen:` hosts and ports,
commands and env keys (`CAP002` when the class is granted but not the scope), and
run-time flags only narrow a baked grant set. Two limits remain: a quoted string in
`tkc.toml` (`fs_read = "/srv/www"`) still grants the whole class until toke 3.4.0
(W9012 warns), and the broker is a policy layer in the standard library, not an OS
sandbox — native code (`extern` C, FFI) does not pass through it (OS-level
enforcement is story 138.44). See [spec/capabilities.md](spec/capabilities.md).

### 5. Ambient-hardening behavioural changes (124.4h)

Defense-in-depth hardening of the stdlib changes some filesystem/exec behaviour:
- **`O_NOFOLLOW` on file opens** (`file.read`/`write`/`append`/`copy`, `os.open`):
  opening a path whose final component is a **symlink** now fails (`ELOOP`) rather
  than following it. Programs that intentionally read/write through a symlink must
  target the link's real path.
- **PATH is snapshotted at startup** for `process.exec`/`spawn`: a bare command is
  resolved against the PATH captured before any program code runs, so a later
  `env.set("PATH", …)` / dotenv load cannot repoint command lookup. Absolute/`/`-
  containing commands exec directly.
- **`os.read`/`os.write` are string-based** (`os.read(fd, count) -> str`,
  `os.write(fd, data:str)`) — the old raw integer-as-buffer-pointer form is gone.
  Embedded-NUL binary data is a known limitation of the string form (a `[byte]`
  variant is a follow-up).
- **dotenv (`env.file_load`) refuses** `LD_*`/`DYLD_*`/`PATH`/`IFS` keys; explicit
  `env.set` is unaffected.
- Recursive delete (`file.rmdir_r`) uses `lstat`, so a symlink inside the tree is
  removed as a link and never followed to delete external files.

---

## Diagnostic Limitations

### 1. Single-error recovery

The compiler stops at the first error in name resolution and type checking.
It does not collect and report multiple errors in a single pass.

**Planned fix:** Multi-error recovery is backlogged for both name resolution
(Story 84.1.8) and type checking (Story 84.1.9).

### 2. No source line display in error output

Diagnostic messages show file, line, and column but do not display the actual
source line or a caret pointing to the error location.

**Planned fix:** Stories 84.1.14 (source_line field) and 84.1.15
(human-readable display with caret) are backlogged.

### 3. Limited "did you mean?" suggestions

An unresolved name (E3011) carries no "did you mean" `fix`: a similar name is a
guess, not a deterministic repair (story 127.642). When exactly one declared
name is close (edit distance 1 or 2, names of four characters or more), the
message states it.  So do E2030 (a `std.` module) and E4027 (a member) since
127.707.

---

## Package Management

There is no package manager. The `tkc pkg` CLI commands (init, add, remove,
resolve, fetch, list) are backlogged (Stories 76.1.3a-d). Package registry is
deferred to v0.6+.

---

## Documented calls that never existed (story 136.32, 2026-09-20)

Until story 136.26 the documentation gate only type-checked its examples; it
never linked them. A documented call to a function that exists nowhere
type-checks cleanly, so 42 functions were documented across the reference
pages with no implementation reachable behind them. All 42 turned out to have
a complete C implementation in `src/stdlib/*.c` and a normative declaration in
the module's `.tki` — what was missing in every case was the i64-ABI wrapper
that maps the toke call to the C symbol. **Nothing was withdrawn**: the
wrappers were written, and the modules below now work as their pages describe.

Newly reachable: the whole of **std.yaml** (nine functions — the module was
documented end to end and entirely uncallable), all six of **std.analytics**,
five of **std.ml** (k-means, decision tree, KNN), all four of **std.sse**, the
streaming half of **std.llm**, six of **std.image**, `args.all`,
`encoding.b64urlencode`, `md.renderfile`, `toml.loadfile`, `ws.broadcast`,
`toon.fromjson` and `df.fromrows`.

Four documented calls were names that had never been part of any interface
file. They were corrected to the calls that do exist, so if you copied one of
these from an earlier version of the docs, here is where it went:

| Written as | Use instead | Why |
|-----------|-------------|-----|
| `io.readfile(path)` | `file.read(path)` (`i=file:std.file`) | std.io is the console module; reading files is std.file's job and always was |
| `io.write(s)` | `io.print(s)` | `io.print` is the no-newline write; `io.write` was never declared |
| `io.writeln(s)` | `io.println(s)` | as above |
| `http.ok(body)` | `http.resok(body)` | `http.resok` is the spelling `stdlib/http.tki` exports |
| `llm.emptystream()` | leave from the `$err` arm (`$err:e <1`) | there is no empty stream; an empty `$llmstream{}` literal left its fields uninitialised and is E4077 since 127.365 |

`yaml.empty()` and `toon.empty()` went the other way: the pages had always
used them for the `$err` arm of a `mt` over `yaml.dec`/`toon.dec`, where the
match must produce a document and the only other constructor is the call that
just failed. Both are now declared in their `.tki` and implemented.

**No longer needs std.http:** `analytics`, `dataframe` and `dashboard`
programs that call `df.fromcsv`, `df.filter`, `df.tocsv`, `df.columnstr`,
`df.groupby`, `df.shape` or the `dashboard.*` constructors link on their own.
Their wrappers used to live in `tk_web_glue.c`, which the build system
registers against the HTTP module, so such a program needed
`i=http:std.http` to link (story 136.33). Story 136.40 moved them into
`dataframe_glue.c` and `dashboard_glue.c`, which `src/stdlib_deps.c`
registers against their own modules; no import of std.http is needed
(127.522).
