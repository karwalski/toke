---
title: Error Codes
slug: errors
section: reference
order: 3
---

The toke compiler emits structured JSON diagnostics with stable error codes. Error codes are permanent — they are never renumbered or redefined. Each code belongs to a series that identifies the compilation stage that emits it.

## Error Code Series

| Series | Range       | Stage              |
|--------|-------------|--------------------|
| E1xxx  | 1000--1999  | Lexer              |
| E2xxx  | 2000--2999  | Parser             |
| E3xxx  | 3000--3999  | Name Resolution    |
| E4xxx  | 4000--4999  | Type Checker       |
| E5xxx  | 5000--5999  | Arena Validator    |
| E6xxx  | 6000--6999  | IR Lowerer         |
| E8xxx  | 8000--8999  | FFI                |
| E9xxx  | 9000--9999  | Codegen / Internal |
| Wnxxx  | same ranges | Warnings — the number, not the emitting pass, sets the stage |

The `stage` field of every JSON diagnostic is derived from the code's number
(`phase_for_code` in `src/diag.c`), so it reads `lex`, `parse`,
`name_resolution`, `type_check`, `arena_check`, `ir_lower`, `ffi` or `codegen`.
Each section's **Stage** row gives that value first; when another pass
actually emits the code, the row says so in parentheses (for example E2030 is
`parse`, emitted by name resolution). `make check-error-codes` gates both rows.

The `source_line` field holds the text of the diagnostic's line. A line longer
than 1023 bytes is cut on a UTF-8 character boundary, never inside a
multi-byte character, and the record then also carries
`"source_line_truncated": true`. The field is absent when the line is whole.

---

## Lexer Errors (E1xxx)

### E1001

**Invalid escape sequence**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex   |

Emitted when a backslash in a string literal is followed by a character that is not one of `"`, `\`, `n`, `t`, `r`, `0`, `x`, or `(`. Also emitted when `\x` is not followed by exactly two hex digits.

<!-- skip-check -->
```text
f=bad(): $str { < "\q" };
```

Triggers E1001.

**Fix:** Use a valid escape sequence. Valid escapes are `\"`, `\\`, `\n`, `\t`, `\r`, `\0`, and `\xHH` (two hex digits).

---

### E1002

**Unterminated string literal**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex   |

The lexer reaches end-of-input before encountering a closing `"`.

<!-- skip-check -->
```text
f=bad(): $str { < "unterminated };
```

Triggers E1002.

**Fix:** Add the closing `"` to terminate the string literal.

---

### E1003

**Character outside permitted character set**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex   |

Any byte that is not whitespace, alphanumeric, or a recognized symbol triggers this error. toke uses ASCII only.

```text
m=test;
f=bad(): i64 { < 1 };
```

The above is valid; E1003 triggers when non-ASCII characters like `£` appear in source.

**Fix:** Remove or replace the non-ASCII character with valid ASCII.

**Underscore in an identifier.** `_` is not in the default alphabet
(`toke-spec-v0.4.md` §G: identifiers are lowercase `a-z` and digits `0-9`;
uppercase is E2002). `let max_val=3;` draws E1003 with the message
`identifier 'max_val' contains underscore; toke identifiers are lowercase
letters and digits only (a-z, 0-9; spec v0.4 section G); `toke --migrate`
removes underscores` and `expected` `identifier of lowercase letters and
digits only (a-z, 0-9)`. A leading underscore (`_x`) says `starts with
underscore` and expects `identifier starting with a lowercase letter (a-z)`.
No `fix` field: joining the words can collide with another name (`to_int`
beside `toint`), so `toke --migrate` owns the rewrite.

---

### E1004

**Digit-leading or unterminated identifier**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex |

Emitted when an identifier begins with a digit, or a token cannot be closed.

### E1005

**Invalid numeric literal**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex |

Emitted for a malformed number (e.g. a bad hex/float form).

### E1006

**Uppercase keyword in default syntax mode**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex |

Emitted when an uppercase-cased keyword is used where the default (lowercase) profile expects it lowercase.

### E1007

**Unterminated comment**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | lex |

Emitted when a `(*` comment is still open at end of file. Comments nest, so a
`(*` inside a comment (e.g. `COUNT(*)`) opens another level and takes the `*)`
meant for the outer one. Reported at the outermost `(*`, naming the nested
opener. No fix field (story 138.10).

## Lexer Warnings (W1xxx)

### W1010

**String interpolation `\(…)` not supported in the legacy profile**

| Field    | Value   |
|----------|---------|
| Severity | warning |
| Stage    | lex     |

Emitted when a `\(` interpolation appears in a string literal while compiling in the
**legacy (80-column) profile**, which does not support interpolation. In the default
profile, `\(expr)` interpolation **is** supported for scalar values (interpolating a
composite value is the compile error `E4032` — see [types](/docs/reference/types/)).

**Fix:** in legacy-profile code, build the string with `str.concat()`; or use the
default profile, where `\(expr)` works.

---

### W1001

**Lossy cast**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | type_check |

Warns that a cast loses information (e.g. `f64` to `i64`).

### W1011

**Identifier starts with a keyword prefix**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | lex |

Hint that an identifier begins with a reserved keyword prefix.

### W1020

**Foreign keyword detected**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | lex |

Cross-language hint: a keyword from another language was detected.

The same code covers foreign comment markers. toke's comment form is
`(* ... *)` (spec v0.4 §H, story 127.198); `//` and `#` are not comment syntax,
so the lexer skips each to end of line as recovery and warns "toke comments are
written (* comment *)". **Fix:** `replace '// comment' with '(* comment *)'`
(or `'# comment'`), offered only when the comment's text holds no `(*` or `*)`
-- either one would change where the rewritten comment ends. Pinned by D201
and D202.

Not emitted where toke has a name spelled like the keyword (story 138.10):
after `let`, before `=` or a `:` that does not end the line, and -- for the
statement and declaration keywords (`def`, `return`, `class`, `var`, `else`,
`while`, ...) -- before an operator or closing punctuation (`def.a`,
`f(def)`). Value-like words (`None`, `null`, `nil`, `undefined`, `True`,
`False`) and `print` / `printf` / `console` still warn in value position.

### W1021

**Raw control byte in string literal**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | lex |

A string literal's text holds a raw control byte: 0x00-0x08, 0x0B, 0x0C,
0x0E-0x1A or 0x1C-0x1F. Tab, line feed, carriage return and ESC (0x1B) are
not reported. The byte compiles to the same string as its escape, but it is
invisible in an editor and a raw NUL cuts `source_line` short; the corpus
control-byte guard rejects a program that holds one (story 131.32).

**Fix:** replace the byte with its `\xHH` escape. The `fix` field names it
(`replace the raw byte with \x00`); the escape and the byte are the same
string, so the fix is exact. One warning per byte. A control byte inside a
`\(...)` interpolation is outside the literal's text and is E1003.

It is a warning, not an error, because the spec permits any UTF-8 in string
literal content (`toke-spec-v0.4.md` §G).

## Parser Errors (E2xxx)

### E2001

**Declaration ordering violation**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

A toke source file must follow the declaration order: `m` (module), `i` (import), `t` (type), `c` (constant), `f` (function). This error fires when a declaration appears out of order or when the `m=` declaration is missing.

<!-- skip-check -->
```text
f=bad(): i64 { < 0 };
```

Triggers E2001 (missing module declaration).

**Fix:** Ensure declarations appear in the required order, starting with `m=`.

---

### E2002

**Unexpected token**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

The parser encountered a token it cannot consume in the current grammatical context.

```text
m=test;
f=bad(): i64 { < 1 };
```

E2002 triggers when an unexpected token appears (e.g. a stray symbol).

**Fix:** Check for typos or misplaced operators near the reported position.

---

### E2003

**Missing semicolon**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

A semicolon is required between consecutive statements inside a block. Semicolons may be elided before `}` or at end-of-file.
<!-- skip-check -->
```text
m=test;
f=bad(): i64 { let x = 1 let y = 2; < x };
```

Triggers E2003.

**Fix:** Add a `;` between the two statements.

---

### E2004

**Unclosed delimiter**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

A `(`, `[`, or `{` was opened but the matching closing delimiter was not found.
<!-- skip-check -->
```text
m=test;
f=bad(): i64 { < (1 + 2 };
```

Triggers E2004.

**Fix:** Add the matching `)`, `]`, or `}`.

---

### E2010

**Pointer type outside extern function**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | parse (emitted by the type checker) |

Pointer types (`*T`) are only valid in extern (bodyless) function signatures. Using `*T` in a function with a body produces this error.
<!-- skip-check -->
```text
m=test;
f=bad(s: *u8): i64 { < 42 };
```

Triggers E2010.

**Fix:** Either remove the pointer type or make the function an extern declaration (remove the body).

---

### E2005

**Unexpected token in type position**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

Emitted when a non-type token appears where a type expression is required.

### E2015

**Duplicate field name in struct declaration**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | parse |

Emitted when a struct declares the same field name twice.

## Import/Module Errors (E2xxx continued)

### E2030

**Unresolved import**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | parse (emitted by name resolution) |

The module path in an `i=` declaration does not resolve to any `.tki` interface file on the search path.

A `std.*` path is checked the same way (story 127.42): a standard-library module is real only when it is registered in the compiler's native-glue registry or ships a `.tki` interface. Before that check, any `std.<anything>` was accepted and the generic `tk_<mod>_<m>_w` call rule fabricated symbols for it, so a typo surfaced only as a link failure — or, under `--check`, not at all.

**Fix:** Check the module path spelling and ensure the dependency is available. For a `std.*` import whose module name is within edit distance 2 of exactly one known module, the diagnostic carries a `did you mean 'std.<module>'?` fix; otherwise no fix is offered, because the intended module is not determined. A user-module path (one not under `std.`) never carries the fix (story 127.309): a missing user module is not a misspelt stdlib module, so `i=lib:lib` is not rewritten to `std.log`.

---

### E2031

**Circular import detected**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | parse (emitted by name resolution) |

The import graph contains a cycle. Module A imports B which (directly or transitively) imports A.

**Fix:** Restructure modules to break the circular dependency.

---

### E2035

**Malformed version string in import**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | parse (emitted by name resolution) |

The optional version string in an import declaration does not match the expected `MAJOR.MINOR` or `MAJOR.MINOR.PATCH` format.
<!-- skip-check -->
```text
m=test;
i=io:std.io "abc";
```

Triggers E2035.

**Fix:** Use a valid version string like `"1.0"` or `"1.0.0"`.

---

### E2036

**No compatible version found**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | parse (reserved for name resolution; not yet emitted) |

Reserved. Interface files were found but none match the requested version constraint.

---

### E2037

**Version conflict between imports**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | parse (emitted by name resolution) |

Two import declarations reference the same module path with different major versions. toke does not support diamond-dependency version conflicts within a single compilation unit.

**Fix:** Align all imports of the same module to the same major version.

### E2038

**Withdrawn concurrency surface: `std.task` or `spawn`**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`sc` is the one concurrency construct (ADR-0017). The `std.task` module and the
`spawn` form it needed are withdrawn (127.572). One E2038 is reported at the
import, at each `task.*` call and at each `spawn X`, all in one run, and each
names its replacement:

| Withdrawn | Write |
|---|---|
| `i=task:std.task;` | nothing: `sc` needs no import |
| `task.scope()` | a block, `sc{..}` |
| `task.spawn(s;&f)`, `spawn &f` | `let h=sc f();` inside the block; `f` may take arguments |
| `task.awaitall(s)` | nothing: every way out of the block joins its tasks |
| `task.result(h)` | `h()` inside the block; the result has `f`'s own type |
| `task.cancel(s)` | no replacement: every task started runs to its end |

**Fix:** `spawn X` carries `sc name()` when `X` is `&name`, and `sc X()` when
`X` is a name, a closure literal, a call or an element (`spawn mk(4)` becomes
`sc mk(4)()`), where that function takes no parameters,
cannot fail, and the task is legal where the `spawn` stands: a statement of its
own, or a `let` with no annotation whose uses can read a handle, directly in an
`sc` block of the same function body. There is no `fix` anywhere else, or for
any other operand, the import or a `task.*` call: a fallible task's result has
to be read ([E4084](#e4084)), a closure needs an `sc` block of its own
([E4082](#e4082)), an `{arena}` block has to hold the whole `sc` block, and the
rest needs arguments or moves statements into a block.

<!-- skip-check -->
```text
m=test;
f=w():i64{<42};
f=main():i64{
  let r=mut.0;
  sc{let h=spawn &w;r=1};
  <r
};
```

The same program with `sc`:

```toke
m=test;
f=w():i64{<42};
f=main():i64{
  let r=mut.0;
  sc{let h=sc w();r=h()};
  <r
};
```

---

## Name Resolution Errors (E3xxx)

### E3011

**Identifier not declared**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | name_resolution |

A reference to an identifier that does not exist in any enclosing scope.
<!-- skip-check -->
```text
m=test;
f=bad(): i64 { < x };
```

Triggers E3011.

A `$name` in a type position whose only declaration is a module alias or a
sub-namespace is E3011 too (`$json` with `std.json` imported): an alias is
not a type (127.251). Before 127.251 it resolved and nothing checked it, so a
`b:$json` parameter accepted any value.

The stdlib type names are lower-case since 127.251. An old spelling --
the bare upper-case `DbErr`, or one of the seven renamed `<module><noun>`
(`Json`/`$json` → `$jsonval`, `Row`/`$row` → `$dbrow`, `Toon` → `$toonval`,
`Yaml` → `$yamlval`, `Vec` → `$vechandle`, `VecStore` → `$vecstorehandle`,
`Duration` → `$timeduration`) -- carries `fix` "did you mean '$dberr'?"
when the renamed type is in scope (not for `$row`, which may mean `std.ml`'s
own `row`); `tkc --migrate` rewrites them.

A match-arm label that names no type and no variant is E3011 too (127.292):
`mt s.toint(t) {$i64:v v;StrErr:e 0}`. A label names something when it is
`$ok`/`$err` (or the legacy `Ok`/`Err`), `$some`/`$none`, a primitive type,
a type in scope, or a variant of a sum declared in the program or in an
imported interface. A string-tag match (`mt s {$aa:w ..;$bb:w ..}` over a
`str`) is exempt: its labels are strings. Before 127.292 nothing checked the label: beside a
recognised one it lowered by position (and in the other order gave a wrong
value), and with none recognised (`{Handle:h ..;ProcessErr:e ..}`) the build
died with E9005 after `--check` had passed. An old spelling of a renamed
stdlib type (`ProcessErr:e`) carries the same `fix` as above --
"did you mean '$processerr'?" -- when its module is imported, and
`tkc --migrate` rewrites it; any other label gets no `fix`.

A bare `lp` init assigns a binding that must already be in force, so
`lp(i=0;i<3;i=i+1)` with no `i` declared is E3011 at the init, reported once
(127.289); `lp(let i=0;..)` declares the loop variable. That E3011 carries no
closest name either: the likely repair is `lp(let i=`, which declares the
name.

A similar name in scope is never the `fix` (127.642): it is a guess, and the
author may equally have left out a binding, a parameter or an import. When one
name is close -- both names of four characters or more, edit distance 1 or 2,
and no other name as close -- the message says so: `identifier 'countr' is not
declared; the closest declared name is 'counter'`.

A `\(..)` segment of a string that does not parse is reported as a parse error
(E2002, E2003, E2004, ...) at its place inside the string, before names are
resolved (127.690), so E3011 is reported only in a segment that parses.

**Fix:** Declare the identifier before using it, or check for typos.

---

### E3012

**Identifier already declared in this scope**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | name_resolution |

A second declaration of the same name in the same scope, for a kind that may
not be redeclared: `f=` functions, `t=` types, `i=` imports, consts and
parameters.

Import aliases (`i=json:std.json;`) and the sub-namespaces an imported module
registers (`row` with `std.db`) live in the same module scope as types,
functions and constants, so `t=$json{..}` beside `i=json:std.json;` is E3012.
The message then names the alias and its module ("type 'json' clashes with
the import alias 'json' (i=json:std.json)") or says the name is a
sub-namespace; there is no `fix`, because renaming either side can be the
intended repair (127.285).

A type may not take the name of a built-in type (`str`, `bool`, `byte`, `void`,
`i64`, `u8`, `f64`, ...): `t=$u8{..}` is E3012 (story 127.760). `$u8` spells the
built-in type, so the record could never be used as declared.

`let` and `let mut` are **excluded**: story 75.1.7 chose "allow same-scope
and cross-scope shadowing", and §11.8.1 of the spec publishes
`let x = 1; let x = x + 1;` as a valid program that yields 2. A re-binding
`let` never triggers E3012; a cross-scope one raises the W3013 warning.
<!-- skip-check -->
```text
m=test;
t=box{n: i64};
t=box{m: i64};
```

Triggers E3012 on the second `t=box`.

**Fix:** Use a different name for the second declaration, or remove the duplicate.

---

### E3014

**Type name declared by more than one import**

| Field    | Value           |
|----------|-----------------|
| Severity | error           |
| Stage    | name_resolution |

A type is identified by its module and its name, so two imported modules may
each declare `$res`. A bare `$res` in a module that does not declare one
itself then has no one meaning (story 127.714). A module's own `$res` takes
precedence over its imports' and draws nothing.
<!-- skip-check -->
```text
m=test;
i=p:shop.item;
i=q:shop.order;
f=total(r:$res):i64{<r.code};
```

**Fix:** Name the module: `f=total(r:p.$res):i64{<r.code};`.

---

### E3020

**`!` applied to non-error-union value**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | name_resolution (emitted by the type checker) |

The propagation operator `!` can only be applied to a value whose type is an error union (`T!Err`), and only inside a function whose return type is also an error union.

**Fix:** Ensure the expression has an error union type and the enclosing function returns an error union.

---

## Type Checker Errors (E4xxx)

### E4010

**Non-exhaustive match**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

A `match` expression over a `bool` scrutinee must cover both `true` and `false`.
<!-- skip-check -->
```text
m=test;
f=bad(): i64 { < mt true {$true:v 1} };
```

Triggers E4010 (non-exhaustive match: missing arm for `false`).

A match on a fallible result whose arms name only error variants has no arm for
success and is E4010, used or not (story 127.721):
`mt load(p) {$notfound:m ..;$io:m ..}`.

A result match whose value is used must have both an `$ok` arm and an
error arm (`$err`, or the variants of the error sum); without one, that side
would yield the zero value of the result type.  A result match standing as a
statement may have just one: `mt g() {$err:e io.println("failed")};` runs only
on failure.
<!-- skip-check -->
```text
let a=mt g() {$ok:v v};
```

Triggers E4010 (non-exhaustive match: missing arm for `$err`), with no `fix`.

The last statement of a branch of an expression-`if` is that `if`'s value, so
a match there is used too (story 127.252): `let a=if(c){ mt g() {$ok:v v} }el{ 5 };`
is E4010. An `if` standing as a statement discards its branches' values.

A match on a value of a sum type must have an arm for every variant -- a sum
declared here, in another module, or in a std interface (story 127.581). That
includes the error sum of a fallible call matched in its `$err` arm, which is
where a std error sum gaining a variant used to misroute an old match to its
last arm. The grammar has no wildcard arm: list each variant, or handle the
error side with an `$err:e` arm that does not match on `e`. A value of a std
sum is judged wherever it flows (story 127.585): a `mut.` copy, a record
field, an array element, or a user function's `$fileerr` result.
<!-- skip-check -->
```text
mt file.read(p) {$ok:v v;$err:e mt e {$notfound:m "none"}}
```

Triggers E4010 (non-exhaustive match: missing variant(s) 'permission', 'io', ...), with no `fix`.

**Fix:** Add the missing match arm(s) to cover all cases.

---

### E4011

**Match arms have inconsistent types**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

All arms of a `match` expression must evaluate to the same type. The same
holds for the two branches of an expression-`if` whose value is used
(`let v=if(c){ n }el{ "s" }`): the message then reads
`if branches have inconsistent types: '<T1>' vs '<T2>'`.

The binding of an `$err:e` arm has the matched call's error type (story
127.702), so `let q=mt f() {$ok:v v;$err:e e}` is E4011 when the ok value is
of another type. Yield a value of the ok type, or leave the function with
`$err:e <e`. An arm that is a call is compared too (story 127.724):
`let s=mt g() {$ok:v v;$err:e failed(e)}` with `failed` returning a `bool` and
`v` a `str` is E4011, and so are `m.getor(k;1)` and `s.toint(x)!$e`; write
`$err:e <failed(e)` to leave with it. The arms of a
match standing as a statement are not compared.

**Fix:** Ensure all arms (or both `if` branches) yield the same type, using explicit casts if needed.

---

### E4025

**Struct has no field with that name**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

A field access expression (`expr.field`) references a field name that does not exist in the struct type.

**Fix:** Check the struct type declaration for the correct field name.

---

### E4031

**Type mismatch**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

The workhorse type error. Emitted for mismatched operands in binary expressions, mismatched function arguments, mismatched binding annotations, mismatched assignment sides, and mismatched return values.

A call of a value that is not a function value is E4031 with no `fix` (story 127.713): `let x=3;x(2)` and `n(1)(2)`, where `n` returns an i64. `expected` is `a function value`. A call's result that is one may be called where it stands: `mk(2)(5)`. Until 127.713 these answered the argument.

An un-annotated `mut` begun with a number or bool literal takes a later value of its own kind, or a record, array or map, for which `mut.0` is a placeholder (story 127.759). A `str` assigned to it, an `f64` assigned to one begun with `0`, or an integer to one begun with `0.0` or `false`, is E4031: begin with `mut.""`, `mut.0.0` or `mut.0`. Until 127.759 `let r=mut.0;r=xs.get(1);` over strings compiled and `"\(r)"` printed an address.

A `json.parse` result -- the call, or a name an un-annotated `let` bound to one -- passed as the document argument of a `std.json` member that reads a `$jsonval` (`json.str`, `json.getstr`, `json.keys`, `json.has`, ...) is E4031 with no `fix`: `json.parse` returns a str, number, bool or array, never a document; decode object text with `json.decode` or `json.dec` (story 138.9, loke T-17).

The argument of `json.print` or `json.enc` that is, or holds, an opaque std handle -- a `.tki` record with no fields, such as `strbuf` (`str.buf()`), `vechandle` (`vec.new()`), `svgelem` or `securebuf` -- is E4031 with no `fix` (story 127.402). The handle's memory is the runtime's own C struct, so it has no JSON representation. The handle is found directly, as an array element at any depth, or as a field of a plain record at any depth: `j.print(vec.new())`, `j.enc(@(s.buf()))` and `j.enc($h{v:vec.new();n:1})` are all rejected. `expected` is `a value with a JSON representation`, and `got` is the argument's type. Until 127.402, `--check` accepted these and the build stopped with E9002 (internal compiler error), which stays the codegen backstop. A map is not looked into: whether `json.print` prints or rejects a map is story 127.363. To print a handle's contents, print values read from it (`j.print(vec.len(v))`).

`==` or `!=` with an array operand is E4031, whatever the other operand is (story 138.20, loke T-60; owner decision 2026-11-15): `'==' does not compare arrays ('@(i64)' == '@(?)'): toke has no array equality; test emptiness with .len or compare the elements`. `expected` is `a scalar or str operand`. `got` is the array the comparison is about: when exactly one operand is the literal `@()` and the other is an array, the other operand (`@()==x` with `x:@i64` gives `@(i64)`, not the literal's `@(?)`); otherwise the left operand if it is an array, else the right. An array compares with nothing, so the refusal does not wait on the other operand: one whose type an earlier error left `unknown` still draws it, with no fix. Through 3.2.0 this compiled and answered wrongly: against the literal `@()` it compared the array's address with a fresh allocation, so `a==@()` was false for every empty `a`, and between two named arrays it compared the elements' bytes as a C string, so `@(256)==@(512)` was true. The `fix` is present only when one operand is the literal `@()` and the other is an identifier of array type, in either order; it is the comparison rewritten: `x==@()` and `@()==x` give `"x.len==0"`, and `x!=@()` gives `"x.len!=0"`. Two named arrays, a process handle, a str, a map, `@()` against `@()`, and an array operand that is not an identifier (a field, a call, an index) get no `fix`: compare `.len` or the elements yourself. The same rule refuses `==`/`!=` on two struct or sum values, with no `fix` (story 138.9, loke T-14).

A `mt` whose arms name variants (`$notfound:v ..`), with no `$ok`/`$err` arm, over a subject the checker knows is a plain scalar -- a parameter or immutable `let` of an integer or float type, a numeric literal, or a call returning one -- is E4031 at the first such label, with no `fix` (story 138.37, loke T-66): `type mismatch: expected a sum type, got 'i64' -- '$notfound' names a variant, and type 'i64' has no variants, so no arm can be selected`. `expected` is `a sum type` and `got` is the scalar type. A label naming a primitive (`$i64:v`), `some`/`none` or a declared type is not judged, nor is a `mut` binding. Through 3.2.0 it passed `--check` and the build stopped with E9005 (or invalid IR for a narrow integer); a one-arm form over an i64 built.

The function value handed to a receiver combinator is judged against the receiver's element type `T` (story 127.552), with no `fix`: `.map(f)` takes `(T)`, `.filter(p)` takes `(T)` and returns `bool` or an integer, `.reduce(init;f)` / `.fold(init;f)` take `(A;T):A` with `init` an `A`, and `.sort(c)` takes `(T;T)` and returns exactly `i64`, a three-way comparator (negative: `a` first, `0`: equal, positive: `b` first; the runtime orders by its sign). Since story 127.557 (owner decision 2026-11-28) a `bool`, `f64` or other non-`i64` comparator return is E4031: a bool answers only two ways and is not an order (`@(5;3;9;...).sort(&gt)` over 23 elements checked clean and mis-sorted), and the others are equivalents of the one canonical form (spec v0.4 §L). `type mismatch: the function value passed to '.sort' on a '@(i64)' must be '(i64;i64):i64', but it returns a 'bool', and '.sort' orders by the sign of a three-way 'i64' comparator (negative: a first, 0: equal, positive: b first); a bool answers only two ways`, `expected` `(i64;i64):i64`, `got` `(i64;i64):bool`. `type mismatch: the function value passed to '.map' on a '@(i64)' must be '(i64):R', but its parameter 1 is a 'f64', and '.map' passes it an element of a '@(i64)'`. `expected` is the signature the combinator calls (`(i64):R`, `(i64):bool`, `(f64;i64):f64`, `(i64;i64):i64`; `A` when the accumulator is not known) and `got` the value's signature; for a seed that is not an `A` the diagnostic is on `init`, `expected` is `A` and `got` the seed's type (`fs.reduce(1;&add)` with `add:(f64;f64):f64`: an `i64` literal is not an `f64`, as in a direct call). A parameter count, a parameter that does not take an element (`types_compat`, the rule a direct call's argument uses), and a return the combinator cannot use are all reported. Only a receiver whose element type is established and a value whose signature is known (`&f`, a closure literal, a `let g=&f` or a function-typed parameter) are judged; a parameter or return the checker leaves unknown (a closure with no declared return) is not. Through 127.551 `fs.map(&add)` and `@(1;2).map(&dbl)` passed `--check` (E4026 checks only the combinator's own argument count) and at run time the 127.548 adapter read an argument slot nobody passed or reinterpreted an `i64` element as a double.

`+` (and `-`, `*`, `/`) over two non-numeric operands of different types names each side (story 127.474): `'+' requires numeric operands: the left side is 'str!$sliceerr' and the right side is 'str'`. It said "both sides are" the left operand's type, so a repair of one side met an E4031 it had not been told of. Operands of one type keep "both sides are".

The diagnostic may include a fix suggestion such as `"cast RHS to i64 using 'as'"`.

**Composite types print structurally** (127.54). `expected` and `got` render an
array as `@(elem)`, a map as `@(key:value)` and a function as `func->ret`, so
two types the checker treats as different always read as different. They used
to print as the bare kind, which produced diagnostics like
`type mismatch: expected 'array', got 'array'` — a mismatch reported between a
type and itself, which an automated repair loop cannot act on. An element type
the compiler has not established prints as `?`, as in `@(?)`.

**`str + str` is not reported as a mismatch between `str` and `str`** (127.140).
`+` is numeric-only in toke (ADR-0004), so the mismatch is between what the
operator requires and what both operands are: `expected` is `a numeric type`
and `got` is `str`. Its `fix` names the four canonical string-building
patterns, and the argument order in each has been executed rather than read —
`str.join` takes the **separator as its receiver**, so the call is
`s.join(sep;arr)`. Until 127.140 this field recommended `s.join(arr;sep)`,
which passes `--check`, builds, and exits 139.

**Fix:** Ensure both sides of the operation have matching types. Use `as` for explicit casts.

---

### E4040

**Map key type mismatch**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

Reserved. Planned for map key type checking beyond literal consistency.

---

### E4041

**Map value type mismatch**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

Reserved. Planned for map value type checking beyond literal consistency.

---

### E4042

**Method on non-collection type**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

Reserved. Planned for calling collection methods (e.g., `.push`, `.get`) on non-collection types.

---

### E4043

**Inconsistent types in map literal**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

All entries in a map literal must have the same key type and the same value type. The first entry establishes the expected types.
<!-- skip-check -->
```text
m=test;
f=bad(): i64 { < @(1:10; 2:"x") };
```

Triggers E4043.

**Fix:** Ensure all map keys have the same type and all map values have the same type.

---

### E4060

**FFI type mismatch**

| Field    | Value      |
|----------|------------|
| Severity | error      |
| Stage    | type_check |

A body-less extern (`f=malloc(n:i64):i64;`) names a C function that the
compiler itself declares and calls -- `malloc` (array literals, closure
environments), and `fprintf` and `exit` (the `--max-iters` loop guard) --
with a different signature.  A symbol has one declaration, so the compiler's
own calls and the extern cannot both be right.  Emitted during code
generation (story 127.219), so `--check` does not report it.  An extern that
repeats the compiler's own declaration exactly is accepted.  No `fix`:
changing the signature or binding a different symbol is the author's choice.
Conformance: `test/conform/C211_extern_own_c_symbol.sh`.

---

### E4026

**Wrong argument count in function call**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Emitted when a call passes too few or too many arguments.

Since 136.1 this also covers a call through an import alias, `alias.member(...)`. Such a call is judged against the *implementation* where the compiler knows the glue symbol — that is what decides whether the call corrupts — and against the `.tki` interface otherwise. The message names the function and, for the interface case, the declared signature, because a bare count does not say which side is wrong: an interface and its implementation can be the two things that disagree.

Since 127.1 it also covers a member call on a VALUE receiver, `recv.member(args)`. The receiver counts as the method's first argument, and the arity is read from the compiler's record of the native side — but only when every glue symbol that member may lower to agrees on it, since the symbol chosen depends on the receiver's kind (`contains` is a hash lookup on a map, a linear scan on an array and a substring search on a string). Where they disagree the compiler has no established arity and says nothing. Before this, surplus arguments were **discarded in silence** on the method path: `a.concat("A";"B")` on `a="xx"` compiled clean and returned `"xxA"`, and `a.len(1;2;3)` returned the length.

**Fix:** none (story 138.51). Which side is wrong -- the call, or an interface that disagrees with its implementation -- cannot be decided at the call site, and whether an argument is missing or surplus cannot either, so no one edit is right in every case (AGENTS.md §6). The message of an alias or module call ends with the advice that used to be the `fix`: "match the call to the declaration, or reconcile the interface with the implementation if they disagree". For a receiver method the message says the receiver counts as the first argument.

### E4027

**Module has no exported member with that name**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Emitted for `alias.member(...)` when neither the imported module's `.tki` interface nor the runtime declares `member`. Before 136.1 such a call was lowered to a symbol name anyway and surfaced as an E9003 link failure naming a mangled symbol, with no file and no line.

The check is deliberately narrow. A `std.*` member that the hand-written interface omits but the runtime does provide (`str.equals`, `test.eq`, `json.getobj`, …) is accepted: the call works and the interface is the incomplete side. A member of a module whose `.tki` is machine-generated is enforced in full, because `--emit-interface` writes one record per top-level `f=` and that export list is complete by construction.

E4036 is the receiver-call form of the same question: `recv.member(...)` where `recv` is a value rather than an import alias.

**An alias that collides with a type the module exports is still checked**
(136.63). The check skips a call whose base names a module-scope function,
const or binding, because then the identifier is not the module. A *type* of
that name is not a skip reason: toke has no value of a type's name (see
E4033), so `alias.member(...)` in call position must be the import. Treating a
type as a shadow silently disabled this whole check for any module exporting a
type named like its own alias — the most natural alias a user would pick.
`i=canvas:std.canvas;` plus `canvas.nosuchmemberatall(c)` passed `--check` and
died at the linker, while the identical program aliased `cv` was diagnosed
correctly.

**The `fix` names a candidate when there is one** (127.122). When the misspelled
member is within edit distance 2 of a real export of that same alias, and
exactly one export is that close, the fix reads `did you mean 'str.concat'?`
instead of the generic text. All four guards matter and are deliberate: the
candidate is always a recorded export rather than a name invented from the
spelling; a tie between two equally close exports means the compiler does not
know which was meant and keeps the generic text; and names shorter than four
characters are not scored at all. AGENTS.md §3.1 forbids a `fix` that is a
guess.

**Fix:** Check the module's interface for the correct member name.

### E4032

**Cannot interpolate a composite value into a string**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check (also emitted by codegen) |

Emitted when a `\(expr)` interpolates an array, struct, or map. Convert it to a string first (e.g. its fields/elements). Fires at code generation.

### E4033

**A type name used where a value is required**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Emitted when a declared type's name stands in a value position. Four spellings
reach it, from three stages:

- **`$Type.member`** (typecheck, 127.90) — member access on a type rather than
  an instance. There is no value to take a field of, so the expression has no
  meaning. Before 127.90 it type-checked and lowered to a field load off a null
  base, producing a plausible-looking `0`.
- **a bare `Type` in any value position** (name resolution, 137.4) — a call
  argument, the right-hand side of a `let`, an operand, a condition, a
  return value, or a field-access base. toke keeps type names and value names
  in one namespace, and `resolve_ident` used to accept whatever the scope
  lookup returned without inspecting its kind, so these resolved clean,
  type-checked clean, and failed at clang as `use of undefined value '%Type'`
  — naming an LLVM temporary rather than the program. In the 137 migration
  this hid a genuinely missing parameter and three functions referencing a
  binding declared nowhere.
- **`keyword.member(...)` on a PRIMITIVE type keyword** (typecheck, 127.135) —
  `str`, `i64`, `u64`, `f64`, `bool` and `void`, when no module is imported
  under that alias and no binding of that name is in scope. The bullet above
  keys on a user `DECL_TYPE`; the primitives are seeded as `DECL_PREDEFINED`
  and so were exempt from it. The commonest way in is a forgotten import:
  `str.concat("a";"b")` without `i=str:std.str;` passed `--check` **and**
  `--lint` in silence and then failed at clang as `use of undefined value
  '%str'`, naming a temporary `.ll` file the author never saw. For `str` the
  `fix` names the import, because that repair is deterministic. For the
  others no module of that name exists, so the field is absent (§3.1).

  Note the shape of the old hole: whether a diagnostic appeared depended on
  whether the member was **real**. `str.nosuchmember(...)` already produced a
  clean `E9004` naming the missing import, so the one case with no diagnostic
  at all was the correct-looking mistake — calling a real member of a module
  you forgot to import.

- **a type as a key or value of a map literal entry** (typecheck, 127.226) —
  `@($str:1)`, `@("a":$str)`, or a type entry alongside real ones. The one
  legitimate shape is the typed EMPTY map, a single entry with a type as its
  key and, as its value, a type or another typed-empty literal:
  `@($str:$i64)`, `@($str:@($tok))` — the map counterpart of the typed-empty
  array `@($f64)`. Before 127.226 every one of these built a map holding a
  junk entry keyed by `""`, so the empty form answered `.len` 1. No `fix`: the
  checker cannot tell whether an empty map or a real key was meant.

A name that is not also a type is still `E3011` (undefined identifier), and
the legitimate bare-type positions — `as Type` casts, `$Type{…}` struct
literals, `:Type` annotations, sum-type variant constructors and module
aliases — are unaffected.

<!-- skip-check -->
```text
m=test;
t=thing{n:i64};
f=take(v:i64):i64{<v};
f=main():i64{ <take(thing) };
```

Triggers E4033 on `thing`.

**Fix:** Bind an instance of that type and use the binding.

### E4034

**Field access on a layout the compiler cannot establish**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check (emitted by codegen; also by the checker for a str receiver and an opaque std type) |

Emitted when a `.field` access reaches lowering and the base's struct type is not established, and the field name does not resolve to one unambiguous layout — either no struct in scope declares it, or several declare it at different offsets.

Codegen used to answer both cases with a guess that looked like data: `struct_field_index()` returns `0` for "not found", and an unresolved base took the first registered struct declaring a field of that name. That is how a 512-byte secure buffer reported its size as `51` (127.86), a nonexistent field returned the first field (127.89), and a documented field read landed in another struct's slot (136.28).

No `fix` is supplied: the obvious instruction — annotate the binding — is not correct for every shape.

An `mt` reads a layout too, and is refused in the same way when the type belongs to a module the file does not import (story 139.15): a match on a sum such a module declares, an `$err:e` whose arm uses `e`, and an arm that names a variant of the error type. Until 139.15 `mt mk.rk(3) {$ok:v v;$err:e 7}` over a sum with variants `$ok` and `$err` answered the address of the value, and `$err:e` bound 0. Import the module that declares the type. An `$err:e` whose arm does not use `e` needs no import.

A field read on a value the checker knows is a `str` is the same case: a str has no struct layout, and its only property is `.len` (story 127.430). `--check` reports it as E4034 with the message `a str has no field '<name>': its only property is 'len'`, `got` set to the field name, and no `fix` -- whether the receiver or the name is wrong is not decidable. This covers `let s="hey"; s.nosuch`, a str parameter or str struct field, `ss.get(0).nosuch` and the `$ok` binding of a match over a `[str]` lookup, and a method name written without parentheses (`s.upper`). Until 127.430 the checker passed these and the build stopped with E4034, or -- when some struct in scope declared a field of that name -- built a program that read a struct slot out of the string's bytes and crashed. Method calls (`s.split(",")`, `s.len()`) are not field reads and are unaffected.

A field read on a value of an opaque std type -- one its module's `.tki` marks `"opaque": true`: `$csvreader`, `$csvwriter`, `$dataframe`, `$jsonstream`, `$router`, `$handler`, `$middleware`, `$modelhandle` -- is the same case (story 138.65). Such a value is a C object or a runtime registry token, and the fields its interface declares are no layout toke can read. `--check` reports E4034 with the message `'$<type>' is an opaque std type: field '<name>' is not readable from toke; use the module's functions`, `got` set to `$<type>.<name>`, and no `fix` -- which module function was meant is not decidable. Until 138.65 the read compiled to a load at the field's slot: `w.sep` on `csv.writer(44)` printed 0, `d.ncols` printed the frame's column array address, and `r.pos` on a `$csvreader` died with SIGSEGV. A std record whose fields are its C layout (`$dashboard`, `$htmldoc`, `$llmstream`, `$canvasop`, `$dtreemodel`) is not marked opaque and reads as before; a record literal of an opaque type still builds; and a type the module declares itself under the same name is its own.

### E4035

**Map has no property with that name**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check (also emitted by codegen) |

Emitted for `m.name` on a map where `name` is not one of the two map
properties, `len` and `keys`. A map has no fields, so there is no layout to
resolve `name` against.

Before 127.106 the checker returned "unknown" for such an access and said
nothing, after which lowering took the struct-field path with no layout
established, `struct_field_index()` returned its `0` fallback, and the program
loaded word 0 of the map's runtime block and printed it. `m.values` — the
spelling that was reported — came out as a pointer rendered as a decimal at
exit 0 with no diagnostic; `m.size`, `m.count`, `m.entries`, `m.items` and any
misspelling were the same undefined read. The value that a given build
happened to print was not stable, which is why the earlier record of this
defect as a loud runtime trap and the later record of it as silent wrong output
are two observations of one bug rather than a regression between them.

The checker reports it, so `tkc --check` sees it. Lowering reports it too, for
a map whose type the checker cannot recover — `let m2 = m.set(k;v)` is typed by
the backend's map tag and by nothing in the checker.

No `fix` is supplied. There is no deterministic repair: `values` has no method
form and no runtime support, so "add the parentheses" would be wrong — the
lesson of 131.78 — and a did-you-mean for an arbitrary misspelling is a guess.
The two property names that do exist are reported in `expected`.

Note that `m.values()`, the CALL form, is E4036 rather than this diagnostic:
it is a member call, and the receiver dispatch is what refuses it.

### E4036

**Receiver has no method with that name**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Emitted for `recv.member(args)` where `recv` is a value rather than an import
alias and `member` is not a member the receiver dispatch lowers.

Until 127.115 this was checked by nothing at all. The type checker reads a
call's callee name from the callee node's own token; for a field-access callee
that token is the `.`, so the module-scope lookup failed, the call fell into
the unresolved branch, and both checks that live there are gated on the base
resolving to an imported module — which it cannot, because the base is a
value. Code generation then emitted a call to a **bare, unmangled** symbol
named after the member. A toke function is mangled `<module>_<name>`, so that
symbol never existed:

```
f=pair(a:str;b:str):str{ ... };
let y = x.pair("A");        (* correct arity *)
```

passed `tkc --check` at exit 0 and then failed at `ld` with `Undefined
symbols: "_pair"`. So did `x.pair()` and `x.pair("A";"B")` — the arity was
never the point, because the receiver path does not resolve user functions at
all. toke has no uniform-function-call syntax: `x.pair(a)` is not `pair(x;a)`.
The same fallback swallowed `a.nosuch()` on an array, `s.nosuch()` on a
string, `m.values()` on a map, `p.nosuch()` on a user-declared struct, and any
member call on a receiver the checker could not type.

The set of members the receiver dispatch lowers is a table in the code
generator, and it is the gate the emitter itself dispatches on, so the checker
and the emitter cannot disagree about which member names exist.

The `fix` is **conditional** (127.153). In general there is no deterministic
repair: the member may be a misspelling, a method that exists on no receiver
type, or a function the author meant to call directly, and a did-you-mean for
an arbitrary name is a guess (the 127.106 / 131.78 lesson). In those cases the
field is absent, and when a function of that name is declared in the module
the message says so — a statement of fact, not an instruction.

One case is not a guess: a module function of that name whose **declared arity
equals the receiver plus the supplied arguments**. The direct call is then
guaranteed well-formed, the receiver is a genuine candidate first argument,
and toke admits no other transformation — so the field is filled, and it
states the two numbers that justify it so a consumer can check the reasoning
rather than trust it. Where the arities disagree the rewrite would not
compile, and the field stays absent.

Note what is still refused: filling this field *unconditionally* with
`pair(x;"A")`. The compiler knows such a function exists; it does not know it
was meant. toke has no uniform-function-call syntax, so `x.pair(a)` and
`pair(x;a)` share a name and nothing else.

Related: E4027 is the module-member form of the same question
(`str.nosuchfn(...)`), and E4026 is raised instead when the member does exist
and the call disagrees with its arity.

### E4070

**Assignment to immutable binding**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Emitted when code assigns to a `let` binding that was not declared mutable.
The binding is the one in force at the assignment: a local one, or else the
module-level declaration of that name. A module-level `let g=5;` assigned in
a function (`g=0`) is E4070 with the same `fix` as a local `let`, "change
'let g=' to 'let g=mut.' to make it mutable": `let g=mut.<v>` is a valid
module-level binding for every initialiser `let g=` takes, and `tkc
--migrate` makes the same rewrite (story 127.465). Until 127.465 that
assignment checked clean and overwrote the immutable binding.

Also emitted, with no `fix`, for an assignment to an import alias (`i=io:std.io;`
then `io=0` in a body; `got` is "import alias"; story 127.465): an alias names
a module and has no mutable spelling. Until 127.465 it checked clean and then
failed in codegen with E9003, reported at the function.

Also emitted, with no `fix`, for an assignment to a module constant (`lim=5:i64;` then `lim=6` in a body; story 127.310): a constant is not mutable (semantics §4.2) and has no `mut` spelling to rewrite it to.

Also emitted, with no `fix`, for a bare `lp` init (`lp(i=0;i<n;i=i+1)`, no `let`) when the binding of `i` in force is not mutable: an immutable `let` (local or module-level), a parameter, an `mt` arm binding, a module constant or an import alias (story 127.289; `got` is "immutable binding", "constant" or "import alias"). The bare init assigns that binding, as `i=0` does (toke-spec-v0.4 §K). Two repairs are plausible and run differently -- `let i=mut.` makes the loop assign `i`, `lp(let i=0;..)` gives the loop a fresh variable and leaves `i` as it was -- so neither is the `fix`. The step `i=i+1` assigns the same binding and draws its own E4070, and when the step names the init's binding that E4070 has no `fix` either. An assignment in the loop's body that assigns the same binding has no `fix` either (story 127.468): in `let i=7; lp(i=0;i<5;i=i+1){ i=i+2 }` the repairs `let i=mut.7` (exits 6) and `lp(let i=0;..` (exits 7) still differ. An assignment anywhere else, or to an inner binding of the same name, keeps the usual `fix` when the binding is a `let`.

The `let` `fix` is worded from the declaration's own spelling (story 127.468): the source from `let` through the first `=`, so `let g:i64=5` gets "change 'let g:i64=' to 'let g:i64=mut.' to make it mutable" (the rewrite `--migrate` makes; the old fixed text `let g=` did not occur there). It is absent when that spelling occurs more than once in the file, and for a module-level name declared more than once, because the edit would not say which declaration it means.

### E4071

**Function body ends in a value expression with no `<`**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`<` is toke's return operator. A function body that ends in a *value*
expression without one computes the value, discards it, and returns `0` —
so this is a hard error, not an implicit tail return.

<!-- skip-check -->
```text
m=test;
f=arith(): i64 { 1+2+3 };
```

Until 127.113 that program compiled clean, `--lint` said nothing, and
`arith()` returned **0** while `<1+2+3` returned **6**. The IR showed the
shape exactly: the exit block loaded the computed value and then threw it
away — `%t16 = load i64, i64* %t0` followed by `ret i64 0 ; implicit return`.
The same held for `if(x>0){7}el{9}`, for a tail `mt`, and for `str`. 56.10.2
diagnosed this in 2026-05 for pointers ("all content items stored as NULL
pointers"), worked around it at the call site with `let r=...; <r`, and
logged the codegen bug; this is the diagnostic that should have been written
then.

The repair is to say what the function returns:

<!-- skip-check -->
```text
m=test;
f=arith(): i64 { <1+2+3 };
f=tailif(x: i64): i64 { if(x>0){<7}el{<9} };
```

**Scope.** The check fires only on a discarded *value*, where the silent `0`
is a wrong answer:

* the function's return type is neither `void` nor unresolved, **and**
* the last statement of the body is an expression statement, a complete
  `if`/`el`, or a `mt`, **and**
* that statement evaluates to a value — either a type the checker resolved,
  or an expression whose only possible effect is to compute one, **or** it
  is a `!` propagation whose type the checker could not resolve (127.127:
  `(file.listall("")!$storeerr)` ends the body with nothing returned on the
  success path, so the caller receives the null filler — measured rc=139).
  A propagation the checker proves `void` is a missing return, not this
  diagnostic.

A tail call returning `void` (`io.println(..)`) discards nothing and is not
this diagnostic. Neither is a non-void function that simply never returns at
all; that is a separate defect.

**`fix` field.** Populated only where prefixing `<` is the sole reading the
source can have: arithmetic, a literal, a binding, a field or index read, a
cast, or a composite literal. It is deliberately **absent** for

* a **call** — the result may be discarded on purpose, and `<` would change
  behaviour rather than restore it;
* a **`!` propagation** — it reads as error handling, not a return value;
* an **`if`/`mt`** — the repair is a `<` inside each arm, not one in front of
  the construct, and the two are not interchangeable.

Per `AGENTS.md` §3.1 an incorrect `fix` breaks the automated repair loop, and
131.78 is the standing example of an "obvious" suggested fix that was wrong.

### E4072

**Ambiguous variant constructor**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`<$v(x)` returns a variant constructed by the call form, and `$v` is declared
by two or more sum types of which none is the enclosing function's error
type. The compiler resolves the call form to the function's error type if
that declares the variant, else to the one sum type that does; with several
candidates and no error-type match there is nothing to choose by, and the
payload was returned untagged (story 127.59: measured rc=139 when the caller
matched on it).

<!-- skip-check -->
```text
m=test;
t=$a{$v:i64;$w:i64};
t=$b{$v:str};
f=k(x: i64): $a { <$v(x) };
```

Write the qualified literal instead — `<$a{$v:x}`. There is no `fix` field:
which sum type was meant is not decidable from the source.

The single-owner case — `$v` declared by exactly one sum type that is neither
the function's return type nor its error type — is a type mismatch and is
reported as **E4031**, the code the literal form `<$other{$v:x}` already drew.

### E4073

**Nested interpolation the interpolation lowering cannot delimit**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

A `\(..)` interpolation whose expression contains another interpolated
string. The lexer accepts it, but the lowering finds the end of each `\(..)`
by counting parens while stepping over escape pairs, so the `(` of the inner
`\(` is not counted and its `)` is: it would compile a slice that stops
short. Until 127.47 this passed `--check` and failed the build with
`E2002`/`E2004` reported at an offset inside the compiler's own wrapper
buffer rather than the real line.

<!-- skip-check -->
```text
m=test;
f=tag(s: $str): $str { <"<\(s)>" };
f=show(n: i64): $str { <"\(tag("\(n)"))" };
```

Bind the inner string first — `let t="\(n)"; <"\(tag(t))"`. There is no
`fix` field: lifting the inner string ahead of the statement can reorder the
side effects of the other interpolations in the same literal.

### E4074

**A comparison stands as a statement: its result is discarded**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

A comparison (`==`, `!=`, `<`, `>`, `<=`, `>=`) written as a statement
computes a `bool` and throws it away, so the statement does nothing. The
usual cause is `==` written for the assignment `=`: until 137.14 / 138.10
`x.a==9;` compiled as a silent no-op. `<` is also toke's return operator, so
a missing `;` can turn `g()` and `<$ok(1)` into one comparison. The last
statement of a block is not judged (it may be the block's value; a function
body's tail is E4071's). There is no `fix`: `=` is the likely repair for
`==`, and not for the other operators.

<!-- skip-check -->
```text
m=test;
t=$r{a:i64};
f=main(): i64 { let x=mut.$r{a:1}; x.a==9; <x.a };
```

### E4075

**Regex pattern literal is not in the supported regex language**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check (emitted by the regex_check pass that follows it) |

A string-literal pattern passed to `str.containsre`, `str.countre`,
`str.findall`, `str.matches` or `str.replacere` uses syntax outside toke's
regex language — a lazy quantifier (`*?`), a backreference (`\1`),
lookaround or an inline flag other than a leading `(?i)`, an unknown escape,
an unbalanced `(`, `)` or `[`, a `{` that does not start a bound, an empty
alternative, or repeats that expand past 2000 states. The diagnostic points
at the offending byte inside the literal. Until 137.9 these patterns
compiled and then matched nothing at run time, because a POSIX `regcomp`
failure read as "no match". The supported language is in
[str.md](/docs/stdlib/str/#regular-expressions); the same engine checks the
pattern here and runs it in the program, so they cannot disagree. A pattern
held by an immutable `let` bound to a string literal is checked the same way
(121.45) when that `let` is provably the binding the call reads: it is the
name's only binder in the function, and the call follows it in its block. A
pattern that is shadowed, `mut.`-bound, a parameter, or computed at run time
is checked when it is used, and an invalid one traps `RT008`.

<!-- skip-check -->
```text
m=test;
i=str:std.str;
f=main():i64{ <str.countre("<a><b>";"<.*?>") };
```

Rewrite the construct, e.g. `<[^>]*>` for `<.*?>`. There is no `fix` field:
the intended pattern is not knowable from the rejected one.

### E4076

**`!` re-raises an error into an error type that cannot hold it**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`f()!` inside a function declaring `T!$b`, where `f` is a user function
(local, a function value, or `alias.f` from a user module's interface)
declaring a different error type `$a`. The error cannot be carried across:
a `$a` value read as a `$b` gives the wrong variant at the wrong width.
Until 127.225 the compiler re-raised it with no payload, and a nested
`mt e{..}` took its *last* arm with payload 0, a variant nobody raised.
Owner decision 2026-10-01 §2.3 made it a check-time error.

The error passes through `!` into the same type, or into a record whose
fields have the same types in the same order. Any other pair of named sum
or record types is E4076. A `std.*` callee (stories 127.587, 127.631), or a
value bound from one (`let r=toml.load(s); r!$serr`), is judged by the same
rule, whether or not the program imports the module that declares the error
type (`std.llmtool` raises `std.llm`'s `$llmerr`; the message names the module
to import): a std record, a `str` error, or a variant of another sum cannot become
one of a sum's variants, and a sum's variant, a std record of another layout or
a `str` error cannot become a record. Such an error used to be re-raised with no payload: a
match on the sum trapped `RT012`, and a read of the record's field trapped
`RT005`. A `str` or scalar error passes only into the same type: a record
re-raised as a `str` arrived as an empty message. A map lookup's miss
(`m.get(k)!$s`) and a `$none` error carry no error value, so they pass only
into `$none` (story 127.696). `!$none` accepts any error, and a type the checker
cannot resolve is not judged. There is no `fix`, because
the repair is a choice: declare the function with the callee's error type,
or match the error and return a value of this function's own type:
`mt inner(n){$ok:v v;$err:e <$eb{$q:1}}`.

If the checker cannot judge a re-raise (for example, a record field whose
type it cannot resolve) and the two error types still differ in layout,
the program traps `RT010` at the re-raise instead.

<!-- skip-check -->
```text
m=test;
t=$ea{$x:i64;$y:str};
t=$eb{$p:str;$q:i64};
f=inner(n:i64):i64!$ea{if(n>0){<$ea{$y:"boom"}};<n};
f=outer(n:i64):i64!$eb{let v=inner(n)!$eb;<v+1};
```

<!-- skip-check -->
```text
m=test;
i=toml:std.toml;
t=$serr{$bad:str;$worse:i64};
f=viasum(s:str):i64!$serr{let v=toml.load(s)!$serr;<1};
```

An error type of a module this file does not import is E4076 as well (story
127.714): `let v=a.fail(n)!q.$bad;` where `a.fail` raises module `pr`'s
`$bad` and `pr` is not imported. Its fields are not known here, so the
payload cannot be carried. Conformance: C2700.

### E4077

**Struct literal leaves out a declared field**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

A record literal `$name{..}` must give every field the record declares.
toke has no field defaults, and the memory model forbids uninitialised reads
(v0.3 §14.5), but until 127.365 an omitted field compiled and read back
whatever its slot held: for `t=$r{a:i64;b:i64}`, `$r{a:5}` passed `--check`
and `r.b` printed `1`.

The diagnostic is reported at the literal and names every omitted field in
declaration order (`expected` is `every declared field`, `got` lists them).
The fields may be given in any order. A sum-variant literal (`$sh{$sq:2}`,
`$greperr{$nopattern:0}`) names one variant, not fields, and is not judged.
A literal that already names a field the record lacks (E4025, usually a
misspelling of the omitted field) is not reported again here. When the
literal spells a field `$name` (a sum variant) the message adds that the type
is declared as a record: `t=$e{notfound:str;empty:bool}` built as
`$e{$empty:true}` means a sum, `t=$e{$notfound:str;$empty:bool}`. There is no
`fix`: the omitted value is not knowable.

<!-- skip-check -->
```text
m=test;
t=$r{a:i64;b:i64};
f=main():i64{let r=$r{a:5};<r.a};
```

### E4078

**Struct literal gives a field more than once**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

A record literal names the same field twice, as in `$r{a:1;b:2;a:3}`. Until
127.366 this compiled and the last value silently won. It is reported at the
repeated field init (`got` is the field name). There is no `fix`: which of
the two values was meant, or which other field the second was meant for, is
not decidable.

<!-- skip-check -->
```text
m=test;
t=$r{a:i64;b:i64};
f=main():i64{let r=$r{a:1;b:2;a:3};<r.a};
```

### E4079

**`as str` cast of a composite (record / array / map)**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`x as str` where `x` is a record (a declared struct or sum type), an array or
a map. The cast converts a number to its decimal text and passes a `str`
through; it does not render a composite. Until 127.362 it reinterpreted the
composite's handle as a C string: `S{x:3} as str` printed the record's bytes
up to the first zero byte, and read past the allocation when no slot held one.
This is the cast form of E4032 (interpolating a composite). There is no `fix`:
which field, or which rendering, was meant is not decidable. Cast a field
(`r.x as str`), or encode the value (`j.enc(r)` with `i=j:std.json`).

<!-- skip-check -->
```text
m=test;
t=$s{x:i64};
f=main():i64{let r=$s{x:3};let t=r as str;<0};
```

### E4080

**Match on a record value names variants**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

`mt r {$a:n ..;$b:n ..}` where `r` is a record (a declared struct with plain
fields, not a sum type). Arm patterns `$name:binding` select variants of a sum;
a record has fields, not variants, so no arm can be selected. Until 127.367
`--check` accepted this when the arm names matched the record's field names
(the exhaustiveness check found every name), and the build then failed at
each arm. A result match (`$ok`/`$err`) is not affected. There is no `fix`:
whether a sum type was meant, or a field read (`r.a`), is not decidable.

<!-- skip-check -->
```text
m=test;
t=$s{a:i64;b:i64};
f=main():i64{let m=mt $s{a:1;b:2} {$a:n n+10;$b:n n+20};<m};
```

### E4081

**Retired: task.spawn / spawn operand is not a function value taking no parameters**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

Never emitted since 127.572, and its number is never reused. It judged what
`task.spawn(scope;f)` and `sc{ spawn f }` ran; both are withdrawn, and every use
of either is [E2038](#e2038). The operand of a task, `sc E`, must be a call:
[E4085](#e4085).

### E4082

**A task expression `sc E` is not inside an `sc{...}` block of its own function body**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

ADR-0017 D2: a task belongs to the innermost `sc{...}` block around it, and
the block does not end until the task has finished. A task expression with
no enclosing block has nothing to wait for it. A closure's body is a
function of its own, so a task in a closure must sit in an `sc` block inside
that closure; an `sc` block around the closure does not count, because the
closure could run after that block ends. No `fix`: where the block belongs
is a design choice.

<!-- skip-check -->
```text
m=test;
f=w():i64{<1};
f=main():i64{let h=sc w();<0};
```

### E4083

**A task handle escapes the `sc` block that started its task**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

ADR-0017 D4 (semantics.md §7.1.4): a handle `sc():T`, or an array or map
that holds handles, is valid only inside the block that started its task.
The checker reports it on each route out: returned with `<`; passed as an
argument to a call (other than an array or map method such as `append` or
`set` on a collection of handles inside the block); assigned to a binding
declared outside the block; captured by a closure; used as a map key; read
by the call of another task (`sc h()`, or a task whose receiver holds
handles). It also reports the handle type written where a handle can only
outlive its block: a function parameter or return type, a function type, a
record field, a module-level binding or constant, a map key type, and a
pointer type. No `fix`: whether to read the handle first or move the block
is the author's choice.

<!-- skip-check -->
```text
m=test;
f=w():i64{<1};
f=main():i64{sc{let h=sc w();<h};<0};
```

### E4084

**The result of a fallible task is not read on every path through its block**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

ADR-0017 D3, owner resolution 5: the result of a task whose function
returns `T!E` carries an error, so it must be read, `h()`, on every path
from the task to the end of its `sc` block. A path is cut short by `<`, by
`br` out of a loop, and by a `!` that propagates; each of those counts. The
diagnostic is at the task and names the path that misses the read: the end
of the block, a line's `<`, `br` or `!`, an assignment that replaces the
handle before it is read, or a task never bound to a name. A read inside a
loop body counts only for a collection element (`hs.get(i)()`), which the
loop reads in turn; a plain `h()` in a loop body may run zero times. The
idiom is to read every handle first and unwrap after:
`let ra=a();let rb=b();let x=ra!$e;`. No `fix`.

<!-- skip-check -->
```text
m=test;
t=$oops{code:i64};
f=ld():i64!$oops{<1};
f=main():i64{sc{let h=sc ld();};<0};
```

### E4085

**The operand of an `sc` task is not a call**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

ADR-0017 D1: `sc E` starts the call `E` as a task, so `E` must be a call: a
function call `sc f(x)`, a call of a function value `sc g()`, a closure
called in place `sc fn():T{..}()`, or a receiver call `sc m.f(x)`. A
function reference `sc &f`, an uncalled function value `sc g`, a variant
constructor, and any other expression are E4085. No `fix`: `sc f` could
mean `sc f()` or something else; that is not decidable.

<!-- skip-check -->
```text
m=test;
f=w():i64{<1};
f=main():i64{sc{let h=sc &w;};<0};
```

### E4086

**A function with a declared result can reach its end without returning**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | type_check |

A function that declares a result returns one with `<` on every path (story
127.762). A path ends with a `<`, an `if` with an `el` whose branches both end,
an `mt` whose arms all do, `os.exit(..)` or `process.exit(..)`, or a loop on
`true` (or `1==1`) that no `br` leaves. `main` is no exception. A `void` or
`void!$e` function may reach its end. `expected` is the declared result and
`got` is `nothing`. There is no `fix`: what to return is not decidable. A body
that ends in a value with its `<` left out is [E4071](#e4071).

Until 127.762 the function returned 0, and a null for a `str`.

<!-- skip-check -->
```text
m=test;
f=sign(n:i64):str{if(n>0){<"pos"};if(n<0){<"neg"}};
```

**Fix:** End the last path with a return: `<"zero"`.

## Arena Errors (E5xxx)

### E5001

**Value escapes arena scope**

| Field    | Value       |
|----------|-------------|
| Severity | error       |
| Stage    | arena_check |

A value escapes an `{arena ...}` block: inside the block, at any depth, a value of a heap type (`str`, array, map, struct or sum, closure, or an error union whose value is one of these) is assigned to a module-level `mut` binding ([memory model](/docs/spec/memory-model/) §2.4). A scalar assigned to a module-level `mut`, and any store to a binding of the enclosing function, is not E5001. `{arena}` releases nothing today (§1.2), so no escape leaves a dangling reference; the full rule belongs to the `{arena}` ADR (127.525). There is no `fix`: bind the value inside the block, or move the store out of it.
<!-- skip-check -->
```text
m=test;
let g=mut."";
f=keep(n:i64):i64{{arena g="n=\(n)"};<0};
```
### E5002

**Unreachable code after return**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | arena_check |

Emitted for statements that follow a `<` return in the same block.

### E5003

**A task started inside an `{arena}` block belongs to an `sc` block outside it**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | arena_check |

ADR-0017 D5: a task's block waits for it at its end. When the block is
outside an `{arena}` block and the task starts inside it, the task can
still be running when the region ends, and could outlive what it uses. Open
the `sc{...}` block inside the `{arena}` block. Emitted by the type checker's
`sc` pass; the stage is that of the code. No `fix`.

<!-- skip-check -->
```text
m=test;
f=w():i64{<1};
f=main():i64{sc{{arena let h=sc w();}};<0};
```

## Codegen / Internal Errors (E9xxx)

Internal and code-generation-stage diagnostics.

### E9001

**Failed to write interface file**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The compiler could not write the module's `.tki` interface file.

### E9002

**LLVM IR emission failed**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

Code generation could not emit valid LLVM IR (also emitted when a build-time path contains a shell metacharacter).

### E9003

**clang invocation failed**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The clang/linker sub-process returned a non-zero exit status. clang's own
output is printed first, unchanged; the record follows it.

When the failure can be traced to a toke declaration, the message ends
`— while compiling f=<name> at <file>:<line>` (or `closure at <file>:<line>`
for a lifted closure), and the record's `file` and `pos` are that
declaration's. It is traced when clang reports a line of the emitted IR (the
line is looked up in the `define` that contains it), or when the linker
reports an undefined symbol (looked up in the first function whose IR
references it; if the symbol is itself a toke extern, the message also says
where it was declared). The message also carries clang's first error text or
the undefined symbol's name. A failure with no such trace — an unwritable
output path, a missing C library — stays at line 0 (137.13).

When clang itself could not be started, the message says so and names the
remedy instead of reporting exit code 127: tkc runs clang to compile and link
every program. tkc runs the clang found when it was built, by absolute path,
or `TKC_CC` (see E9027), so the message reads `clang could not be started:
'<path>'`; only a tkc built where no clang was found looks clang up on `PATH`,
and then it reads `clang not found on PATH` (121.28).

### E9004

**Unresolved stdlib call — missing import**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A `module.fn()` call refers to a stdlib module that was not imported.

### E9005

**Match on a value whose sum type is not established**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A `mt` of three or more arms was written over a value whose sum type the
compiler could not determine. Two arms lower to the result-match form
(`$ok`/`$err`), which dispatches once on the error flag; three or more arms
need the value's sum type so the tag can be switched on. Annotate the matched
value with its sum type, or match it inside a function that takes it as a
typed parameter.

Before story 137.2 this shape emitted LLVM IR with a duplicated basic-block
label and was rejected by clang with "Terminator found in the middle of a
basic block!" — a backend crash rather than a diagnostic.

### E9010

**Compiler limit exceeded**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A fixed compiler capacity was exceeded (e.g. too many locals, functions, or imports).

E9010 is a user error: `tkc` exits 1 whether the limit is met at `--check`,
before code generation, during code generation or linking, or as caps too
large to allocate. Exit status 2 is kept for internal compiler errors -- a
failure with no E9010 (story 127.264).

The import, function-signature and struct-type caps are met at `--check`, at
the import or declaration that crosses them, with `expected` = the limit and
`got` = the count. Imported signatures and types count: every function of an
imported user module's `.tki`, every record of an imported `std` module, and
the built-in `timeparts` and `none` types. The message lists what was counted.

**Fix:** raise the limit to the count: `--max-imports=N` / `max_imports`,
`--max-funcs=N` / `max_funcs`, `--max-structs=N` / `max_structs` (in
`tkc.toml`). The `fix` field names the exact value (story 138.15). The
defaults are 32 imports, 1024 function signatures and 1024 struct types
(`tkc --show-limits`); the last two were 128 and 64 until story 127.250.

A cap is a count: `0` allows none. Caps so large (or negative) that a
registry sized from them cannot be one compiler allocation are refused at
`--check` too, with the same E9010 as the build, naming the caps; lower them
(story 127.264).

`--emit-tkir` refuses a module with more than 65535 type entries or 65535
data entries (distinct literals) with E9010 and writes no file: the format
stores those counts and type references as u16, so this limit is fixed and
has no flag (story 127.344; `docs/architecture/binary-ir-design.md` §3.11).

The per-function local-variable cap (`--max-locals=N` / `max_locals`, shared
by pointer locals, local types and shadowing aliases) is reported once per
function, closure or globals initialiser that crosses it, at that function,
naming it, with `expected` = the limit and `got` = the count needed. That
count is a lower bound -- a full registry stops recording, which can hide
further demand -- so this E9010 carries no `fix` (story 127.252). `--check`
meets the part of it that is certain: the parameters, `let` bindings and
`lp(let ..)` variables of a function's own body (match-arm subtrees and
closure bodies are left to codegen, which may release or lift them), so a
function the checker passes can still be refused by the build, never the
reverse (127.252 residue).

Source nested too deeply for the compiler's recursive passes is refused
before them, as one E9010 at the offending token or node, no `fix`: more
than 256 open brackets, or a run of more than 256 prefix operators
(`-` `!` `~`) or type prefixes (`@` `*`), or a syntax tree more than 1000
levels high -- a long `a+b+c+...` chain is one level per operator. Before
story 121.28 such input crashed the compiler with no diagnostic.

### E9020

**Failed to write .tkir file**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The compiler could not write the `.tkir` artifact.

### E9021

**Failed to read .tkir file**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The compiler could not read a `.tkir` artifact.

Emitted by `tkc --from-tkir` (story 76.1.6c) for every `.tkir` it cannot
build: a missing or unreadable file, a malformed header or section, a file
written before format 1.2 (it has no AST section; re-emit it with
`--emit-tkir`), and any node, span, reference or count that fails
validation. The message names the problem. There is no `fix` field: the
repair is to re-emit the file from its source. See
`docs/architecture/binary-ir-design.md` §3.8.

`tkc --read-tkir` (story 127.345) emits E9021 for a file it cannot read or
decode (missing, truncated, bad magic or version, malformed section, invalid
opcode or register); it does not require the AST section, which it reports as
absent. See §3.10 of the same document.

### E9022

**Stdlib directory not found**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The compiler could not find its standard library (a directory holding
`tk_runtime.c`). It looks, in order, at `TKC_STDLIB_DIR` from the environment
(which, when set, must be such a directory), the path built into the compiler
if that path is absolute, and the paths beside the `tkc` executable
(`<dir>/src/stdlib`, `<dir>/../src/stdlib`, or the built-in path taken
relative to `<dir>`). Emitted once, before any source is read, instead of the
unrelated undeclared-identifier errors a missing stdlib used to cause.
Set `TKC_STDLIB_DIR` to the `src/stdlib` directory of a toke checkout or
release (127.179).

### E9023

**No main function defined**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A build to an executable was requested for a program that declares no
`f=main()`. Emitted before any IR is written, instead of the linker's
"`_main` not found". Declare `f=main():i64{...};`, or use `--check` to
type-check a library module that has no entry point. The diagnostic carries
no `fix`: the only mechanical fix, an empty `main`, builds a program that does
nothing.

Before 127.208 this condition was reported as E9020, a code whose meaning is
"failed to write .tkir file"; E9020 now means only that.

### E9024

**Stdlib or runtime directory path contains whitespace**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A build to an executable was requested while `TKC_STDLIB_DIR` (as resolved by
the compiler, see E9022) or `TKC_RUNTIME_DIR` names a directory whose path
contains whitespace. The stdlib C sources and vendor include flags reach
clang as whitespace-separated arguments, so such a path would be split into
fragments — and a fragment that looks like a flag (`-v`, `-o`) would reach
clang as one. Emitted before clang is run; `--check` is unaffected. Use a
directory whose path has no whitespace (a symlink to it works: the compiler
resolves `TKC_STDLIB_DIR` to its real path). No `fix`: the right path is not
knowable from the diagnostic (121.28, audit-120 compiler-toolchain COM-02).

### E9026

**`--migrate` declined; source echoed unchanged**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`tkc --migrate` did not rewrite its input. The source is written to stdout
byte for byte, so the redirect `--migrate` is used through keeps the
original, and the compiler exits **4** (`TKC_EXIT_DECLINED`) rather than 1, so a
migration driver can tell "declined, nothing written but the input" from a
failed run (story 127.197; both declines used to print plain stderr and exit
1). The message names the reason:

- the source **already compiles** under the current profile, so there is
  nothing to migrate (127.57); the record has no line;
- its **comments cannot be kept** (127.161). `--migrate` normally keeps every
  comment (spec v0.4 §H); it declines when it cannot place one safely, and
  the message says why: a `(*` that is never closed, a `//` or `#` comment
  whose text holds `(*` or `*)` (it cannot become a `(* *)` comment with the
  same extent), a rewrite that moved code across lines, or a source that
  needed the migrator's second pass. The record's line is the comment
  concerned, or 0 when the cause is the whole file.

`TKC_MIGRATE_FORCE=1` migrates anyway, dropping every comment. No `fix`:
whether to do that is the user's choice.

### E9027

**The C compiler tkc would run is not an executable file**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`tkc` assembles and links a program with the clang that `make` found when
`tkc` was built, baked in as an absolute path -- never a `clang` looked up on
`$PATH` at run time. The `TKC_CC` environment variable overrides it (a path;
a relative one is taken from the current directory). When a build to an
executable or `--emit-asm` is requested and `TKC_CC` (or, with it unset, the
baked path) does not name an executable regular file, `tkc` stops with this
error before clang would run, naming the value, and exits 3 (`TKC_EXIT_USAGE`). `--check` runs no
clang and is unaffected. Set `TKC_CC` to a clang executable, unset it, or
rebuild `tkc`. No `fix`: the right path is not knowable from the diagnostic
(121.28, audit-120 compiler-toolchain COM-04).

### E9036

**A construct the language specifies is not yet implemented by this compiler**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The program uses a construct that the specification defines but that this
compiler cannot compile in the form it was given. The program is not wrong;
the compiler is behind the specification.

Today it is emitted for one case of the ADR-0017 task expression `sc E`: the
result type of the call `E` is not known to the checker. The read `h()` is
compiled from that type, so compiling it anyway would read the result as
something it is not. It happens for a call of a stdlib function whose
interface (`stdlib/*.tki`) states no result type. `got` is the handle type as
far as it is known (`sc():?`). Put the call in a function of the module that
declares its return type, and start that function as the task (127.571). `--check`
reports it as a build does.

Until 127.571 lowered the `sc` forms, every task expression and handle type
stopped a build with this code. No `fix`: the type to declare is not known.
The code was added at the end of the E9xxx series (127.569) rather than
borrowing a type-checker code, because a type-checker code would report a
valid program as ill-typed.

### E9037

**`--fmt` / `--pretty` / `--expand` declined; source echoed unchanged**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`tkc --fmt` changes a program's layout, never its tokens, so `tkc --min` of
the formatted text equals `tkc --min` of the source (story 131.157). It
checks this on every run: when the formatted text would lex to other tokens
than the source -- that is, be a different program -- it writes the source
to stdout byte for byte, emits this record at the first token that would
differ, and exits **4** (`TKC_EXIT_DECLINED`), as `--migrate` declines with
E9026. The playground's `tkc_format_source` returns the same record and no
text. A decline on default-syntax source is a formatter defect; please report
it with the source. Under `--legacy` --fmt declines on every program that
uses legacy spellings: the formatter writes the default syntax, and that
conversion is `--migrate`'s job. No `fix`: there is nothing to repair in the
program. `--pretty` makes the same promise and declines the same way (story
131.160), and so does `--expand`, whose notes are `(* *)` comments and so not
tokens (story 131.164).

### E9038

**`--fmt` / `--pretty` declined; a line comment cannot be kept**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The formatter keeps every comment. It writes a `#` or `//` line comment, which
the lexer accepts with [W1020](#w1020), as `(* text *)`, the rewrite W1020
offers as its `fix` (story 131.161). When the comment's text holds `(*` or
`*)`, that rewrite would nest or end early, so `tkc --fmt`, `--pretty` and
`--expand` write the source to stdout byte for byte, emit this record at the
first such comment, and exit **4** (`TKC_EXIT_DECLINED`) rather than lose the
text. The playground's `tkc_format_source` returns the same record and no
text. No `fix`: reword the comment, or write it as `(* *)` by hand.

### E9039

**`--compress` refused: the input is not JSON records**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`tkc --compress` accepts one JSON array of flat objects that all have the same keys in
the same order, and nothing else (story 131.168); the exact rule is in
[Compressing JSON records](/docs/reference/cli/#compressing-json-records). The record is at
the first byte that breaks the rule, and the message says what is wrong there: "a value is
an object or an array, and records must be flat", "this is not the first record's key at
this place", and so on. Nothing is written to standard output, and the exit code is 1. Until
131.168 other input was rewritten or returned unchanged with exit 0. No `fix`: which JSON
was meant is not `tkc`'s to guess. The input's text is not repeated in `source_line`.

### E9040

**`--decompress` refused: the input is not what `--compress` writes**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`tkc --decompress` accepts exactly the texts `--compress` can write: `TK:JSON:` and the
number of records, a line of keys, and a line of values per record, each line ending in a
line break. Anything else, such as a text cut short, a line with too many or too few values,
or a form of an earlier version (`TK:JSON:2 a,b`, `TK:CSV:`, `TK:RAW:`, `TK:P`), gets this
record at the first byte that is wrong, nothing on standard output, and exit code 1. So does
a text that stands for more JSON than `--compress` accepts, 2,147,483,640 bytes. No `fix`:
compress the original again.

### E9041

**`--compress` / `--decompress`: these arguments do not go together**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

These modes read standard input and write standard output, so the only argument they take
is `--diag-json` or `--diag-text`. Any other is refused, not ignored: both modes at once, a
file, `--out` (no file would be written), `--diag-sarif` (it writes where the result goes),
`--fmt`, `--config=`, an unknown flag. The message gives the number of the first argument
that does not belong, counted from 1. `--help` or `--version` beside a mode answers as usual
when no other argument is wrong. Nothing is read or written, and the exit code is 3.
No `fix`.

### E9042

**`--compress` / `--decompress` could not read, write or allocate**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

Standard input could not be read, standard output could not be written (closed, or a full
disk), or there was not enough memory; the message says which. Exit code 2. When writing
failed, part of the result may already be out. Input of 2 GiB or more is
[E9010](#e9010), exit code 1. No `fix`.

## Package Resolution (E9011--E9014, E9025, E9028--E9035, W9010, W9011)

Emitted by `tkc pkg` (story 76.1.3b) and by a build whose source has a
`pkg.*` import (76.1.3c); the design is ADR-0004 and the manifest and lock
are described in `docs/reference/package-manifest.md`. A `tkc pkg` diagnostic
names `pkg.toml`, `pkg.lock` or a cache path as its file (line 0 unless a
manifest line is known); a build reports a package failure **at the
`pkg.*` import** that needs the package, so a program with no `pkg.*` import
is never affected. None of these carries a `fix`: each condition has more
than one remedy. `tkc pkg` exits 1 on an error and 3 (`TKC_EXIT_USAGE`) on
E9031. The unsatisfiable-constraints condition was documented as E9010 until
story 121.50 -- the compiler's "compiler limit exceeded" -- and moved to E9025
(E9024 went to the compiler in the meantime, 121.28). E9028--E9035 and W9011
were added at the end of their series by 76.1.3b-d.

### E9011

**Package not found: no git source and no index, or not a dependency**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A dependency has no `git` source and there is no package index to look its
name up in (none exists yet; ADR-0004 makes it optional), so `tkc pkg fetch`
cannot fetch it -- declare one with `tkc pkg add <name> <constraint> --git <url>`.
At build time, a `pkg.*` import names a package that is not in `pkg.lock`, or
the project has no `pkg.toml` at all (ADR-0004: "If absent and a `pkg.*`
import exists, emit E9011"), or the import path is bare `pkg`.

### E9012

**Malformed pkg.toml**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`pkg.toml` -- the project's, or the one inside a fetched package -- is missing
a required field, is not the TOML subset the manifest allows, uses an
unsupported constraint, names a dependency twice, has an unknown table or key,
or gives a `git` source the transport rule refuses (a `file://` source needs
`--allow-file-source`). The record's line is the manifest line when known.

### E9013

**Git clone or fetch of a dependency failed**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

git could not be run (it is looked up on `PATH`), or `git ls-remote` /
`git fetch` of the dependency's source failed: an unreachable host, a missing
repository, refused credentials. The message carries git's first line of
error output. Nothing is installed in the cache.

### E9014

**No git tag matches the resolved version**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The dependency's repository has no tag `v<version>` for the version minimal
version selection chose.

### E9025

**No version of a dependency satisfies every constraint**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

Minimal version selection took the highest minimum any constraint names, and
some constraint on that package does not admit it (an exact version it does
not name, or an upper bound it reaches). The message names the package, the
version, and the two requirements that disagree. Nothing is written.

### E9028

**pkg.lock is missing, unreadable or malformed**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`pkg.lock` does not parse (an unknown table or key, a malformed name,
commit, hash or source, a pin for a package it does not resolve, or a
`file://` source read without `--allow-file-source`), or a build with a
`pkg.*` import, or `tkc pkg list`, finds no lock. Run `tkc pkg fetch`
(build) or `tkc pkg resolve` (list); a malformed lock is deleted by hand.

### E9029

**A locked package is not pinned or not in the package cache**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A build with a `pkg.*` import found a lock entry without a source, a commit
or a content hash (a lock written by `tkc pkg resolve` has none), or a
locked package that is not in the cache `$HOME/.toke/pkg`; or `tkc pkg fetch`
found an entry pinned only in part (a commit without a hash or the reverse),
which it refuses rather than re-pinning. `tkc pkg fetch` pins and fetches;
a partly pinned entry is deleted from the lock by hand.

### E9030

**A fetched or cached package does not match its lock entry**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The commit a tag names is not the commit the lock pins (the tag was moved),
or the canonical tree hash of the fetched or cached tree is not the lock's
(the content changed, or the cache was modified -- the cache is re-hashed on
every fetch and every build that uses it), or the tree cannot be hashed (a
symbolic link or special file), or the package's own `pkg.toml` is absent or
declares another name or version. The message gives the expected and actual
values. The lock is never updated on a mismatch.

### E9031

**tkc pkg: invalid command, argument or flag**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

An unknown `tkc pkg` command or flag, a missing or extra argument, an invalid
package name or version constraint, a `--git` source the transport rule
refuses, `tkc pkg add` of the package to itself, or `tkc pkg remove` of a
name that is not a dependency. Nothing is written; exit 3.

### E9032

**A package file could not be read or written**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

`pkg.toml` is absent where a command needs it (create it with
`tkc pkg init`), or `pkg.toml`, `pkg.lock`, the package cache or the build's
temporary interface directory could not be written, or `HOME` is unset or
not absolute (the cache is `$HOME/.toke/pkg`).

### E9033

**Circular package dependency**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

The packages require one another in a cycle (the message gives it, e.g.
`a -> b -> a`), or a package requires the project itself. ADR-0004 prohibits
cycles. (The ADR's text named E9010 for this; E9010 is the compiler's
"compiler limit exceeded", so the condition took the next free code.)

### E9034

**Two manifests give one package different sources**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

Two requirements on one package name different `git` sources. Choosing
either would let one manifest redirect the other's dependency, so resolution
stops and names both.

### E9035

**A package's modules could not be built**

| Field    | Value |
|----------|-------|
| Severity | error |
| Stage    | codegen |

A build regenerates every locked package's interfaces from its source
(ADR-0004: a fetched `.tki` is never trusted). A package has no entry module
`<name>.tk`, or a module does not declare its import path (`m=pkg.<name>;`
for the entry module, `m=pkg.<name>.<file>;` for the others), or a module
does not compile -- its own diagnostics are printed before this one.

### W9010

**pkg.lock is out of date relative to pkg.toml**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | codegen |

A build with a `pkg.*` import found a direct dependency of `pkg.toml` that
the lock does not list, at a version its constraint does not admit, or from
another source. The build continues against the lock; `tkc pkg fetch`
re-resolves.

### W9011

**pkg.toml already exists**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | codegen |

`tkc pkg init` found a `pkg.toml` and left it unchanged (ADR-0004: init
never overwrites). Exit 0.

## Capability manifest (W9012)

### W9012

**tkc.toml capability grant written as a quoted string**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | codegen |

A `tkc.toml [capabilities]` class key whose value is a quoted string
(`fs_read = "/srv/www"`). In this release the string keeps its old meaning — the
**whole** class, so the program may read any path — and the warning says that from
toke 3.4.0 a quoted string is a one-element scope list (`fs_read = ["/srv/www"]`),
granting only that scope; when the string is not a valid scope for its class
(`net = "192.0.2.1:9"`, which has no `connect:` / `listen:`), it says the manifest
will not parse then (story 138.19, owner decision D4: one release of warnings). The
record's `file` and `pos.line` name the manifest line. There is no `fix`: the
manifest is not the source file a fix edits. Write `true` to keep the whole class,
or the array form to scope it now. Conformance: D615, D616, C1885.

## Runtime capability diagnostics (CAP001, CAP002, CAP003)

The capability broker (ADR-0010, [the capability spec](/docs/spec/capabilities/))
reports a denied call at run time, before the syscall, and exits 1. With
`TK_DIAG_JSON=1` it also prints one JSON line with `diagnostic_id`, `severity`
(`error`), `stage` (`runtime`) and `capability`.

### CAP001

**Capability required but not granted** — the class is not granted at all. The `fix`
is `grant --allow-<class> or tkc.toml [capabilities] <key> = true`, where `<key>` is
the manifest key (`fs_read`, `fs_write`, `net`, `env_write`, `process_spawn`; before
138.53 it named the class, `fs.write=true`, which tkc.toml refuses); on a binary whose
baked grants run-time flags may only narrow (138.19 D2) it is
`tkc.toml [capabilities] <key> = true`, and absent when a run-time flag scopes the
class. Conformance: C470, C1884, C2056.

### CAP002

**Capability granted, but not for this scope** (story 138.19, D3) — the class is
granted for listed scopes, and this path, host, command or key is not among them.
The JSON line adds `scope`: the canonical path, `connect:HOST:PORT` /
`listen:ADDR:PORT`, the resolved command, or the key. The `fix` names exactly that
scope where one edit is sure to admit the call — `--allow-<class>=<scope>` when
run-time flags union with the grant or only they exclude it,
`<key> = ["<scope>"]` when only the baked grant excludes it — and is absent
otherwise (both exclude it; a dangling symlink; a command not on `PATH`; an SQLite
URI filename, a computed `ATTACH` name or a `file.listglob` pattern holding `\`,
which no scope admits; a path that passes through a directory outside the scope on
the way to its target, where `scope` names that directory, even when the target is
outside too, because granting the target alone would not admit the call; a log
whose directory is outside the scope while the log resolves elsewhere through a
symlink; a scope the flag or
the manifest cannot carry, such as a `,` in a flag value or a `"` in a `tkc.toml`
string). The second text line says which. A std entry still on the class-only gate,
reached under a scoped grant, is CAP002 with an empty `scope` and no `fix`. The text
lines escape control characters in the value (`\n`, `\xHH`), so a path cannot
forge a diagnostic line; the JSON line carries it exactly. Conformance:
C1880–C1887.

### CAP003

**Run-time capability flag refused** (story 138.19) — at start-up, before `main`
runs: a malformed `--allow-<class>=<scope>` value, `--allow-all=<value>`, or
`--allow-all` on a binary whose baked grants run-time flags may only narrow. The
program exits 1 with one line, `CAP003: <flag> refused: <reason>`. With
`TK_DIAG_JSON=1` the JSON line adds `flag` (the argument as given) and `reason`.
There is no `fix`: the right flag depends on what the launcher meant. Conformance:
C1883, C1884.

### CAP004

**OS-level enforcement is partial** (story 138.44). This is a **warning**, not an
error. It is printed at start-up, once per cause, and only by a binary built with
`os_enforce = true` or `--cap-os-enforce`
([the capability spec](/docs/spec/capabilities/) §3.1). It means the kernel could not
be told some of the grants, so for those grants the in-process broker alone enforces
them. The program runs. The causes are:

- the platform has no OS layer, or the kernel has no Landlock (or has it disabled);
- `sandbox_init` refused the profile;
- Landlock has no TCP rules (ABI < 4) while `net` is scoped;
- an `fs.write` scope does not exist yet, so the rule went on its nearest existing
  directory, which the line names;
- a scope cannot be carried to the kernel (a control character in a path);
- Landlock refused a rule, so no Landlock rules were applied;
- a granted command (or a script's interpreter) lies outside `fs.read` and the read
  baseline. Its own files cannot be read under the OS layer, so it will not run until
  its install prefix (for example `/opt/homebrew`) is added to `fs.read`;
- the seccomp socket filter was refused or does not exist for the architecture.

The program prints one line,
`CAP004: OS-level enforcement (os_enforce) is partial: <reason>; the in-process broker still enforces every grant`,
with control characters escaped. With `TK_DIAG_JSON=1` a JSON line follows, with
`severity` `warning`, `layer` (`sandbox`, `landlock`, `seccomp`, `plan` or `none`)
and `reason`. There is no `fix`: nothing in the source corrects a kernel's abilities.
Conformance: C2230.

## Semantic Warnings (W2xxx / W3xxx / W5xxx / W8xxx)

Non-fatal diagnostics from later stages.

### W2020

**Identifier starts with a keyword**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | parse |

Suggests `let x = …` when an identifier begins with a keyword.

### W2021

**Cross-language pattern detected**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | parse |

A construct idiomatic to another language was detected.

### W2022

**'mut ' used instead of 'mut.'**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | parse |

`mut ` (space) was auto-corrected to `mut.` (dot).

### W2038

**Module name normalised from wrong capitalisation**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | parse |

A module name was normalised from a non-canonical capitalisation.

### W3013

**`let` shadows a binding in an enclosing scope**

| Field    | Value           |
|----------|-----------------|
| Severity | warning         |
| Stage    | name_resolution |

A `let` (or `let mut`, or a `lp` loop variable) introduces a name that is
already bound by an enclosing scope — an outer block, or a parameter.

This is **legal**: story 75.1.7 chose "allow same-scope and cross-scope
shadowing", and §11.8.1 of the spec publishes `let x = x + 1;` as a valid
program. The warning exists because the same source also reads exactly like
an assignment that it is not: a `let x = …` inside an `if` or a `lp` body
declares a *second* x, and the outer one is unchanged when the block ends.

Same-scope shadowing — the spec's own example, where the two bindings are
adjacent and visibly sequential — does **not** warn.

<!-- skip-check -->
```text
m=test;
f=bad(n: i64): i64 { let x = 1; if(n>0){ let x = 2; }; < x };
```

Triggers W3013 on the inner `let`; the function returns 1.

**Fix:** If an assignment was meant, declare the outer binding `let x =
mut.1` and write `x = 2`. If a distinct binding was meant, rename it.

---

### W5001

**Value may escape arena scope**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | arena_check (emitted by the type checker) |

Escape analysis warns that a non-heap value bound in a nested block (`if`, `lp` or `{arena}`) is returned. No memory is released when a block exits ([memory model](/docs/spec/memory-model/) §1.3), so no program it flags reads freed memory.

### W8001

**Extern function declaration — FFI unsafe**

| Field    | Value |
|----------|-------|
| Severity | warning |
| Stage    | ffi (emitted by codegen) |

An `extern` function crosses the FFI boundary and is not memory-safe.
