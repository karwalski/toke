---
title: toke lint rules — v1
slug: lint-rules-v1
section: compiler
order: 4
---

## Introduction

`toke lint` is a standalone static analysis tool that runs on toke source files after a successful parse and type-check pass. It is distinct from the compiler's `--check` flag and from the LSP error diagnostics: the compiler rejects code that is structurally or type-theoretically wrong; the linter flags code that is legal but likely to cause problems, hard to read, or contrary to toke convention.

Rules are grouped into three categories:

| Category | Meaning |
|---|---|
| **error** | Code the compiler currently accepts but that will fail or behave incorrectly at runtime. |
| **warning** | Code that is valid but violates toke style or introduces maintenance hazards. |
| **hint** | Code that is non-idiomatic or potentially confusing, but entirely valid. No action required. |

Rules are referenced by a short kebab-case identifier (e.g. `unused-let`). The `tkc --lint` text output format (stderr, when stdout is a terminal or `--diag-text` is given) is:

```
file.tk:line:col: severity: [rule-id] message
```

With `--diag-json` (or whenever stdout is not a terminal) each finding is one JSON object on stdout:

```json
{"schema_version":"1.0","diagnostic_id":"L0001","code":"single-use-let","rule":"single-use-let",
 "severity":"hint","stage":"lint","message":"…","file":"x.tk",
 "pos":{"offset":34,"line":4,"col":3},"span":{"start":32,"end":52},
 "fix":{"span":{"start":32,"end":52},"replacement":"  let n=3"}}
```

`fix` is present only when the rule can rewrite the span deterministically (AGENTS.md §6); its `replacement` is the text that replaces `[span.start, span.end)` — an empty string means deletion. See [`--fix` rewrite mode](#--fix-rewrite-mode).

Exit codes: `--lint` exits `0` whether or not findings exist (findings are data for the consumer — the corpus gate reads `--diag-json`); a parse error exits with the compiler's usual non-zero code and lint does not run.

---

## Rule ID reference table

| Rule ID | Category | Description |
|---|---|---|
| `unused-let` | warning | A `let` binding whose value is never read |
| `unused-import` | warning | An `i=` import alias that is never referenced |
| `redundant-bind` | warning | A `let` binding of a variable to itself (`let x = x`) |
| `unreachable-code` | error | Code after a `<` (return) statement in the same block |
| `fn-name-convention` | hint | Function name uses non-camelCase style |
| `type-name-convention` | hint | Type name is not PascalCase |
| `keyword-prefix-ident` | hint | Identifier begins with a keyword prefix, confusing to human readers |
| `empty-fn-body` | warning | Function body is `{}` with no return value and no placeholder annotation |
| `mutable-never-mutated` | warning | A binding declared `mut` is never reassigned |
| `error-result-ignored` | warning | A call returning a `!`-error result type whose error case is never handled |
| `struct-field-shadow` | hint | A `let` binding inside a function uses the same name as a struct field being operated on in the same scope |
| `mut-flag-if` | warning | `let x=mut.<literal>` whose only writes are the immediately following `if`/`el` — use an expression-`if` (pattern rule) |
| `flag-soup` | warning | Two or more consecutive `if`s each assign the same variable a literal — combine with `\|\|`/`&&` (pattern rule) |
| `string-concat-chain` | warning | `concat` nested two or more deep — use interpolation or `s.join` (pattern rule) |
| `single-use-let` | hint | A `let` bound once, used exactly once, in the very next statement — inline it (pattern rule) |
| `discarded-value-result` | error | Bare `x.set/push/append(…)` statement: the new collection is discarded (pattern rule; absorbs 127.3) |
| `loop-rebuilds-array` | hint | A `lp` whose only statement is `acc=acc.append(f(i))` — a combinator may express it (pattern rule) |
| `nested-if-ladder` | hint | An `el` block whose only statement is another `if` — write `el if` (pattern rule, 131.64; fixable) |
| `negated-equality` | hint | `!(a==b)` — write `a!=b` (page-shape rule, 131.138; fixable on integer/bool operands) |
| `negated-comparison` | hint | `!(a<b)` / `!(a>b)` — write `a>=b` / `a<=b` (page-shape rule, 131.138; fixable on integer operands) |
| `modulo-emulation` | hint | `a-a/b*b` or `a-(a/b)*b` — write `a%b` (page-shape rule, 131.138; fixable on integer operands) |
| `nested-if-and` | hint | `if(a){if(b){..}}` with no `el` on either — write `if(a&&b){..}` (page-shape rule, 131.138; fixable) |

---

## Rules

---

### `unused-let`

```yaml
id: unused-let
category: warning
fixable: yes
```

**Description:** A `let` binding whose value is never read.

**Rationale:** An unused binding is almost always a mistake — either a value was computed and then forgotten, or a refactor left a dead assignment behind. Unlike many languages, toke has no `_` prefix convention for intentionally-unused bindings; if a value is not needed it should not be bound.

**Example violation:**

```toke
m=demo;
f=main():i64{
  let x=42;
  <0
};
```

`x` is bound but never read before the function returns.

**Example fix:**

```toke
m=demo;
f=main():i64{
  <0
};
```

Remove the unused binding entirely.

**Auto-fix (`toke lint --fix`):** Partial. The `let` statement is removed **only** when the right-hand side is provably inert — a literal, a variable reference, a field access, or pure arithmetic/aggregate structure over those. The implementation is an allowlist of AST node kinds (`expr_is_inert` in `src/lint.c`), so a node kind added later is treated as effectful until it is opted in.

If the right-hand side contains a call, **no fix is offered**: the diagnostic still fires (the binding really is dead) and the rewrite is left to a human. An unused *name* is not an unused *expression* — until story 127.82 the fix deleted the initialiser along with the name, so `let ok=fs.mkdir(dir);` and `let st=proc.wait(pid);` lost the directory creation and the process wait. `test/conform/C010_lint_fix_keeps_side_effects.sh` compiles and runs the fixed program and checks the directory on disk.

The stronger rewrite this section used to promise — turning `let x=f();` into a bare `f();` statement rather than dropping the fix — is **not implemented**. It is well defined only when the initialiser is exactly one call, and discarding an error-union result as a statement rather than as a binding is not yet verified to lower identically. Withdrawing the fix is the safe half of that behaviour; the rewrite is tracked as a separate story.

**Edge cases:**

- A `let` whose value flows into a subsequent `mut` reassignment chain counts as read — do not flag it.
- A `let` inside a branch that is provably unreachable is flagged by `unreachable-code` first; do not double-flag.
- In `void` functions the binding is also flagged; the fix is the same.

---

### `unused-import`

```yaml
id: unused-import
category: warning
fixable: yes
```

**Description:** An `i=` import alias that is never referenced in the module body.

**Rationale:** Unused imports increase compile-time linking overhead (when `--fix` is not used), mislead readers about the module's dependencies, and become dead weight during refactors.

**Example violation:**

```toke
m=demo;
i=http:std.http;
i=json:std.json;

f=main():i64{
  http.serve(8080);
  <0
};
```

`json` is imported but never used.

**Example fix:**

```toke
m=demo;
i=http:std.http;

f=main():i64{
  http.serve(8080);
  <0
};
```

**Auto-fix (`toke lint --fix`):** Yes. The `i=` declaration line is removed.

**Edge cases:**

- If an import alias appears only in a comment companion file (`.md`), it is still flagged — toke has no source-level comments, so the alias is unused from the compiler's perspective.
- Wildcard or re-exported imports (if supported in future versions) are exempt.
- **A type-only use counts as a use** (story 127.81). `f=g(r:c.$csvreader)` references `c`, but `parse_type_expr` lowers `alias.$rec` to a single `NODE_TYPE_IDENT` carrying the *type* token, so the alias has no node of its own; the parser keeps it on that node (story 131.81) and the rule compares it there. It used to be recovered from the source text before the type token, which failed when a comment sat between the tokens. `test/conform/C009_lint_import_is_load_bearing.sh` and `C684_qualified_type_keeps_alias.sh` pin this.
- **A struct-field type and a field resolution count as uses** (story 138.39, loke T-39). An import whose record is named only in a field of a `t=` declaration (`t=$holder{items:@$item}`) supplies that name: only the declared name and the field labels of a `t=` are this file's own, never the types inside its fields. And an import can be needed with no name of it in the file at all: `let r=srv.handle(x); <r.text` reads a field of the `$res` that `srv.handle` returns, and that record's layout is in scope only through `i=p:proto;` (without it, E4034 at `--check` and at compile, story 138.40). So when the file type-checks, an import with no syntactic use is reported only if the file without it -- and without every import already reported -- still type-checks clean. This re-check only ever withdraws a report, and it is only as good as `--check`: a shape that only codegen judges (an array or map of another module's record, a `T!E` payload, a std record; story 138.58) is not seen, and deleting its import breaks the compile. So the 137.8 caution stays in force in every file, typed or not: a foreign unqualified `$type` keeps every import. In a file without one, such a codegen-only import can still be reported, as it was before 138.39 (open: 138.58). `test/conform/C1930_import_field_type_and_resolution.sh`, D640 and D641 pin this.
- **Nothing is reported in a file that does not type-check** (story 139.15). Most often the interfaces of its user modules are not on the search path, as when `toke --lint main.tk` runs in a project built from sources. There is then nothing to re-check, and the text does not show which imports it needs: `mk.mk(3).x`, `mt mk.rk(3) {$ok:v v;$err:e 7}` and an `$err:e` passed to a call each need the module that declares the type, and none names it. Pass the interfaces with `-I` and the re-check above decides. It relies on `--check` refusing every form that needs an import, so 139.15 also made E4034 cover an `mt` on a type of an unimported module (`test/conform/C2689_mt_unimported_type_layout.sh`). D844, D845 and `test/conform/C2687_lint_import_layout_untyped.sh` pin this.

**Why a wrong answer here is dangerous.** The import list is the compiler's module manifest, not only a name-resolution scope, so deleting an import changes the emitted program:

- `resolve_stdlib_deps_imports_only` (`src/stdlib_deps.c`) selects which C runtime files are compiled into the binary — a dropped import silently drops the module's implementation from the link set;
- `register_tki_struct_types` (`src/llvm.c`) reads `stdlib/<mod>.tki` for record field → GEP indices — a dropped import makes field access fall back to index 0, the wrong field, with no diagnostic;
- `prepass_load_tki` / `resolve_stdlib_call` map the alias to a C symbol.

A false positive here therefore produces a binary that builds, reports success, and does not work. C009 asserts the damage (dependency set and emitted field index) and not merely the absence of the warning.

---

### `redundant-bind`

```yaml
id: redundant-bind
category: warning
fixable: yes
```

**Description:** A `let` binding where the right-hand side is the same identifier as the left-hand side (`let x = x`).

**Rationale:** `let x = x` is always a no-op. It most commonly appears as a copy-paste error or after a refactor renames one side but not the other. There is no toke construct where this is intentionally meaningful.

**Example violation:**

```toke
m=demo;
f=process(x:i64):i64{
  let x=x;
  <x*2
};
```

**Example fix:**

```toke
m=demo;
f=process(x:i64):i64{
  <x*2
};
```

**Auto-fix (`toke lint --fix`):** Yes. The statement is removed unconditionally because it cannot have side effects.

**Edge cases:**

- `let x = mut.x` is not redundant if mutability is intentionally being stripped or added; do not flag.
- Only exact same-name matches are flagged. `let x = y` where `y` happens to equal `x` at runtime is not detectable statically.

---

### `unreachable-code`

```yaml
id: unreachable-code
category: error
fixable: no
```

**Description:** One or more statements appear after a `<` (return) statement in the same block and can never execute.

**Rationale:** Code after a return is dead. It will never run, wastes space in the binary, and typically indicates a logic error — a missing conditional or a misplaced return. Unlike warnings, this is categorised as **error** because the programmer's intent is almost certainly not expressed by the code as written, and the dead statements may shadow a bug.

**Example violation:**

```toke
m=demo;
f=compute(n:i64):i64{
  <n*2;
  let result=n+1;
  <result
};
```

`let result=n+1` and the second `<result` are unreachable.

**Example fix:**

```toke
m=demo;
f=compute(n:i64):i64{
  <n*2
};
```

Remove or reorder the dead statements.

**Auto-fix (`toke lint --fix`):** No. The correct fix depends on intent — either the early return is wrong, or the later statements are wrong. The linter cannot determine which.

**Edge cases:**

- Only flags within the same syntactic block `{}`. A `<` in one branch of an `if`/`el` does not make statements in the other branch unreachable.
- Multiple returns in separate branches are fine and are not flagged.
- A `<` as the last statement of a block followed by the closing `}` is not flagged (trivially correct).

---

### `fn-name-convention`

```yaml
id: fn-name-convention
category: hint
fixable: no
```

**Description:** A function name uses non-camelCase style. toke convention for user-defined functions is camelCase.

**Rationale:** The toke standard library uses camelCase for all exported function names (e.g. `str.fromInt`, `http.serveWorkers`). Consistent naming across user code and stdlib makes the language easier to read and means tooling (autocomplete, documentation generators) can present a uniform interface. Snake_case function names stand out as alien in a toke codebase.

**Example violation:**

```toke
m=demo;
f=compute_total(n:i64):i64{
  <n*10
};
```

`compute_total` uses snake_case.

**Example fix:**

```toke
m=demo;
f=computeTotal(n:i64):i64{
  <n*10
};
```

**Auto-fix (`toke lint --fix`):** No. Renaming a function requires updating all call sites, which may span multiple files. The linter cannot safely rename across a project boundary in v1.

**Edge cases:**

- `main` is exempt. It is the required entry point and is always lowercase.
- Single-word function names (e.g. `parse`, `send`) conform regardless of case.
- Functions exposed as foreign-function interface (FFI) exports, if applicable, are exempt because external naming is not under toke's control.
- The `_` placeholder name (if used as a stub) is exempt.

---

### `type-name-convention`

```yaml
id: type-name-convention
category: hint
fixable: no
```

**Description:** A user-defined type name does not follow the `$lowercase` convention used in the default 59-char syntax.

**Rationale:** toke's default syntax uses `$lowercase` for user-defined struct types (e.g. `t=$user{...}`, `t=$httpreq{...}`). The `$` sigil is the visual signal that an identifier is a named type. In the legacy 86-character syntax, PascalCase was used instead (e.g. `T=UserRecord{...}`). The default syntax uses all-lowercase to stay within the 59-character set which excludes uppercase letters.

**Example violation:**

```toke
m=demo;
t=$user_record{name:$str;age:i64};
```

`user_record` uses snake_case instead of lowercase.

**Example fix:**

```toke
m=demo;
t=$userrecord{name:$str;age:i64};
```

**Auto-fix (`toke lint --fix`):** No. Same cross-file rename risk as `fn-name-convention`.

**Edge cases:**

- Built-in primitive type names (`i64`, `u64`, `$str`, `bool`, `void`, `f64`, etc.) are not flagged — they are defined by the language, not the user.
- Stdlib-defined types (`$req`, `$res`, `$httperr`, etc.) are not flagged — the user does not control stdlib naming.
- In the legacy 86-character syntax, the convention is PascalCase (`T=UserRecord{...}`). This rule applies the convention appropriate to the active syntax profile.

---

### `keyword-prefix-ident`

```yaml
id: keyword-prefix-ident
category: hint
fixable: no
```

**Description:** An identifier begins with a toke keyword as a prefix, making it visually ambiguous to human readers even though the compiler resolves it unambiguously via longest-match tokenisation.

**Rationale:** toke's lexer uses longest-match: `letfoo` is always the single identifier `letfoo`, never `let` + `foo`. This is correct and unambiguous to the compiler. However, human readers who glance at `letfoo = 5` may initially misparse it as a `let` binding — particularly when reading code quickly or in contexts with poor syntax highlighting. This hint exists to surface names that are likely to cause reader confusion.

Keyword prefixes to flag: `let`, `mut`, `if`, `el`, `lp`, `br`, `as`, `rt`.

**Example violation:**

```toke
m=demo;
f=main():i64{
  let mutcount=mut.0;
  mutcount=mutcount+1;
  <mutcount
};
```

`mutcount` starts with the keyword `mut`.

**Example fix:**

```toke
m=demo;
f=main():i64{
  let count=mut.0;
  count=count+1;
  <count
};
```

**Auto-fix (`toke lint --fix`):** No. Renaming is not mechanically safe.

**Edge cases:**

- Only alphanumeric continuations are flagged. `let` followed by `_` or a non-keyword character sequence is not a realistic source of confusion and is not flagged.
- The prefix must be an exact keyword match: `letter` starts with `let` and `ter` is not a keyword, so `letter` is flagged. `leet` starts with `l` only and is not flagged (no keyword `l` exists).
- Function parameter names, `let`-bound names, and `t=` type names are all in scope for this rule.
- This rule connects to Epic 44 (whitespace semantics clarification); see `44.1.4` for the related "did you mean?" compiler diagnostic proposal.

---

### `empty-fn-body`

```yaml
id: empty-fn-body
category: warning
fixable: no
```

**Description:** A function has an empty body (`{}`) that returns no value and carries no recognised placeholder annotation.

**Rationale:** An empty function body is almost never intentional in finished code. It most commonly appears as a stub left over from scaffolding. In a `void` function an empty body silently does nothing; in a non-`void` function it is a type error the compiler will catch. The warning targets the `void` case — where the compiler is silent but the code is almost certainly incomplete.

**Example violation:**

```toke
m=demo;
f=onConnect():void{};
```

`onConnect` has an empty body and does nothing.

**Example fix — if intentional stub:**

```toke
m=demo;
f=onConnect():void{
  let _todo=0
};
```

Add a visible placeholder to signal intent, suppressing the lint warning.

**Example fix — if the body is missing:**

```toke
m=demo;
f=onConnect():void{
  log.info("client connected")
};
```

**Auto-fix (`toke lint --fix`):** No. Whether the empty body is intentional (stub) or accidental (missing implementation) cannot be determined mechanically.

**Edge cases:**

- Functions with return type `void` are the primary target. A non-`void` empty body is already a compiler error and is not double-flagged by the linter.
- If the function body contains only whitespace but no statements, it is treated as empty for this rule's purposes.
- A function with a single `let _todo=0` or similar recognisable stub pattern is not flagged — the presence of any statement signals intent.

---

### `mutable-never-mutated`

```yaml
id: mutable-never-mutated
category: warning
fixable: yes
```

**Description:** A binding declared with `mut.` is never reassigned after its initial declaration.

**Rationale:** In toke, `let x=mut.10` explicitly opts into mutability. If the binding is never subsequently reassigned, the `mut.` annotation is pointless overhead — it misleads readers into expecting mutation that never happens. Removing it makes intent clearer and enables the compiler to apply immutability optimisations.

**Example violation:**

```toke
m=demo;
f=main():i64{
  let x=mut.42;
  <x
};
```

`x` is declared mutable but only read, never reassigned.

**Example fix:**

```toke
m=demo;
f=main():i64{
  let x=42;
  <x
};
```

**Auto-fix (`toke lint --fix`):** Yes. The `mut.` prefix is stripped from the initial value expression. 
**Fix condition (131.104):** deleting `mut.` is not type-transparent. The checker types a binding by its mutability: an int / float / bool literal, a negated literal and a std call's adopted return type an *immutable* `let` only, so `let x=mut.5; g(x)` into a `u64` parameter checks clean while `let x=5; g(x)` is E4031. The `fix` is therefore offered only when `--lint` re-checks the program with the `mut.` deleted (together with every `mut.` deletion already accepted in the same pass) and that program type-checks cleanly with every node typed exactly as before (`tk_type_identical`, or unknown on both sides); the name is bound once in the function; and at least one AST reference shows the binding's type (a use only inside `"\(...)"` interpolation does not). Otherwise the warning stands without a `fix`. In the example above `x` is untyped with `mut.` and `i64` without it, so that warning carries no fix; `let s=mut."hi"` used as `io.println(s)` does. Tests: C900, D076, D285–D289.

**Edge cases:**

- Only direct reassignment (`x=newvalue`) counts as mutation. Passing `x` to a function that internally modifies it via a pointer (if such a pattern exists in toke) would also count — flag conservatively: if any mutation is possible through aliasing, do not flag.
- Bindings that flow into a branch where mutation is conditional are not flagged, because the static analysis cannot prove the branch is never taken.

---

### `error-result-ignored`

```yaml
id: error-result-ignored
category: warning
fixable: no
```

**Description:** A function call whose return type includes an error variant (`T!E`) is used in a context where the error case is never inspected or propagated.

**Rationale:** toke stdlib functions signal failure via `!`-error result types (e.g. `str.slice` returns `str!sliceerr`). If the caller ignores the error case — for example, by binding the result directly to a `let` without any error handling — a runtime error will propagate silently or produce a panic. Explicit error handling is the convention; ignoring errors is almost always a bug.

**Example violation:**

```toke
m=demo;
i=str:std.str;
f=main():i64{
  let s=str.slice("hello";1;3);
  <0
};
```

`str.slice` returns `str!sliceerr` but the result is bound as if it were a plain `str`, with no handling of `sliceerr`.

**Example fix:**

```toke
m=demo;
i=str:std.str;
f=main():i64{
  let s=str.slice("hello";1;3);
  <mt s {$ok:v 0;$err:e 1}
};
```

Check the error case explicitly before using the value: match the result
with `$ok`/`$err` arms (or propagate it with `!` from a fallible function).
A union has no `isErr` property; reading a field of it is E4031 (127.602).

**Auto-fix (`toke lint --fix`):** No. Error handling strategy (propagate, panic, default value) is context-dependent and cannot be inferred mechanically.

**Edge cases:**

- If the result is immediately passed to another function that accepts the full `T!E` type, the error is not ignored — do not flag.
- Functions that return `void!E` where the `void` case is discarded (bare call statement) are flagged for the unhandled error, not for the discarded void.
- This rule requires type information from the type-checker pass; it cannot run on parse output alone.

---

### `struct-field-shadow`

```yaml
id: struct-field-shadow
category: hint
fixable: no
```

**Description:** A `let` binding inside a function uses the same name as a field of a struct type that is actively being constructed or destructured in the same scope.

**Rationale:** When a function receives a struct parameter `a:$Vec2` with field `x` and later writes `let x=...`, the local `x` shadows the conceptual `a.x` that readers expect to see referenced. This is not an error — `x` and `a.x` are distinct — but it increases the cognitive load of reading the function and is a common source of bugs when the wrong `x` is used in an expression.

**Example violation:**

```toke
m=demo;
t=$Vec2{x:i64;y:i64};
f=scale(a:$Vec2;factor:i64):$Vec2{
  let x=a.x*factor;
  let y=a.y*factor;
  <$Vec2{x:x;y:y}
};
```

`let x` and `let y` shadow the field names of `$Vec2`, which is being operated on in the same scope.

**Example fix:**

```toke
m=demo;
t=$Vec2{x:i64;y:i64};
f=scale(a:$Vec2;factor:i64):$Vec2{
  <$Vec2{x:a.x*factor;y:a.y*factor}
};
```

Inline the expressions to avoid the shadowing locals.

**Auto-fix (`toke lint --fix`):** No. Inlining may not always be safe or readable, especially when the expression is large.

**Edge cases:**

- Only flags when the shadowing name matches a field of a struct type that appears in the same function's parameter list or a `let` binding within the same scope.
- Does not flag if the struct type has no fields with that name reachable in the current scope.
- A single-letter field name collision (e.g. `x`, `y`) is more likely to be flagged than longer names — this is by design; short generic names on structs with matching fields are the highest-risk case.

---

## Pattern rules (Epic 131)

Story 131.9. These rules encode `docs/spec/idiom-v0.4.md` rules 1, 2, 5, 6/8, 7 and the value-semantics gotcha from the syntax card as AST-decidable, low-false-positive checks. They run in the same pass as the base rules, need no type information to *report* (the `single-use-let` *fix* consults the type checker, 131.59), and are the rule ids the idiom judge (131.10) and the corpus sweep (131.13) consume. Three of them carry a deterministic `fix` (`single-use-let`, `string-concat-chain` when armed, `nested-if-ladder`); the rest are report-only.

Implementation notes shared by every pattern rule:

- Identifiers inside `"\(…)"` interpolation are not in the AST (the string literal is a leaf), so every reference census also scans string text. A use that exists only inside an interpolation counts as a use but is never a fix target.
- "Literal" means an int/float/string/bool literal or a negated numeric literal.
- Rules never double-report a construct: an inner `concat` chain inside a flagged chain, or a flag `if` inside a `flag-soup` run, is reported once.

---

### `mut-flag-if`

```yaml
id: mut-flag-if
category: warning
fixable: no
```

**Description:** `let x=mut.<literal>;` immediately followed by a statement-`if` (with any `el`/`el if` chain) in which every branch is exactly one assignment `x=…`, the conditions never read `x`, and no other statement in the function writes `x`.

**Rationale:** Idiom rule 1 — an `if` yields a value, so the flag is an expression-`if` written the long way (11 tokens vs 9 for the two-branch case, and the `mut` is dead intent). A missing `el` branch is included: the literal is the `el` value.

**Example violation:**

```toke
m=demo;
f=grade(x:i64):i64{
  let g=mut.0;
  if(x>0){g=1}el{g=2};
  <g
};
```

**Example fix:**

```toke
m=demo;
f=grade(x:i64):i64{
  <if(x>0){1}el{2}
};
```

**Auto-fix (`tkc --lint --fix`):** No. Moving the branch expressions into an expression-`if` reorders nothing in the simple case, but a branch RHS may call a function with side effects and the rewrite would change evaluation relative to the condition of a later `el if`; the story fixes the rule as report-only.

**Edge cases:**

- A branch with a second statement (`{k=1;a=2}`) is not flagged.
- A later write anywhere in the function (`g=g+1`, a loop that mutates `g`) means the flag is a real accumulator — not flagged.
- If the condition reads the flag (`if(h==0){h=5}`) it is not flagged.
- Two consecutive `if`s that both write the flag are `flag-soup`, not `mut-flag-if`.

---

### `flag-soup`

```yaml
id: flag-soup
category: warning
fixable: no
```

**Description:** Two or more consecutive statement-`if`s (adjacent siblings, so nothing reads the variable in between) each of which is `if(cond){x=<literal>}` — optionally with `el{x=<literal>}` — for the same `x`, with conditions that never read `x`. Reported once, at the first `if` of the run, with the run length.

**Rationale:** Idiom rule 2 — boolean logic short-circuits; simulating `||`/`&&` with a flag is longer and hides the predicate.

**Example violation:**

```toke
m=demo;
f=isweb(p:str):bool{
  let ok=mut.false;
  if(p=="https"){ok=true};
  if(p=="ssh"){ok=true};
  if(p=="sftp"){ok=true};
  <ok
};
```

**Example fix:**

```toke
m=demo;
f=isweb(p:str):bool{
  <p=="https"||p=="ssh"||p=="sftp"
};
```

**Auto-fix:** No. Whether the combined condition is `||`, `&&` or a mix depends on the literals and the order of assignments; the linter reports the run, the author picks the predicate.

**Edge cases:**

- Assignments of non-literals (`ok=a`) do not count.
- Runs on different variables interleaved (`ok`, `no`, `ok`) are not runs.

---

### `string-concat-chain`

```yaml
id: string-concat-chain
category: warning
fixable: gated (see below)
```

**Description:** A `concat` call — module style `s.concat(a;b)` where `s` is an import alias, or method style `a.concat(b)` — whose receiver or any argument is itself a `concat` call (nesting depth ≥ 2). The message states the depth.

**Rationale:** Idiom rule 5 — nested `concat` is the most expensive way to build a string in tokens (18 for three parts) and the hardest to read. Interpolation `"\(a)\(b)"` or one `s.join(sep;parts)` is flat.

**Example violation:**

```toke
m=demo;
i=s:std.str;
f=label(a:str;b:str):str{
  <s.concat("x=";s.concat(a;s.concat(", y=";b)))
};
```

**Example fix:**

```toke
m=demo;
i=s:std.str;
f=label(a:str;b:str):str{
  <"x=\(a), y=\(b)"
};
```

**Auto-fix:** Implemented but **dormant**: the `fix` field is emitted only when `TKC_LINT_CONCAT_FIX` is armed — the environment variable set to a non-empty value other than `0`, or the compiler built with `-DTKC_LINT_CONCAT_FIX=1`. Armed, the fix is offered only when all of these hold (131.110, the 131.59 / 131.104 discipline; AGENTS.md §6 — absent if uncertain):

- the program type-checked cleanly immediately before linting (`LintOptions.typed`), so the checker's node types can be trusted;
- every `concat` in the chain is **module style** through an import alias that resolves to `std.str` (and is that alias, not a local of the same name), and the checker typed the call `str`;
- every leaf is a string literal (spliced verbatim, escapes included) or an identifier the checker typed exactly `str` (`\(name)`); a missing or unknown type never qualifies;
- the rewritten program lexes, parses and type-checks cleanly (`LintOptions.recheck`).

Those conditions make the rewrite value-preserving: `"\(x)"` of a `str` is `x`, so interpolating str operands concatenates exactly what `str.concat` concatenates. A chain that fails any of them keeps its warning without a fix. Before 131.110 the rewrite was AST-only and turned an array chain `a.concat(b).concat(d)` into `"\(a)\(b)\(d)"` (E4032); D295 and C921 hold that closed.

**Method-style chains are never fixed.** The checker types neither the receiver nor the result of a method-style `concat` (`a.concat(b)` is untyped / `TY_UNKNOWN` for a `str` and an array alike), so nothing distinguishes a str chain from an array chain (D296). Making them fixable needs the checker to type method-style `concat` first.

**What remains before arming (owner / product decision — not taken here):**

1. Epic 127.7 / 127.10 (interpolation memory bugs) must be closed or shown not to affect the rewrite; that was the original reason for the gate.
2. Decide whether a module-style-only fix is enough to arm, or whether the checker should first type method-style `concat` (receiver and result) so the common `a.concat(b).concat(c)` spelling is fixable too.
3. 127.318: a method-style **array** `concat` chain passes the checker and is mis-lowered (wrong length and elements). Not this rule's defect, but it is the shape the rule flags, and its warning text recommends interpolation, which does not apply to arrays; the message may want to name the str case only.
4. Then flip the default in `src/lint.c`, drop the env gate, and update D061 (fix absent while dormant) and D062/D063/D295–D299, which exercise the armed state.

**Edge cases:**

- Depth counts nesting, not argument count: `s.concat(a;b;c)` is depth 1.
- A chain whose leaf is any other call (`s.trim(b)`) is reported but never fixable.
- The fix span runs from the leftmost operand to the outer call's closing `)`; if that slice is not paren-balanced (e.g. a parenthesised receiver) the fix is withheld.

---

### `single-use-let`

```yaml
id: single-use-let
category: hint
fixable: yes (allowlisted initialisers)
```

**Description:** `let v=<expr>;` (not `mut`) where `v` is bound exactly once in the function, referenced exactly once, and that reference is inside the very next statement.

**Rationale:** Idiom rules 6 and 8 — chain postfix calls and never bind a value you use once. The hint is the corpus's most frequent pattern finding (first sample: 89 hits in 200 records).

**Example violation:**

```toke
m=demo;
f=setbit(x:i64;y:i64):i64{
  let mask=1<<y;
  <x|mask
};
```

**Example fix:**

```toke
m=demo;
f=setbit(x:i64;y:i64):i64{
  <x|(1<<y)
};
```

**Auto-fix:** Yes, when the rewrite is deterministic:

- the initialiser is on the side-effect-free allowlist — literal (a string literal without interpolation), identifier, `x.field`/`x.len` on an identifier chain, `x.get(i)` on an identifier with an allowlisted index, and arithmetic / comparison / logic / unary / `as` over allowlisted operands; **any call** is off the list;
- the single use is AST-visible (not inside `"\(…)"`), not under a `lp`, closure, `mt`, `sc` or `spawn` inside the next statement (re-evaluation or capture would change meaning), and not the initialiser of a `let y=mut.v` (`mut.<compound>` is a parse hazard);
- the next statement does not assign or rebind any identifier the initialiser mentions;
- **the inlined expression is the same typed value the binding was (131.59).** A `let` is not type-transparent in toke: `let count=segs.len` binds an untyped (i64) local while `segs.len` is u64, so `right>=count` and `right>=segs.len` are different comparisons, and `let n=a.len; n-4` is `-1` where `a.len-4` is RT002. `--lint` therefore type-checks the file silently first (imports, names, types — no diagnostics from those stages are reported) and offers the fix only when the file checks with no error, the `let` has **no type annotation**, and the checker gave the use and the initialiser **identical** types (an unknown type is never identical to anything; a string literal without interpolation or a bool literal is typed by its token, so it qualifies even where the checker infers no type for the use, such as a method receiver `w.contains(c)`). A **numeric literal** is typed by its slot, not by itself (beside a u64 it narrows and the operation lowers unsigned: `let k=5; a.len-k` is `-2`, `a.len-5` is RT002), so a literal is inlined only as an operand of a binary operator whose other operand is i64 (f64 for a float literal), or as the whole value of `<` in a function declared exactly `i64` (`f64`). A file that does not type-check — including one whose imports need `-I` paths that were not given — keeps the hint without a fix.

The initialiser text is spliced at the use, parenthesised unless it is atomic, already parenthesised, or fills a whole expression slot (`f(v)`, `x=v`, `{v}`), and the `let` line is deleted. One fix covers the contiguous span from the `let` to the use, which is what makes chains of inlines compose under the overlap rule (see `--fix` rewrite mode). Otherwise the hint is reported without a `fix`.

**Edge cases:**

- A `let` whose only use is in a later (not the next) statement is not flagged.
- Shadowing anywhere in the function (a parameter, loop variable, match binding or second `let` of the same name) disables the rule for that name.
- The use as `x.v` field name does not count as a reference.

---

### `discarded-value-result`

```yaml
id: discarded-value-result
category: error
fixable: yes (unique mut receiver)
```

**Description:** A statement that is a bare method-style call `x.set(…)`, `x.push(…)` or `x.append(…)`. Arrays and maps have value semantics — these calls return a new collection and the bare statement discards it (syntax card: "a bare `arr.set(i;v);` or `arr.push(v);` statement does NOT mutate; bare push can crash at runtime"). Absorbs Epic 127.3.

**Rationale:** The program does not do what it says. Categorised **error** because the discarded value is a bug in every case; the corpus gate hard-fails on it (131.10).

**Example violation:**

```toke
m=demo;
f=main():i64{
  let arr=mut.@(1;2);
  arr.set(0;5);
  <arr.len
};
```

**Example fix:**

```toke
m=demo;
f=main():i64{
  let arr=mut.@(1;2);
  arr=arr.set(0;5);
  <arr.len
};
```

**Auto-fix:** The message always names the rewrite (`x=x.set(...)`). The `fix` (insert `x=` before the statement) is emitted only when the receiver is a plain identifier bound exactly once in the function and that binding is `let x=mut.…` — then `x=x.m(…)` is guaranteed to compile and to be the intended write. An immutable receiver, a field receiver (`p.items.push(v)`), or a call inside a closure/`sc`/`spawn` is reported without a fix.

**Edge cases:**

- Module-style calls through an import alias (`vec.push(v;1)`, `set.add(…)`) are not flagged: `std.vec`/`std.set` are reference collections that mutate in place. Only method style on a non-alias receiver is value-semantic.
- A user function named `set`/`push`/`append` (UFCS target) disables the rule for that name.
- `mutable-never-mutated` treats a bare self-update as the author's intended write, so the two rules never both fire on one binding and their fixes compose (`let arr=mut.…` keeps `mut`, the call gains `arr=`).

---

### `loop-rebuilds-array`

```yaml
id: loop-rebuilds-array
category: hint
fixable: no
```

**Description:** A `lp` whose body is a single statement `acc=acc.append(<expr>)` (or `push`) where `<expr>` mentions the loop variable and not `acc`. The message distinguishes three shapes: `acc=acc.append(xs.get(i))` (a copy/slice), `acc=acc.append(f(xs.get(i)))` (a per-element transform) and index-only values (a range).

**Rationale:** Idiom rule 7 — prefer `map`/`filter`/`slice` to a loop that rebuilds an array when the body is a plain per-element function.

**Example violation:**

```toke
m=demo;
f=dbl(x:i64):i64{<x*2};
f=main():i64{
  let xs=@(1;2;3);
  let acc=mut.@();
  lp(let i=0;i<xs.len;i=i+1){acc=acc.append(dbl(xs.get(i)))};
  <acc.len
};
```

**Example fix:**

```toke
m=demo;
f=dbl(x:i64):i64{<x*2};
f=main():i64{
  let xs=@(1;2;3);
  let acc=xs.map(&dbl);
  <acc.len
};
```

**Auto-fix:** No — hint only until 131.2 confirms `map`/`filter`/`slice` are correct for every element type and Epic 127.4 closes.

**Edge cases:**

- Any second statement in the body, an early `br`, or an append that reads the accumulator (`acc.len`) means the loop is stateful — not flagged.
- Loops whose bounds are not `0..xs.len` still match (the copy/slice message covers them); the hint is advisory.

---

### `nested-if-ladder`

```yaml
id: nested-if-ladder
category: hint
fixable: yes
```

**Description:** An `if` (statement or expression form) whose `el` branch is a block holding exactly one statement, and that statement is another `if`: `if(a){x}el{if(b){y}el{z}}`. Story 131.64.

**Rationale:** Idiom rule 1 and the `cond-elif-chain` catalogue entry (canonical form `a`, the `el if` chain; form `b` is this ladder). `regen/quality_rubric.md` counts an el-if chain as **one** nesting level (`> 3` flags, `> 4` fails a record), so every `el{if}` rung costs one level of depth that the chain does not. The threshold is therefore one rung: every ladder is reported. It is reported **once**, at its top rung, and the message names the ladder's rung count (`el if` links inside the ladder are free and not counted).

**Example violation:**

```toke
m=demo;
f=tier(x:i64):i64{
  <if(x>90){3}el{if(x>80){2}el{1}}
};
```

**Example fix:**

```toke
m=demo;
f=tier(x:i64):i64{
  <if(x>90){3}el if(x>80){2}el{1}
};
```

**Auto-fix (`tkc --lint --fix`):** Yes. The fix replaces the top rung's `el{ … }` with `el ` followed by the inner `if` exactly as written; the fixpoint loop re-lints and takes the next rung, so a ladder of any length becomes one chain in one invocation. The AST after the rewrite differs only in that the else child is the `IF_STMT` itself rather than a `STMT_LIST` holding only it; the block declares no binding, so `let` scoping (spec v0.4 §I) is unchanged. The fix is **absent** (the hint still fires) when:

- anything but whitespace separates `el`, `{` and the inner `if`, or anything but whitespace and at most one `;` follows the inner `if` before `}`;
- `(*`, `//` or `#` appears in the block outside a string literal — a comment would be dropped or moved;
- the outer `if` is in value position and the inner `if` has no `el` — an expression-`if` requires one, so `el if(b){y}` would not parse there.

**Edge cases:**

- An `el` block with a second statement (`el{let b=a+1;if(b>0){…}}`) is not a ladder — not flagged.
- An `if` nested in the **then** branch (`if(a){if(b){…}}`) is not this rule: merging it into `&&` changes behaviour when the outer `if` has an `el`. With no `el` on either, it is [`nested-if-and`](#nested-if-and).
- `el if` chains are already canonical — not flagged.

---

## Page-shape rules (story 131.138)

The specification page withdrawn by story 132.15 told writers to spell four operators the long way: `!(a==b)` for `!=`, `!(a>b)` for `<=`, a nested `if` for `&&`, and `a-a/b*b` for `%`. Every one compiles, and corpus records written to that page still carry them (the toke-corpus sweep detects them with its own regexes, 131.135). These four hints let every `tkc --lint` consumer see them. All four are hints: the `--lint` exit status does not change.

A `fix` is offered only where the rewrite is the same program in every case (AGENTS.md §6). The operator rules consult the checker's types (`--lint` type-checks the file silently first); a file that does not type-check keeps the hint without a fix.

### `negated-equality`

```yaml
id: negated-equality
category: hint
fixable: yes (integer or bool operands)
```

**Description:** `!(a==b)`. Message: ``"`!(a==b)` negates a comparison toke has as one operator — write `a!=b`"``.

**Auto-fix:** `!(a==b)` becomes `a!=b`, the text inside the parentheses kept as written. Offered only when both operands are integers (or both bools) by the checker's types, and the parent takes a comparison unparenthesised (anything but a unary, `as`, `!` propagation, field or index, or a binary operator other than `&&`, `||`, `&`, `|`, `^`). **No fix on `f64`/`f32`:** `!=` lowers to `fcmp one`, so on NaN `!(x==y)` is true and `x!=y` is false. No fix on `str`.

### `negated-comparison`

```yaml
id: negated-comparison
category: hint
fixable: yes (integer operands)
```

**Description:** `!(a<b)` or `!(a>b)`. Message: ``"`!(a>b)` negates a comparison toke has as one operator — write `a<=b`"`` (or `<` / `>=`). `!(a<=b)` and `!(a>=b)` are not reported.

**Auto-fix:** `a>=b` / `a<=b`, under the same conditions as `negated-equality`, integers only: on NaN `!(x>y)` is true and `x<=y` is false.

### `modulo-emulation`

```yaml
id: modulo-emulation
category: hint
fixable: yes (integer operands)
```

**Description:** `a-a/b*b` or `a-(a/b)*b`, where both `a`s and both `b`s are the same name, field path or integer literal written the same way. Message: ``"`a-a/b*b` computes the remainder the long way — write `a%b`"``.

**Auto-fix:** `a%b`, when all four operands are integers. Integer `/` truncates toward zero and `%` takes the sign of the dividend, so the two are equal for every sign; both trap RT004 (exit 1) for `b==0` and for the most negative value by `-1`; the only difference is the trap message's word (`remainder` for `division`). No fix on floats, where `x-x/y*y` is not a remainder.

### `nested-if-and`

```yaml
id: nested-if-and
category: hint
fixable: yes
```

**Description:** an `if` with no `el` whose block holds exactly one statement, another `if` with no `el`: `if(a){if(b){..}}`. A chain `if(a){if(b){if(c){..}}}` is reported once; the diagnostic's position and the fix span both start at the outermost `if`. Message: ``"`if(a){if(b){..}}` with no `el` on either is `&&` — write `if(a&&b){..}`"``.

**Auto-fix:** `if(a&&b){..}` with the inner block as written; an operand that cannot stand bare beside `&&` is parenthesised: an `||`, an `mt` match and an expression-`if` (the parser accepts the last two only at the head of an expression, so `a&&mt x{..}` does not parse), and any operand that is not an operator expression, call, cast, `!`-propagation, index, field, name or literal. `&&` short-circuits, so `b` runs exactly when it did. The `--fix` fixpoint loop folds a chain one level per round. **No fix** when a comment (`(*`, `//`, `#`) sits in the outer block, or anything but whitespace and one `;` separates the blocks.

**Not reported:** an `el` on either `if` (`&&` would change which branch runs), or a second statement in the outer block.

Tests: `test/diagnostics/D730`–`D734`, `test/conform/C2101` (a differential over every sign combination and the two traps).

---

## `--fix` rewrite mode

`tkc --lint --fix file.tk` rewrites the file in place; `tkc --lint --fix --dry-run file.tk` prints a line diff on stdout and leaves the file alone. Every fixable diagnostic carries `fix: {span: {start, end}, replacement}`; the base rules' deletions are replacements with an empty string (`mutable-never-mutated` now replaces just the `mut.` token rather than the statement).

Application rules:

1. Fixes are applied **right-to-left by `span.start`** so earlier offsets stay valid.
2. Two fixes **overlap** when the lower-offset one ends after the start of a fix already applied; the first (rightmost) is kept, the rest are skipped and a note is printed (`tkc: note: N fix(es) skipped …`).
3. After a round of fixes the buffer is **re-lexed, re-parsed and re-linted**, and the cycle repeats until no fix applies (16 rounds max). This is what makes chained inlines (`let a=3; let b=a+1; let c=b*2; <c` → `<((3+1)*2)`) converge in one invocation and makes `--fix` **idempotent**: a second run changes nothing (asserted by every `expected_fixed_output` test in the D-series).
4. If any intermediate result fails to parse, nothing is written and `tkc` exits with the internal-error code.

Diagnostics are printed for the first round only; fixes discovered in later rounds are consequences of the first round's rewrites.

Conformance tests for this mode live in `test/diagnostics/D055`–`D079` (and `D230`–`D232`, `test/conform/C795` for `nested-if-ladder`) and use three runner keys added for 131.9: `expected_absent_codes` (rule ids that must not appear), `expected_fix_absent_for` (rule ids whose diagnostics must carry no `fix`), and `expected_fixed_output` (the file after `--lint --fix`, plus the idempotency check); `env:` sets environment variables such as `TKC_LINT_CONCAT_FIX=1`.
