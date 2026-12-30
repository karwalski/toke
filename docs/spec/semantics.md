---
title: toke Formal Semantics
slug: semantics
section: spec
order: 2
---

**Status:** Normative stub (Story 2.12.2)
**Profile:** 1 (v0.1)
**Amended:** 2026-11-28 (story 127.568): §1.3, §2.6, §3.1, §4.3, §7.1 and Appendix A state the `sc` structured-concurrency construct of ADR-0017; each new rule names the story that implements it.

This document defines the static semantics of the toke language: the type system,
name resolution rules, and type checking judgements that a conforming implementation
must enforce. Runtime semantics (evaluation order, memory model) are out of scope
for this document; see `spec/memory.md` (planned).

Cross-references use the notation `[errors.md E4031]` for error codes and
`[grammar.ebnf <Production>]` for grammar productions. Where the grammar stub
has not yet been formalized, the production name refers to the corresponding
`NODE_*` kind in the reference compiler.

---

## 1. Type Universe

### 1.1 Primitive Types

A conforming implementation SHALL support the following primitive types:

| Type   | Description                  | Zero value |
|--------|------------------------------|------------|
| `i64`  | Signed 64-bit integer        | `0`        |
| `u64`  | Unsigned 64-bit integer      | `0`        |
| `f64`  | IEEE 754 double-precision    | `0.0`      |
| `bool` | Boolean (`true` or `false`)  | `false`    |
| `$str` | Immutable UTF-8 string       | `""`       |
| `void` | Unit type (no value)         | n/a        |

> **Note:** `void` is an implementation-defined type used by the compiler for
> functions with no return value and for statement-form expressions. It is not
> listed in the main spec's primitive type table (Section 13.1) and should be
> considered an internal compiler type rather than a user-facing primitive.

The type keywords `i64`, `u64`, `f64`, `bool`, `$str`, and `void` are predefined
identifiers (Section 4.3) and are always in scope.

### 1.1a Additional Primitive Types (spec-defined, not yet implemented)

The main spec (Section 13.1) defines additional primitive types that are not yet
implemented in the reference compiler:

| Type   | Description                  | Status              |
|--------|------------------------------|---------------------|
| `$byte` | Single byte (u8 alias)      | Spec-defined        |
| `i8`   | Signed 8-bit integer         | Not yet implemented |
| `i16`  | Signed 16-bit integer        | Not yet implemented |
| `i32`  | Signed 32-bit integer        | Not yet implemented |
| `u8`   | Unsigned 8-bit integer       | Not yet implemented |
| `u16`  | Unsigned 16-bit integer      | Not yet implemented |
| `u32`  | Unsigned 32-bit integer      | Not yet implemented |
| `f32`  | IEEE 754 single-precision    | Not yet implemented |

A conforming legacy profile implementation need only support the types in Section 1.1.
The full type table will be required in the default syntax.

### 1.2 Composite Types

| Type syntax | Kind        | Description                                     |
|-------------|-------------|-------------------------------------------------|
| `@$t`       | Array       | Ordered, homogeneous sequence of element type T  |
| `@($k:$v)`  | Map         | Key-value collection; K and V are homogeneous    |
| `T!Err`     | Error union | Sum type: either a value of type T or an error   |
| `*T`        | Pointer     | Raw pointer to T (FFI only, Section 7.2)         |

**Array.** The element type is determined by the first element of an array
literal, or by an explicit type annotation on the binding. An empty array
literal `@()` has element type `unknown` until constrained by context.

**Map.** The key and value types are determined by the first entry of a map
literal. All subsequent entries must have key and value types equal to the
first entry's types. Violation: `[errors.md E4043]`.

**Error union.** Written `T!Err` where `T` is the success type and `Err` is
the error type. The `!` propagation operator (Section 5) unwraps the success
value or propagates the error to the enclosing function's return.

**Pointer.** The `*T` type is restricted to extern (bodyless) function
signatures. Use of `*T` in a function with a body is a compile error
`[errors.md E2010]`.

### 1.3 Named Types

| Type syntax | Kind     | Description                               |
|-------------|----------|-------------------------------------------|
| `t=$name{}`  | Struct   | Named product type with ordered fields     |
| `sc():T`    | Task handle | Handle of a task started by `sc E`, yielding T |
| `func`      | Function | First-class function reference (internal)  |

**Struct.** Declared via `t=$name{field1:$type1; field2:$type2; ...}`.
Two struct types are equal if and only if they are the same declaration: the
same name in the same module (nominal typing; "Type names across modules"
below). Field access is via dot notation: `expr.field`. Accessing a
non-existent field is a compile error `[errors.md E4025]`.
A struct literal `$name{f1:v1; f2:v2; ...}` gives every declared field exactly
once, in any order; fields have no default value. Leaving a field out is
`[errors.md E4077]` and giving one twice is `[errors.md E4078]` (127.365,
127.366). A sum-type literal names one variant and is not subject to this rule.

**Type names across modules (127.714).** A type is identified by its module and
its name, so two modules may each declare `$res` and the two are different
types: a value of one is never a value of the other, whatever their fields. In a type position `$name` means this module's
own declaration of the name; failing that, the one an imported module
declares. `alias.$name` means the type `name` of the module imported as
`alias`, always. A bare `$name` that this module does not declare and two or
more of its imports do is ambiguous, `[errors.md E3014]`; `alias.$name` where
that module exports no such type is `[errors.md E3011]`. A value of one where
the other is required is `[errors.md E4031]`, and this holds for a value whose
type's module is not imported here, for the elements of an array or map, for
the function a receiver method such as `.map` calls on them, and for the
arguments of a call through a function value. A field of a record whose module
is not imported is `[errors.md E4034]`, whatever expression yields the record.
The one conversion is `!`, which re-raises an error record of one type as
another when their fields have the same types in the same order; any other
re-raise is `[errors.md E4076]`, including one of a type whose module is not
imported, because its fields are not known here. The two std modules that state one shared
record (`$encodingerr`, `std.str` and `std.encoding`) state one type. A
variant's name is not a type's: `t=$b{..}` beside a sum with a variant `$b` is
its own type wherever a type is written (127.697).

**Task handle.** The type `sc():T` is the type of a task expression `sc E`
whose call `E` has type `T` (ADR-0017 D4.1). `T` is any type, including
`void` and an error union. Reading the handle, `h()`, yields `T` and joins
that one task (Section 7.1). A handle type may be written only in a local
`let` annotation and in a typed-empty literal (`@(sc():i64)`,
`@($str:sc():i64)`); written anywhere else it is `[errors.md E4083]`
(Section 7.1.6). A handle is not a `():T` function value, and neither
converts to the other. The result is written as a function's is, so a
fallible task's handle is `sc():$doc!$ioerr`. *Parsed since 127.569 and
typed since 127.570; compiled since 127.571.*

### 1.4 The Unknown Type

The internal type `unknown` is a sentinel used when a sub-expression has
already emitted an error diagnostic. A value of type `unknown` is compatible
with any other type for the purpose of further type checking (to suppress
cascading errors). `unknown` SHALL NOT appear in well-typed programs.

### 1.5 Numeric Type Classification

A type is *numeric* if and only if it is one of: `i64`, `u64`, `f64`.

---

## 2. Type Inference Rules

This section defines how the type of each expression form is determined.

### 2.1 Literals

| Expression form           | Inferred type | Notes                          |
|---------------------------|---------------|--------------------------------|
| Integer literal           | `i64`         | `[grammar.ebnf IntLit]`        |
| Floating-point literal    | `f64`         | `[grammar.ebnf FloatLit]`      |
| String literal            | `$str`        | `[grammar.ebnf StrLit]`        |
| Boolean literal           | `bool`        | `true` or `false`              |
| Array literal `@(e1;e2;..)`| `@$t`        | T = type of first element      |
| Empty array literal `@()` | `@unknown`    | Constrained by annotation      |
| Typed-empty array `@($t)` | `@$t`         | Empty; element type `$t` (see below) |
| Map literal `@(k1:v1;..)` | `@($k:$v)`   | K,V from first entry           |
| Typed-empty map `@($k:$v)`| `@($k:$v)`   | Empty; key `$k`, value `$v`    |
| Typed-empty map `@($k:L)` | `@($k:T)`    | Empty; `L` a typed-empty literal of type `T` |
| Struct literal `$name{..}`| `$name`       | Resolved via type declaration  |

**Typed-empty literals** (story 127.227, owner decision 2026-10-01 §2.4). An
array literal whose only element is a type, or a map literal whose only entry
has a type as its key, is an *empty* collection of that type — the literal
names the type that `@()` would otherwise leave `unknown`:

- `@($t)` is an empty `@$t`, e.g. `let names=mut.@($str);`.
- `@($k:$v)` is an empty `@($k:$v)`, e.g. `let counts=mut.@($str:$i64);`.
- `@($k:L)`, where `L` is itself a typed-empty literal of type `T`, is an
  empty `@($k:T)`, e.g. `@($str:@($str))` is an empty map from `$str` to
  `@$str`.

Each type is written with its sigil, primitives included (`@($i64)`). The
literal has length 0; nothing is stored for the type itself. An unsigilled
name such as `@(i64)` is not a type here, and a type in any other position of
a map literal entry (`@($str:1)`) is not a value: both are
`[errors.md E4033]`. Grammar: the typed-empty
alternatives of `ArrayLit` and `MapLit` in `grammar.ebnf`.

### 2.2 Identifier Expressions

The type of an identifier is determined by its declaration:

1. If the identifier refers to a `let` binding (immutable or `let x=mut.expr`
   mutable) with a type annotation, the type is the annotated type.
2. If the identifier refers to a `let` binding without a type annotation,
   the type is inferred from the initializer expression.
3. If the identifier refers to a function parameter, the type is the
   parameter's declared type.
4. If the identifier refers to a function declaration, the type is `func`.
5. Otherwise the type is `unknown`.

### 2.3 Unary Expressions

For a unary expression `op expr`:

- **Negation (`-`):** The operand must be numeric. Specifically, it must have
  type `i64` or `f64`. Applying `-` to `u64` or any non-numeric type is a
  compile error `[errors.md E4031]`. The result type is the operand type.
- **Logical not (`!` prefix):** STUB -- not yet formalized.

### 2.4 Binary Expressions

For a binary expression `lhs op rhs`:

**Arithmetic operators** (`+`, `-`, `*`, `/`):
- Both operands must be numeric, except that `+` also concatenates two
  arrays (below).
- Both operands must have equal types (no implicit widening).
- The result type is the common operand type.
- Violation: `[errors.md E4031]` with fix suggestion `"cast RHS to <T> using 'as'"`.
- **`+` is not string concatenation** — there is no operator overload for
  `$str`. See `decisions/ADR-0004.md`. The compiler diagnostic for a
  `$str + $str` use site directs the author to one of the three canonical
  string-building patterns (interpolation, `s.join`, `s.builder`).

**Array concatenation** (`+` on `@T`; story 127.359, owner decision
2026-11-12 §1.6: `a + b` is the one spelling of array concatenation):
- `lhs + rhs` where both operands are arrays is concatenation. It yields a
  new array holding the elements of `lhs` followed by the elements of `rhs`;
  neither operand is modified.
- The element types must be equal under §3.1 rule 5, so an element type that
  is not yet established (`unknown`, as in the empty literal `@()`) matches
  any. Element types are compared whole: `@@i64 + @i64` is a mismatch, and
  appending one inner array is written `x + @(y)`.
- One exception, as for scalar operands: when one operand is an array
  literal whose elements are integer literals that all fit the other
  operand's integer element type, the literal adopts that type
  (`b + @(128)` on a `@byte`; story 127.230). There is no integer-to-float
  adoption: `@(1.5) + @(1)` is a mismatch.
- The result type is the operand array type; where one side's element type
  is `unknown`, it is the side whose element type is known.
- Violations, all `[errors.md E4031]`:
  - element types that differ, e.g. `@(1;2) + @("x")` (`expected '@(i64)'`,
    `got '@(str)'`);
  - exactly one operand an array, e.g. `@(1;2) + 3` or `3 + @(1;2)` (wrap a
    single element as `@(x)`); the message names the array side (`'+'
    requires numeric operands: the left side is '@(i64)'`; 127.671);
  - `-`, `*` or `/` on arrays, and `+` on maps (`'+' requires numeric
    operands`). Maps have no concatenation operator.
  - any of these on a `str`, record, map or function that reaches the operator
    through a binding, an element, a field or a match: the operand is judged by
    what its declaration says, in this module or the one it came from
    (127.765, `test/conform/C2803_settled_operands_copies_yaml_f64.sh`).
- There is no compound assignment: `a += @(x)` is a parse error
  (`[errors.md E2002]`). Accumulate with a mutable binding,
  `let a = mut.@(); ... a = a + @(x)`. A self-update `x = x + @(e1; ...)`
  whose right operand is an array literal is lowered as an in-place append
  (ADR-0006 D2, story 127.229); the observable result is the same.
- Pinned by `test/conform/C1740_array_plus_concat.sh`; also C241 (literal
  adoption), C222 (an operand whose whole type is `unknown`, which §3.3 lets
  through: `@(256;0) + s.bytes(..)` checks today; story 127.342) and C267 (in-place
  self-update).

**Comparison operators** (`<`, `>`, `=`):
- Both operands must have equal types.
- The result type is `bool`.
- Violation: `[errors.md E4031]`.
- `==` and `!=` are not defined on two struct or sum values (story 138.9) or
  with an array operand (story 138.20, owner decision 2026-11-15): there is
  no structural or element-wise equality, and both are `[errors.md E4031]`.
  The array refusal does not depend on the other operand, so it holds even
  when that operand's type is `unknown` (§3.3 suppresses mismatches between
  two operands; an array compares with nothing).
  Test an array for emptiness with `x.len==0`; compare elements in a loop.
  Maps have no equality either, and arrays, maps, structs and sums no order:
  `<`, `<=`, `>`, `>=` with one on either side is `[errors.md E4031]` (127.698).
  Pinned by `test/conform/C249_no_equality_on_struct_or_sum.sh`,
  `test/conform/C1810_no_equality_on_arrays.sh` and
  `test/conform/C2802_one_expression_order_and_refs.sh`.

**String building** (canonical patterns; see `decisions/ADR-0004.md`):
- **Interpolation** `"text \(expr) more text"` — primary form for templates
  with embedded values. A segment holds exactly one expression: an empty one,
  and one followed by anything else (`\(k;x)`), is `[errors.md E2002]`
  (127.708). Lexed by `\(`; the interpolated expression must
  evaluate to `$str` (use `s.fromint(n)` / `s.format(f; "%.4f")` / `n as $str`
  for non-string values). Lowered to a single `tk_str_join_n` call regardless
  of segment count, over the NON-EMPTY segments only: a literal that is one
  interpolated value and nothing else (`"\(n)"`) is that value's string form
  and performs no join (story 127.50).
- **`s.join(sep: $str; arr: @$str): $str`** — delimiter-joined collection.
  Separator first, then the parts. Single allocation, O(N). (Corrected
  2026-09-23 by story 127.5: this entry carried the arguments reversed,
  and `stdlib/str.tki` (`["str","[str]"]`) with `str_join(sep, parts)` in
  `src/stdlib/str.c` are the authority. The reversed form is accepted by
  `--check` today and segfaults at run time — see story 127.5.)
- **`s.builder(): $strbuilder`**, `b.add(part: $str)`, `b.build(): $str` —
  dynamic accumulation. Single backing buffer that grows; O(N) total.
- **`s.concat(parts: @$str): $str`** — secondary variadic helper for when
  the parts already form an array. Single allocation.

**Logical operators** (`&&`, `||`): STUB -- not yet formalized in the type checker.

### 2.5 Cast Expressions

A cast expression `expr as T` evaluates `expr` and produces a value of type `T`.
The source expression type is inferred but not constrained against the target
type -- all casts are unconditionally allowed in the legacy profile, with one
exception: a cast to `str` from a record, an array or a map is refused
`[errors.md E4079]`, since `as str` converts a number to text and does not
render a composite (story 127.362).

STUB: A future profile may restrict which type pairs are castable.

### 2.6 Call Expressions

For a call expression `f(a1, a2, ...)`:

1. The callee `f` is looked up in the scope chain.
2. If `f` is a declared function, each argument type is checked against the
   corresponding parameter type. Mismatch: `[errors.md E4031]`.
3. The result type is the function's declared return type, or `void` if no
   return type is specified.
4. Extra arguments beyond the declared parameters are inferred but not checked
   against any parameter type (they are silently accepted in the legacy profile).

**Special call forms** are described in Section 7.1: the task expression
`sc E`, whose operand is a call that runs as a task, and the read `h()` of a
task handle `h : sc():T`, which has type `T` and takes no arguments (`h(x)`
is `[errors.md E4026]`).

### 2.7 Field Access Expressions

For a field access `expr.field`:

- If `expr` has type `@$t` (array) or `@($k:$v)` (map) and `field` is `len`,
  the result type is `u64`.
- If `expr` has a struct type, the field name is looked up in the struct's
  field list. If found, the result type is the field's declared type.
  If not found: `[errors.md E4025]`.
- Otherwise, the result type is `unknown`.

### 2.8 Binding Statements

For `let x = expr;` (immutable) or `let x=mut.expr;` (mutable):

- If both a type annotation `T` and an initializer `expr` are present, the
  annotation type and the initializer type must be equal. Violation:
  `[errors.md E4031]`.
- The binding itself has type `void` (it is a statement, not an expression).
- The `mut.` qualifier marks the binding as mutable; see `[grammar.ebnf MutBindStmt]`.

### 2.9 Assignment Statements

For `x = expr`:

- The left-hand side type and right-hand side type must be equal.
  Violation: `[errors.md E4031]`.
- The binding must be mutable: declared with `let x=mut.`, or the loop
  variable introduced by an `lp(let ..)` init (§4.7), which is mutable
  without `mut.`. Assigning to any other binding -- an immutable `let`
  (local or module-level, 127.465), a parameter, an `mt` arm binding, a
  module constant, an import alias (127.465) -- is `[errors.md E4070]`. So
  `lp(let i=0; i<n; i=i+1){...}` is legal, and so is an assignment to `i`
  in the loop body (127.283).
- A bare `lp` init `lp(x = expr; ...)` (no `let`) is an assignment
  statement in this sense, with the same two rules: it assigns the binding
  of `x` in force at the loop (127.289, §4.7).

### 2.10 Return Statements

For `< expr` (return):

- The expression type must equal the enclosing function's declared return type.
  Violation: `[errors.md E4031]`.
- If the function has no return type annotation, the expected return type is `void`.
- A function whose return type is neither `void` nor `void!$e` returns on every
  path: control that can reach the end of its body is `[errors.md E4086]`
  (127.762). A path does not reach the end past a `<`, an `if` / `el` or `mt`
  all of whose branches return, a call of `os.exit` or `process.exit`, or a
  loop on `true` or `1==1` that no `br` leaves.

---

## 3. Type Compatibility

### 3.1 Type Equality

Two types are *equal* according to the following rules:

1. **Identity:** A type is equal to itself.
2. **Primitives:** Two primitive types are equal iff they have the same kind
   (e.g., `i64 == i64`, `i64 != u64`).
3. **Structs:** Two struct types are equal iff they have the same module and name
   (nominal equality).
4. **Pointers:** `*T == *U` iff `T == U`.
5. **Arrays:** `@$t == @$u` iff `T == U`, or if either element type is `unknown`.
6. **Maps:** `@($k1:$v1) == @($k2:$v2)` iff `K1 == K2` and `V1 == V2`, or if either
   key or value type is `unknown`.
7. **Task handles:** `sc():T == sc():U` iff `T == U`. A handle type is never
   equal to a function type: `sc():T != ():T` (ADR-0017 D4.1; checked
   since 127.570).
8. **Error unions:** `T1!E1 == T2!E2` iff `T1 == T2`, or if either inner type
   is `unknown`.
9. **Functions:** Two function types are equal iff their return types are equal.
   STUB: parameter type lists are not yet compared.

### 3.2 Implicit Coercions

The legacy profile defines **no implicit coercions**. There is no automatic widening
(e.g., `i64` to `f64`), no automatic narrowing, and no implicit conversion
between numeric types.

All type conversions must use an explicit `as` cast (Section 2.5).

### 3.3 The Unknown Compatibility Rule

A type `unknown` is compatible with any other type. This is not a coercion;
it is an error-recovery mechanism. When the type checker encounters `unknown`,
it suppresses further type mismatch diagnostics to avoid cascading errors
from a single root cause. Operator refusals that do not depend on the other
operand still fire: `==` / `!=` with an array operand is refused whatever
the other side is, `unknown` included (§2.4, story 138.20).

---

## 4. Name Resolution

### 4.1 Scope Chain

Name resolution uses a chain of lexical scopes. The scope chain, from outermost
to innermost, is:

1. **Module scope** -- contains predefined identifiers (Section 4.3), import
   aliases (Section 6), and all top-level declarations (`f=`, `t=`, constants).
2. **Function scope** -- contains the function's parameters. Created when
   entering a `f=` declaration body.
3. **Block scope** -- created for each `{ ... }` statement list, `lp()` loop,
   and match arm (`mt expr {...}`). Nested blocks create nested scopes.

Lookup proceeds from the innermost scope outward. The first matching declaration
is returned.

A `let` binding is in scope from the end of its statement to the end of its
block; when the block ends, the name means again what it meant before the
block (an enclosing binding, a module-level declaration, or nothing). Uses and
assignments both resolve this way [toke-spec-v0.4 §I, story 127.196].

### 4.2 Declaration Kinds

| Kind              | Introduced by           | Mutable | Notes                        |
|-------------------|-------------------------|---------|------------------------------|
| `DECL_FUNC`       | `f=name(...)`           | no      | Forward-declared in pass 1   |
| `DECL_TYPE`       | `t=$name{...}`          | no      | Forward-declared in pass 1   |
| `DECL_CONST`      | `name = literal : Type;`| no      | Forward-declared in pass 1   |
| `DECL_PARAM`      | Function parameter      | no      | Bound in function scope      |
| `DECL_LET`        | `let x = ...`           | no      | Bound in enclosing block     |
| `DECL_MUT`        | `let x=mut.expr`        | yes     | Bound in enclosing block     |
| `DECL_PREDEFINED` | Built-in                | no      | Always in module scope       |
| `DECL_IMPORT_ALIAS` | `i=alias:path`        | no      | Resolved import alias        |

> **Constant syntax discrepancy:** The spec grammar `[grammar.ebnf ConstDecl]`
> defines constant declarations as `IDENT = LiteralExpr : TypeExpr ;` (e.g.,
> `PI = 3.14159 : f64;`). The reference compiler currently uses a `c=` sigil
> prefix (`c=PI 3.14159:f64;`). This document follows the spec grammar form;
> compiler output may differ until the compiler is updated.

### 4.3 Predefined Identifiers

The following identifiers are seeded into the module scope before any
user-declared names:

    true   false   bool   i64   u64   f64   $str   void

These cannot be shadowed by module-level declarations (since they occupy the
same scope), but they CAN be shadowed by function parameters or local bindings
in inner scopes.

`spawn`, `await` and `Task` are not predefined (ADR-0017, 2026-11-28). The
concurrency construct is spelled with the keyword `sc` (Section 7.1), so
`spawn` is an ordinary identifier. The only exception is the withdrawal
diagnostic: `spawn` followed by `&` or by an identifier (`fn` of a
closure, or the name of a `():T` value, the cases Section 7.1.10 gives a
`fix`) is `[errors.md E2038]` (ADR-0017 D7.2). An identifier followed by an
identifier is never valid otherwise, so the parser recognises that spelling
alone. `spawn&x` is the bitwise and of `spawn` and `x` whenever a
declaration named `spawn` is in scope; only when none is does name
resolution take `spawn &name` (or `spawn &alias.f`), as a whole expression,
for the withdrawn form (127.603). Both spellings are recognised only inside an
`sc` block. *Implemented by 127.569, 127.603 and 127.572.*

### 4.4 Forward Declaration

All module-scope declarations (`f=`, `t=`, constants) are registered in a first
pass before any references are resolved. This means:
- Functions may call other functions declared later in the file.
- Types may reference other types declared later in the file.
- A function may reference itself (recursion).

### 4.5 Shadowing Rules

- **Same-scope duplicate:** Declaring a function, type, constant, parameter or
  import alias whose name already exists in the *same* scope is a compile
  error `[errors.md E3012]`. A `let` may re-bind a name in the same scope; the
  newer binding is in force from its statement on (v0.3 §11.8.1).
- **Cross-scope shadowing:** Declaring a name in an inner scope that shadows
  an outer-scope name is permitted (a `let` that does so draws W3013). The
  inner declaration takes precedence within its scope, and only there.

### 4.6 Reference Resolution

When an identifier is referenced:

1. The scope chain is searched from innermost to outermost.
2. If found, the reference is bound to that declaration.
3. If not found in any scope: `[errors.md E3011]`.

**Field names** (the right-hand side of `expr.field`) are NOT resolved by
name resolution. They are resolved by the type checker using the struct's
field list.

### 4.7 Loop Scoping

A `lp(init; cond; step) { body }` loop creates a single scope that encloses
the init variable, condition, step, and body. The init variable
(`lp(let i = e; ...)`) is visible in all three subsequent positions, and
not after the loop.

The init variable is **mutable**, though it is written without `mut.`: the
step (`i = i + 1`) and any assignment to it in the body are legal (§2.9).
The init takes no `mut.` qualifier -- `lp(let i = mut.e; ...)` does not
parse (`[errors.md E2002]`) (127.283).

Only the `let` form introduces a variable. A bare init `lp(i = e; ...)`
introduces nothing: it assigns the binding of `i` in force at the loop, as
the statement `i = e` would (§2.9), so the condition, step and body use that
binding and its last value remains after the loop. It is
`[errors.md E4070]` when that binding is an immutable `let`, local or
module-level, a parameter, an `mt` arm binding, a module constant or an
import alias (a function or type name is E4031 or E4033, as for the
statement `i = e`), and `[errors.md E3011]` when no binding of
`i` is in force (127.289; toke-spec-v0.4.md §K). Neither diagnostic carries
a `fix`: `let i = mut.` and `lp(let i = ...)` both repair the E4070 and run
differently, and the likely repair of the E3011 is `lp(let i = ...)`. The
step's E4070, when the step assigns the init's binding, has no `fix` either.

### 4.8 Match Arm Scoping

Each match arm creates its own scope. A binding introduced in a match arm
pattern is visible only within that arm's body.

---

## 5. Error Type Propagation

### 5.1 Error Union Types

An error union type `T!Err` represents a value that is either a success
value of type `T` or an error value. Error unions are declared in function
return types.

An `$err:e` binding is a value like any other: it keeps the error it was bound
to for as long as the program can reach it -- stored in an array or a record,
captured by a closure, passed to a function, or read after a later call has
failed (story 127.683). Returning it from a function with the same error type,
as `<e` or as the arm's value in `<mt f(x){$ok:v v;$err:e e}`, fails with that
error; a failure that carried no payload stays a failure (127.700, 127.701).
Where the success type and the error type are the same scalar or `$str`
(`$str!$str`, `i64!i64`), a value's type does not say which of the two it is:
every returned value is a success, a bound `e` included, and only `$err(x)`
fails.

A value of an error union type is read only after it is unwrapped -- by an
`mt` with `$ok`/`$err` arms, by `!` (5.2), or by `getor` for a map lookup
(10.1). Using it where its `T` is read is `[errors.md E4031]`, with no `fix`
(owner decision 127.30; register 1.1, 2026-11-15; stories 127.244, 127.319,
127.323, 127.462, 127.602):

- as the operand of an arithmetic, bitwise, logical or unary operator;
- as either operand of a comparison (`==`, `!=`, `<`, `<=`, `>`, `>=`): each
  union operand is reported, so two unions of the same type are not compared
  (they compared their zero fillers);
- as the operand of an `as` cast, which converts the slot's value and does
  not unwrap it;
- as an argument of a user function, a closure, a stdlib call or a receiver
  method, as an array index, or stored by `.set`/`.append` into a typed array;
- as a returned `T`, through an annotated `let`, or through an un-annotated
  `let` (or `let ..=mut.`) that binds the union and is read later;
- as an `if` or `lp` condition, as the operand of `!`, in a string
  interpolation, or as a field of a record literal;
- as the base of a field read or a subscript, in place or through a `let`
  (`let y=yaml.fromjson(s); y.len`, `g().len`, `p.x` of a `$pt!$e`,
  `let ks=json.keys(o); ks.get(0)`, `let d=c.slice(1;3); d.len`; story
  127.602) -- except a map lookup, below;
- as the receiver of a method call, in place or through a `let`
  (`let y=g(); y.upper()`, `g().split(",")`, `str.slice(s;0;3).upper()`,
  `let u=str.slice(s;0;3); u.upper()`; story 127.611): the method's glue
  reads the value, the zero filler on a failure -- except a map lookup,
  below;
- assigned to an untyped `mut` binding, unless the binding is consumed as a
  union somewhere in the function: as an `mt` scrutinee, as the operand of a
  postfix `!`, or as the value of `<` in a function (or closure) whose return
  type is an error union. Such a binding holds the union, and the assignment
  is accepted (`let r=mut.0; r=s.toint(x); mt r{..}`, story 135.16a). Copying
  it (`let z=r`), a bare `r;` statement or an arm value do not consume it;
- as an element of an array or map literal (`@(g())`, `@("k":g())`), as a
  variant constructor's payload (`$ok(g())`), as a name a closure captures,
  as the result of a closure that declares no return type, as the result
  of the function given to `.map`, and as the value of a module-level binding
  (story 127.725): each keeps the value only.

A fallible value keeps its error everywhere else it goes. The value of `<` in
a function (or closure) declaring that union is the propagation `u!$E`: a
failure leaves as the function's failure, a success as its value (story
127.725). This holds for a call by name, of another module, of the stdlib or
through a function value, for a task's result and a map lookup in a function
declaring `T!$none`, for a `let` or `mut` binding of one and a copy of it, and
for an `if` or `mt` each of whose branches yields one; and such an `if`, `mt`
or binding is matched, or propagated with `!`, as the call itself is. Branches
that mix a `T` and a `T!E`, or two error types, are `[errors.md E4011]`. A `mut`
begun with a plain value and assigned a fallible one holds that union: its error
type is the first one's, a later assignment or a return with another error type
is `[errors.md E4031]`, and a path that assigned nothing is a success.

This holds for a user function declaring `T!Err`, for a map lookup, for every
stdlib call whose interface declares `T!E`, and for the receiver spelling of
`str.slice` on a `str` value (`t.slice(a;b)`, `t.substr(a;b)`,
`t.substring(a;b)`), which lowers to the same glue and is the same union
`str!$sliceerr`. The receiver may be a `str` variable, literal or call
result, a `str` record field (`p.name.slice(a;b)`, story 127.475) or a `str`
array element (`xs.get(i).slice(a;b)`). The module form `str.substr(s;a;b)`
lowers to the same glue and is the same union; its interface record declares
it (127.475, 127.493). A call whose result is not used at
all (a statement) is not a use.

Not judged; each of these reads the value as `T`, the zero filler on a
failure:

- a map lookup as the base of a field read or a subscript, or as the
  receiver of a method call (`m.get(k).len`, `mm.get(k).get(i)`,
  `let v=m.get(k); v.len`, `m.get(k).upper()`; story 127.610);
- the other reads of a `mut` binding that is consumed as a union, as above:
  a read before the assignment is the binding's plain value, so a
  flow-insensitive rule would reject correct programs (story 127.323);
- the receiver spelling of `str.slice` on a receiver whose type the checker
  cannot establish (an untyped binding, or an element of an
  array whose element type is unknown).

### 5.2 The Propagation Operator `!`

The postfix `!` operator (propagate) may be applied to an expression of
error union type. Its semantics are:

1. The expression must have type `T!Err`. If not: `[errors.md E3020]`.
2. The enclosing function must have a return type that is also an error union.
   If not: `[errors.md E3020]`.
3. If the value is the error variant, the error is returned from the
   enclosing function immediately (early return).
4. If the value is the success variant, the `!` operator unwraps it and
   produces a value of type `T`.
5. The error must be one the enclosing function can return unchanged
   (127.225, owner decision 2026-10-01 §2.3). When the operand is a call to
   a user function declaring `T!$a`, and the enclosing function declares
   `U!$b`, then `$a` and `$b` must be the same type, or two records whose
   fields have the same types in the same order. Any other pair of named sum
   or record types is a check-time error `[errors.md E4076]`. A re-raise
   the checker cannot judge, between two types whose layouts differ, traps
   `RT010` when the error occurs (memory-model §6.6). An error from a
   `std.*` call, or from a value bound from one, follows the same rule: a
   std record, a `str` error, or another sum's variant is not one of a sum's
   variants, and a sum's variant, a std record of another layout or a `str`
   error is not this function's record `[errors.md E4076]` (127.587, 127.631,
   127.696). The same holds when either error is a `str` or a scalar: each
   passes only into itself. A map lookup's miss and `$none` carry no error
   value (10.1), so they pass only into `$none`. `!$none` accepts every error:
   that type states that no payload is kept.
6. A call through a function value (a `let` bound to a function, a copy of
   `&f`, a closure, an array element, an immediately applied closure) is a
   call of that value's signature, and the error type is part of the
   signature: `!` and `mt` decide on the callee's error exactly as for a
   call by name, and rule 5 applies to it (127.276). A function type written
   `(T1;..):R` is infallible, so a function declaring `R!$e` cannot be
   passed to a parameter, stored in a field, or bound to an annotated `let`
   of that type: `[errors.md E4031]`, whose message names the error type
   (`(i64):i64!$e`).

### 5.3 Match on Error Types

STUB: Matching on error union variants (e.g., `mt result { $ok:v expr; $err:e expr }`)
is planned but not yet formalized. The binding `e` of an `$err:e` arm has the
matched call's error type, whatever that is -- a sum, a record, a str or a
scalar (127.585, 127.702) -- so an arm that yields it beside an ok value of
another type is `[errors.md E4011]`; this holds for a call through a function
value and for a `mut` binding as for a call by name. Where the error has no
payload -- `$none`, and a map lookup's miss -- `e` is a `$none`, which is no
value of another type (127.725). An `$err` arm that is a call is compared with
the other arms like any arm (127.724). A function value an arm binds is called
as one bound by `let` is (127.726). Two unions `T!E` with
different error types are different types, so assigning or returning one where
the other is declared is `[errors.md E4031]`. In a match that is itself returned from a
function of that error type, `$err:e e` raises it, as `$err:e <e` does. The
type checker validates exhaustiveness
for `bool` scrutinees and, since 127.581, for sum scrutinees including the
error sum bound by an `$err` arm (§8.2).

---

## 6. Module Visibility

### 6.1 Import Declarations

An import declaration `i=alias:module.path` or `i=alias:module.path "version"`
introduces an import alias into the module scope.

**Resolution order:**
1. If the path starts with `std.`, the import is always resolved (standard
   library stub).
2. Otherwise, the compiler searches `<search_path>/<module/path>.tki` for
   a matching interface file.
3. If a version string is present, the compiler first tries the versioned
   path `<module/path>.<version>.tki`.

### 6.2 Interface Files (.tokei / .tki)

Interface files (`.tki`) export the public signatures of a module. They
contain function signatures, type declarations, and constant declarations
without implementation bodies.

STUB: The precise format of `.tki` files is not yet formalized in this
specification. The reference compiler emits `.tki` files during codegen.

In an interface a type the module declares is written with its bare name. A
type of another module is written `alias.name`, and the alias is stated in the
top-level array `"imports": [{"alias": "p", "module": "pkg.mod"}]`
(127.714). An interface that mentions no other module's types has no
`"imports"`. A name an interface neither declares nor qualifies (one written
before 127.714) is read as the only type of that name among the modules it can
come from; when there are several, it is a type of unknown layout, never a
guess.

### 6.3 Version Constraints

Import version strings must match the format `MAJOR.MINOR` or
`MAJOR.MINOR.PATCH`. Malformed version strings: `[errors.md E2035]`.

Two imports of the same module with different major versions are a compile
error `[errors.md E2037]`. This prevents diamond-dependency version conflicts
within a single compilation unit.

### 6.4 Circular Import Detection

If module A imports module B which (directly or transitively) imports module A,
the compiler emits `[errors.md E2031]`. Circular imports are prohibited.

### 6.5 Declaration Ordering

Within a source file, declarations must appear in the following order:

1. Module declaration (`m=`)
2. Import declarations (`i=`)
3. Type declarations (`t=`)
4. Constant declarations (`c=`)
5. Function declarations (`f=`)

Violation: `[errors.md E2001]`.

---

## 7. Special Forms

### 7.1 Concurrency: the `sc` construct

`sc` is toke's one concurrency construct. It needs no import. This section is
normative per ADR-0017 (`docs/decisions/ADR-0017-structured-concurrency.md`,
accepted 2026-11-28, including its "Owner resolutions", which override its
body where they differ). It replaces the `spawn(f)` / `Task<T>` / `await`
text that stood here, which no compiler has implemented since D4=B (story
10.3.11).

> **Implementation status (2026-12-24).** The construct compiles and runs.
> Each rule below is marked with the story that implements it: **127.569**
> (parser), **127.570** (checker), **127.571** (lowering and runtime) and
> **127.572** (withdrawal of `std.task` and the `spawn` form) have landed.
> The examples in this section are
> fenced as `text` except the complete program of Section 7.1.11, which the
> documentation gate compiles.

#### 7.1.1 Forms

One keyword spells the block, the task and the handle type:

```text
ScopeStmt  = 'sc' '{' StmtList '}' ;          (* statement: opens a scope   *)
ScTaskExpr = 'sc' CallExpr ;                  (* expression: starts a task  *)
ScType     = 'sc' '(' ')' ':' ReturnSpec ;    (* the handle's type          *)
```

The parser tells the block from a task by the token after `sc`: `{` opens a
block, anything else starts a task expression. That is one token of
lookahead, so the grammar stays backtrack-free and context-free. In an
expression, `sc ( )` is the handle type (in a typed-empty literal): an empty
`()` is never an expression, so no task operand starts that way. The result
type is written as a function's result is (`ReturnSpec`, a type with an
optional `!` error type), so the handle of a fallible task is spelled
`sc():$doc!$ioerr` (Section 7.1.7). *Parser: 127.569 (landed).*

#### 7.1.2 The block

`sc{ ... }` is a statement with no value. A result leaves it as a plain value:
by assigning an outer `mut` binding (`total=total+h();`) or by returning it
(`<h()`). An `sc` block may contain another `sc` block, directly or inside a
function that one of its tasks calls; the inner block joins before the outer
one can.

#### 7.1.3 Starting a task

For `sc E`:

1. `E` must be a call: a call of a named function, of a function value, a
   receiver method call, or a call of an immediately applied closure
   (`sc work(x)`, `sc g()`, `sc fn():i64{<a+b}()`). Otherwise it is
   `[errors.md E4085]`, with no `fix`. *Checker: 127.570 (landed).*
2. The callee and the arguments are evaluated on the starting thread, left to
   right, exactly as for an ordinary call. Only the call itself runs on the
   task. *Lowering: 127.571 (landed).*
   The type of the call must be known to the checker, because the read is
   compiled from it; where it is not (a stdlib function whose interface
   states no result type), a build is `[errors.md E9036]` rather than a guess.
3. The type of `sc E` is `sc():T`, where `T` is the type `E` would have as a
   call (Section 1.3). *Checker: 127.570 (landed).*
4. A task belongs to the innermost `sc` block **of its own function body**. A
   task expression that is not inside an `sc` block of its own function body
   is `[errors.md E4082]`. A closure's body is a function body, so a task
   expression in a closure needs an `sc` block in that closure. The checker
   decides this, not the parser. *Checker: 127.570 (landed).*
5. A task started only for its effect may stand as a statement (`sc log(x);`)
   and is still joined (Section 7.1.5). A fallible one may not
   (Section 7.1.7).

#### 7.1.4 Reading a result

A handle `h : sc():T` is read by calling it: `h()` has type `T`.

- Reading joins that one task. If the task is still queued, the reading
  thread takes it off the queue and runs it itself; if it is running, the
  reader waits for it to complete without spinning. *Lowering and runtime:
  127.571 (landed).*
- Reading again gives the same value. The task is not run again.
- `h(x)` is `[errors.md E4026]` (wrong argument count). A handle used as an
  operand of an arithmetic or comparison operator, in a string
  interpolation, or with `as` is `[errors.md E4031]`: a handle has no value
  but its result. *Checker: 127.570 (landed).*
- A result crosses back to the reader under the return rule
  (`memory-model.md` §2.3): a scalar by value, a heap value by reference to
  the same allocation.

#### 7.1.5 Join semantics

1. **Every exit joins.** Leaving an `sc` block on any path joins every task
   started in it: falling off the end, `<` / `rt` (after the returned value is
   evaluated, so the value may read handles), `<` in an `mt` arm, `br` out of
   an enclosing `lp`, and `!` propagation. *Lowering: 127.571 (landed).*
2. **Order.** The join waits for all of the block's tasks. Tasks share no
   mutable state (`memory-model.md` §3.2), so the order in which tasks
   complete cannot change any value.
3. **A trap ends the program.** A trap (RT002-RT010) in a task aborts the
   process, as it does on the main thread. No join is attempted, and nothing
   partial is observable after the abort. A task whose descriptor cannot be
   allocated traps RT011 when it is started; no task result is ever a
   sentinel value. *Runtime: 127.571 (landed).*
4. **No deadlock on a join.** A thread that joins a block, or reads a handle,
   runs that block's queued tasks itself, so every join makes progress even
   when no worker is free, including for nested blocks. Handles cannot be
   passed or captured (Section 7.1.6), so a task cannot wait on a sibling and
   joins form no cycle. *Runtime: 127.571 (landed).*

#### 7.1.6 Confinement

A value whose type contains a handle type (a handle, or an array or map
holding handles) may not outlive the innermost `sc` block that started its
task. Every route out is `[errors.md E4083]`, with no `fix`
(*checker: 127.570, landed*):

- writing `sc():T` in a function parameter, a return type, a record field, a
  function type, a map key, or a module-level binding (it may be written only
  in a local `let` annotation and in a typed-empty literal);
- `<` returning it;
- assigning it, or a collection updated with it (`xs=xs.append(h)`), to a
  binding declared outside the innermost `sc` block that started the task;
- passing it as an argument to any call (a user function, a closure, a stdlib
  function, or a task's call). The receiver of a collection method
  (`hs.append(h)`, `hs.get(i)`, `hs.len`) is not an argument;
- capturing it in a closure.

Handles are therefore lexically confined, and there is no run-time "used
after its scope" state. A task that depends on another's result reads it
first and passes the value: `let a=h(); let k=sc next(a);`.

#### 7.1.7 Errors from tasks

1. **A fallible task's error is its result.** For `f=load(p:str):$doc!$ioerr`,
   `sc load(p)` has type `sc():$doc!$ioerr`, and `h()` is a `$doc!$ioerr`. It
   is unwrapped like any union (Section 5): `h()!`, `mt h(){..}`, or a
   `let r=h();` that is later matched. Using it as a `$doc` is
   `[errors.md E4031]`. The error reaches the reader with its payload, as if
   the reader had made the call. *Checker: 127.570 (landed); error state carried
   across threads: 127.571 (landed).*
2. **A fallible task's result must be read on every path.** When `sc` starts a
   call whose type is an error union, the handle must be read (`h()`, or a
   read of the element of the collection it was put in) **on every path
   through its block**. A task that stands as a statement, a handle never
   read, and a handle read on some paths only are `[errors.md E4084]`, with
   no `fix`: whether the read should be `!` or `mt` is the program's choice
   (ADR-0017 owner resolution 5, which replaces the flow-insensitive rule of
   ADR D3.2). *Checker: 127.570 (landed).*
3. **The block does not fail by itself.** No error is raised implicitly at
   the block's `}`. E4084 makes an unread error a compile error instead.
4. **`!` inside the block** returns the error after the join
   (Section 7.1.5). Tasks still running when it fires run to completion
   first.
5. **No cancellation.** Every task started runs to completion exactly once.
   There is no cancellation on the first error, on an early exit, or by
   request. On an early exit the block still waits for every task it started.

#### 7.1.8 Side effects of concurrent tasks

The side effects of concurrent tasks (output, file writes) interleave in an
unspecified order. This is an unspecified order among defined outcomes, not
undefined behaviour. Each single output write is atomic: the text of one
write (one `io.println`, for example) is never interleaved with another
task's output, so no line is torn (ADR-0017 owner resolution 7). The compiler
emits no lint for output from tasks. *Runtime: 127.571 (landed).*

"Atomic" means: the bytes of one call reach the stream or file contiguously,
with no byte of another task's call between them. It does not order the calls
(which of two tasks writes first is unspecified), and it does not make a
call all-or-nothing (a call that fails partway has written part of its text).
What it is atomic against depends on the writer class. Audited by story
127.576; `test/conform/C2410_output_write_atomicity.sh` checks every class.

1. **The standard streams.** `io.print`, `io.println`, `io.eprint`,
   `io.eprintln`, `io.printf`, `str.print`, `fmt.print`, `i18n.print`,
   `http.print`, `process.print`, `json.print` (every typed form),
   `json.printarr`, `json.printval`, `yaml.print`, `toon.print`, `db.print`,
   `log.*` (on stderr or on the file `log` was pointed at: one stdio stream
   either way), and the runtime's own diagnostics (`RTnnn`, `CAPnnn`). One call holds the stream's stdio lock for its whole text, so
   its bytes are contiguous in stdout (or stderr) whatever stdout is: a
   terminal, a pipe, a regular file or a socket. This holds against every
   other call in the program, including `os.write` to descriptor 1 or 2
   (item 2). stdout and stderr are separate streams; their relative order is
   unspecified.
2. **Descriptors.** `os.write`, `net.write`, `sse.emit`, `sse.emitdata`,
   `ws.send`, `ws.sendbytes`, `ws.close`, `ws.broadcast` (per connection) and
   `tls.write`. One call writes every byte in a loop of write(2) / send(2)
   calls under a lock on the descriptor (`tls.write`: on the connection,
   with one `SSL_write`), so its bytes are contiguous against every other
   such call on the same descriptor in the program. On descriptor 1 or 2 the
   call also holds the stdio lock and flushes the stream first, so it lands
   between two whole item-1 calls. The lock is per descriptor number: two
   descriptors that share one pipe or socket (a `dup`, or a second
   `os.open` of a FIFO) are not ordered against each other.
3. **Files named by path.** `file.write`, `file.append`, `file.appendline`,
   `file.writelines`, `file.writebytes` and the destination of `file.copy`.
   On a regular file the call holds an exclusive `flock` on it for its whole
   write, and a call that replaces the contents truncates under that lock,
   not at open. So `file.append` adds one contiguous run of bytes at the end
   of the file, and after concurrent `file.write` calls to one path the file
   holds one call's whole content, never a mix. Because `flock` is a lock on
   the file, this holds across toke processes too. It is advisory: a
   program that writes the file without `flock` is not held back, and on a
   filesystem without `flock` (some network mounts) the write goes ahead
   unlocked. Readers take no lock: a `file.read` during a `file.write` can
   see the file empty or part written. For an atomic replace, write a
   temporary file and `file.move` it into place.
4. **Server responses.** `http` and `router` responses, and their streamed
   bodies, are written by the thread that serves the connection. A program
   cannot reach one connection from two tasks, so none of its bytes can be
   interleaved by another task.

**Other processes.** Only items 1 to 3 order the writers of *this*
program, plus item 3's file lock. Bytes from another process on the same
pipe or socket are ordered only by the kernel: a pipe or FIFO write is atomic
up to `PIPE_BUF` bytes (512 on Darwin, 4096 on Linux) and a stream socket
promises nothing; on a regular file opened with `O_APPEND`, each write(2)
lands whole at the end on a local filesystem. A program whose output is
shared with another process must keep each line within `PIPE_BUF` to rely
on the pipe.

#### 7.1.9 Tasks and `{arena}` blocks

A task expression inside an `{arena}` block (Section 7.3) must belong to an
`sc` block that is also inside that `{arena}` block. Otherwise it is
`[errors.md E5003]`, with no `fix`: the region would be released at the
`{arena}` exit while the task could still read values captured from it
(ADR-0017 D5.4, ADR-0016 D4 E5). *Checker: 127.570 (landed).*

#### 7.1.10 The withdrawn surface

The `std.task` module (`task.scope`, `task.spawn`, `task.awaitall`,
`task.result`, `task.cancel`) and the `spawn` form are withdrawn
(ADR-0017 D7). Each is `[errors.md E2038]`, whose message names the `sc`
replacement. The type checker reports them, all in one run, because the `fix`
of `spawn X` depends on the type of `X` (*implemented by 127.572*):

- an `i=..:std.task;` import, and each `task.*` call through such an alias,
  with no `fix` (the rewrite moves statements into a block);
- `spawn X`, with the `fix` `sc name()` when `X` is `&name` and `sc X()` when
  `X` is a name, a closure literal, a call or an element (`spawn mk(4)` is
  `sc mk(4)()`, 7.1.1), where the checker types `X` as `():T`,
  `T` is known and is not an error union, and the task expression is legal
  where the `spawn` stands: a statement, or the initialiser of an un-annotated
  `let` whose every use can read a handle, with no closure or `{arena}` block
  between it and its `sc` block (rules 7.1.3, 7.1.6, 7.1.7 and 7.1.9);
  no `fix` otherwise.

`[errors.md E4081]` (operand of `task.spawn` / `spawn` not a `():T` value)
is retired with that surface: its number and meaning are kept and it is never
emitted. E4050, E4051 and E4052 (spawn / await rules removed under
D4=B) stay retired. None of the four is reused for a rule of this section.

#### 7.1.11 Example

```toke
m=demo;
i=io:std.io;
f=count(path:str):i64{<path.len};
f=main():i64{
  let paths=@("a.txt";"bb.txt";"ccc.txt");
  let total=mut.0;
  sc{
    let hs=mut.@(sc():i64);
    lp(let i=0;i<paths.len;i=i+1){hs=hs.append(sc count(paths.get(i)))};
    lp(let i=0;i<hs.len;i=i+1){total=total+hs.get(i)()};
  };
  io.println("\(total)");
  <0;
};
```

### 7.2 FFI: Extern Functions

An extern function is a function declaration without a body:
```text
f=name(param1:$type1; param2:$type2):$returntype;
```

Extern functions:
- Are the ONLY context where pointer types `*T` are permitted.
  Use of `*T` in a function with a body: `[errors.md E2010]`.
- Are assumed to be implemented externally (linked at compile time via clang).
- Keep their declared name as the linked symbol: `m=ab; f=labs(x:i64):i64;`
  calls the C `labs`. The module-path prefix that toke functions receive
  (`ab_twice`) is not applied to a declaration without a body (127.212).
- Have their parameter and return types checked at call sites like any other
  function.

The `contains_ptr` check is recursive: `@*$t` (array of pointers) or
`*@$t` (pointer to array) are both detected and rejected in non-extern
context.

### 7.3 Arena Blocks

An `{arena ...}` block is a statement whose body is a statement list. It
releases no memory: values made in it live under `memory-model.md` §1.3
(amended 2026-11-24, story 127.524), and its release semantics are the
subject of the `{arena}` ADR (story 127.525).

**Escape analysis:** inside an `{arena}` block, at any depth, assigning a
value of a heap type (`str`, array, map, struct or sum, closure, or an error
union whose value is one of these) to a module-level `mut` binding is a
compile error `[errors.md E5001]` (`memory-model.md` §2.4). A scalar is never
allocated, so assigning one is not an escape; a store to a binding of the
enclosing function is not checked (story 127.526).

The arena depth is tracked during type checking. The lifetime rules are in
`memory-model.md` §1 and §2.

---

## 8. Match Expressions

### 8.1 Typing

A match expression has a scrutinee expression and one or more arms, written
using the `mt` keyword `[grammar.ebnf MatchExpr]`:
```text
mt scrutinee {
    $variant1:binding1 body1;
    $variant2:binding2 body2
}
```

The `mt` keyword introduces a match expression. It is a reserved keyword (Section 11.2).

**Type rules:**
1. The scrutinee is inferred to some type `S`.
2. Each arm body is inferred to some type `Ti`.
3. All arm body types must be equal. Violation: `[errors.md E4011]`.
4. The result type of the match expression is the common arm type.
5. Variant arms (`$variant:binding`) select a variant of a sum type, or the
   `$ok`/`$err` side of an error union. A scrutinee whose type is a record
   (plain fields, no variants) cannot be matched by variant arms.
   Violation: `[errors.md E4080]`.
6. An integer literal arm adopts the narrower or unsigned integer type of its
   sibling arms when its value fits, as a literal does in a `let`, an
   argument or an expression-`if` tail (127.632): `mt e{$a:n n;$b:m 0}` with
   `n:i32` is an `i32`, in either arm order. Only a literal does (`-1` is
   one, `0-1` is `i64` arithmetic).

### 8.2 Exhaustiveness

**Bool scrutinee:** Both `true` and `false` arms must be present.
Missing either arm: `[errors.md E4010]`.

**Sum scrutinee (127.581):** a match whose scrutinee is a value of a sum type
must have an arm for every variant. Missing any: `[errors.md E4010]`, naming
the missing variants, with no `fix`. The rule is the same for every sum whose
variants the checker establishes -- declared in this module, in another user
module, or in a std interface -- and it covers the error sum of a fallible
call: in `mt f(..){$ok:v ..;$err:e mt e {..}}` the inner match must list every
variant of `f`'s error sum, as must the flat form `mt f(..){$ok:v ..;$v1:m ..;..}`
(127.231), and a match on a fallible result must have an `$ok` arm
beside its error variants (127.721). The grammar has no wildcard arm. An `$err:e` arm that does not
match on `e` covers the whole error side, and is how a program handles "any
failure" without listing variants.

A std sum is a type like any other (127.585): `e:$fileerr`, a `let` or `mut.`
copy of such a value, a record field or array element of the type, and a user
function returning it are all values of that sum, and so is the `$err` binding
of a call whose error type is a sum. The rule above holds wherever the value
flows, and the binding and its variant payloads carry their types (an `$err:e e`
arm beside a `str` arm is `[errors.md E4011]`).

A `$ok`/`$err` match on an array's `.get(i)` tests the lookup, not the
element, so the element's variants are not required of it, whether the element
is a record or a sum (127.633); the sum is covered where the `$ok` binding is
matched.
The lookup has succeeded whenever the match is reached, since a `.get` past the
end stops with RT003: `$ok` is taken for every element, `0` included (127.773).

A sum value the checker could not follow that reaches a match with a variant
no arm names stops with `RT012` (runtime-abi.md
§9); no arm is taken in its place. A well-typed program whose matches are
judged by the rule above never reaches it.

STUB: Exhaustiveness checking for record types, `$ok`/`$err` result matches
beyond 127.249's both-sides rule, and integer ranges is not yet implemented.

---

## 9. Built-in Properties

### 9.1 Collection Length

The `.len` property is available on arrays and maps:

- `expr.len` where `expr : @$t` has type `u64`.
- `expr.len` where `expr : @($k:$v)` has type `u64`.

Accessing `.len` on a non-collection type falls through to struct field
lookup (and likely produces `[errors.md E4025]` or type `unknown`).

---

## 10. Map Literal Consistency

A map literal `@(k1:v1; k2:v2; ...)` is typed as follows:

1. The key type `K` is the inferred type of the first key `k1`.
2. The value type `V` is the inferred type of the first value `v1`.
3. For each subsequent entry `ki:vi`:
   - If `type(ki) != K` and neither is `unknown`: `[errors.md E4043]`.
   - If `type(vi) != V` and neither is `unknown`: `[errors.md E4043]`.
4. The map literal type is `@($k:$v)`.

A store `m.set(k;v)` on a map of type `@($k:$v)` takes a key of type `$k` and
a value of type `$v` (127.670), by the rules of an array store (`a.set(i;v)`,
`a.append(v)`): an integer literal narrows, there is no int-to-float
promotion, and an empty `@()` is an empty array, never a map. Violation:
`[errors.md E4031]`, no `fix`.

### 10.1 Map lookup is fallible

`m.get(k)` on a map `@($k:$v)` is a lookup that can fail (story 127.30,
owner decision 2026-09-22: error unions, not a 0 sentinel). It produces its
result on the two channels of an error union (runtime-abi.md §7):

- **k present:** `$ok` with the stored value — including `0`, `0.0`, `false`
  and `""`, which are values, not failures.
- **k absent:** `$err`, with no payload (the key is the caller's own).

`mt m.get(k){$ok:v …;$err:e …}` decides on the error channel, never on the
value, and so does the let-bound spelling `let r=m.get(k); mt r{…}`. The
non-matching spellings are `m.getor(k;d)` (the stored value, else `d`) and
`m.contains(k)` (membership).

The checker types `m.get(k)` as the error union `$v!$err` (story 127.244),
judged as a user `T!Err` is: a use that does not consume the error channel —
`m.get(k)+1`, a lookup passed to a `$v` parameter or returned as a `$v`,
and the same through a `let v=m.get(k)` or `let v=mut.m.get(k)` binding — is
`[errors.md E4031]` (no `fix`: `mt`, `!` and `getor` are all repairs).
`m.get(k)!$none` inside a function returning `T!$none` propagates a miss on
the error channel, so a stored `0`/`false` is a hit. A miss has no error value,
so `!` into any other error type is `[errors.md E4076]` (127.696): match the
lookup and return an error of that type. A `$ok`/`$err` match on a
bool-valued map is exhaustive. Interpolating a lookup (`"\(m.get(k))"`),
passing it to a stdlib call, testing it as a condition or with `!`, comparing
it (`m.get(a)==m.get(b)`), casting it with `as`, and assigning it to an
untyped `mut` binding that is not consumed as a union are E4031 as well
(story 127.323, 5.1). Not judged yet: a lookup used as the base of a field
read or a subscript (`mm.get(k).get(i)`) or as a method receiver
(`m.get(k).upper()`), as listed in 5.1 (story 127.610; every other `T!E`
base is E4031 since 127.602, and every other `T!E` receiver since 127.611). Its repairs
carry the value type `$v` when it is a `str`, `bool`, `f64`, a map, or an
array of those: `m.getor(k;d)` (story 127.320) and the `$ok` binding of
`mt m.get(k){…}` (story 127.322), so `mm.getor(k;d).get(i)` and
`mt mm.get(k){$ok:x x.get(i);…}` read the element as its own type.
The default `d` of `m.getor(k;d)` is what a miss yields, so it is a `$v`
(story 127.324): an integer default widens to an `i64` value type and an
integer literal narrows as everywhere else, but there is no int-to-float
promotion (`mf.getor(k;1)` on an `f64` map) and an empty `@()` is an empty
array, never a map (the empty map is `@($k:$v)`). Any other default type is
`[errors.md E4031]`, no `fix`. Module calls spelled `getor` (`env.getor`)
are judged by their own interface.

The stdlib calls whose records declare `T!Err` (`str.toint`, `json.i64`,
`str.slice`, `file.read`, …) report failure on the same channel, and the
checker types each as its error union `T!$E` too (story 127.319): the rules
of 5.1 apply to them unchanged.

### 10.2 Map iteration order

`m.keys()` (and every other walk of a map's entries) visits keys in
**insertion order**: the order in which each key was first stored, whether by
the literal or by `m.set(k;v)`. Storing to a key that is already present
replaces its value and keeps its original position. Iteration order is a
property of the program, not of the run: it never depends on the key hash.

The lookup index is a hash table keyed per process with a random key
(SipHash-1-3, story 121.32), so which keys collide is not predictable from
outside the process and a set of keys cannot be chosen to make lookups or
inserts degrade from O(1) to O(N). Because iteration follows insertion, the
per-process key is never observable in program output.

---

## Appendix A. Error Code Cross-Reference

The following error codes are referenced by this specification:

| Code  | Section(s) | Short description                          |
|-------|------------|--------------------------------------------|
| E2001 | 6.5        | Declaration ordering violation              |
| E2010 | 1.2, 7.2   | Pointer type outside extern function        |
| E2030 | 6.1        | Unresolved import                           |
| E2031 | 6.4        | Circular import detected                    |
| E2035 | 6.3        | Malformed version string                    |
| E2037 | 6.3        | Version conflict between imports            |
| E2038 | 4.3, 7.1.10 | Use of the withdrawn concurrency surface (`std.task`, `spawn`); the construct is `sc` |
| E3011 | 4.6        | Identifier not declared                     |
| E3012 | 4.5        | Identifier already declared in scope        |
| E3014 | 1.3        | Type name declared by more than one import  |
| E3020 | 5.2        | `!` on non-error-union value                |
| E4010 | 8.2        | Non-exhaustive match                        |
| E4011 | 8.1        | Match arms have inconsistent types          |
| E4025 | 2.7, 1.3   | Struct has no field with that name          |
| E4026 | 2.6, 7.1.4 | Wrong argument count (includes `h(x)` on a task handle) |
| E4031 | 2.3-2.10, 7.1.4, 7.1.7 | Type mismatch (includes a task handle used as a value) |
| E4043 | 1.2, 10    | Inconsistent types in map literal           |
| E4050 | 7.1.10     | Retired (D4=B): spawn argument not callable; never reused |
| E4051 | 7.1.10     | Retired (D4=B): await argument not a Task; never reused |
| E4052 | 7.1.10     | Retired (D4=B): spawned function has parameters; never reused |
| E4080 | 8.1        | Match on a record value names variants      |
| E4081 | 7.1.10     | task.spawn / spawn operand not a `():T` value; retired with `std.task` (127.572), number and meaning kept |
| E4082 | 7.1.3      | Task expression `sc E` not inside an `sc` block of its own function body (127.570) |
| E4083 | 1.3, 7.1.6 | Task handle escapes the `sc` block that started it (127.570) |
| E4084 | 7.1.7      | Fallible task's result not read on every path through its block (127.570) |
| E4085 | 7.1.3      | Operand of an `sc` task is not a call (127.570) |
| E4086 | 2.10       | A function with a declared result can reach its end without returning (127.762) |
| E5001 | 7.3        | Value escapes arena scope                   |
| E5003 | 7.1.9      | Task inside an `{arena}` block belongs to an `sc` block outside it (127.570) |
| E9036 | 7.1        | Construct specified but not yet implemented by this compiler: a task whose call has a result type the checker cannot determine (127.571) |

Codes marked *planned* are specified here before the compiler defines them.
Their `docs/reference/errors.md` and `docs/spec/errors.md` entries land with
the story that defines them in `src/` (127.570 defined E4082-E4085 and E5003;
127.572 will define E2038), because `make check-error-codes` rejects a documented code
that `src/` does not define. RT011 (a task descriptor could not be allocated,
Section 7.1.5) is a run-time trap (127.571; `docs/runtime-abi.md` §9).

---

## Appendix B. STUB Inventory

The following areas are marked STUB and require further formalization:

| Section | Topic                                          | Blocking on           |
|---------|------------------------------------------------|-----------------------|
| 2.3     | Logical not operator typing                    | Grammar formalization |
| 2.4     | Logical operator (`&&`, `||`) typing           | Grammar formalization |
| 2.5     | Cast restriction rules (which pairs allowed)   | Default syntax design |
| 2.9     | Mutability enforcement on assignment LHS       | Type checker update   |
| 3.1.9   | Function type equality (parameter lists)       | Type checker update   |
| 5.3     | Match on error union variants                  | Error type design     |
| 6.2     | Interface file format specification             | Spec amendment        |
| 7.3     | `{arena}` release and escape rules             | ADR 127.525           |
| 8.2     | Exhaustiveness for non-bool scrutinees         | Default syntax design |
