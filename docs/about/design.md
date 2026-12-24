---
title: Design Principles
slug: design
section: about
order: 4
---

toke's design follows a single rule: where any implementation decision conflicts with a design principle, the principle takes precedence over convenience. These are the principles.

## Machine-First Syntax

The language defines exactly one canonical syntactic form for each construct. Synonym constructs, optional delimiters, and style-variant spellings are prohibited. There is one way to declare a function, one way to return a value, one way to define a type. The model never chooses between equivalent forms.

## The 59-Character Minimal ASCII Subset

toke uses exactly 59 structural ASCII characters (26 lowercase, 10 digits, 23 symbols; derived from `src/lexer.c` — `docs/metrics-baseline.md` § Project facts). No character outside this set may appear in a structural position. Arbitrary UTF-8 is permitted inside string literal content.

| Class | Characters | Count |
|---|---|---|
| Lowercase | `a-z` | 26 |
| Digits | `0-9` | 10 |
| Symbols | `( ) { } = : . ; + - * / < > ! \| " $ @ % & ^ ~` | 23 |

The double-quote `"` only delimits a string literal: it is consumed during lexing and never produces a token of its own. The bitwise operators are `&` (and), `|` (or), `^` (xor), `~` (not), `<<` and `>>`. The lexer emits `&` as a token of its own, and the parser reads it by position: before a name where an expression starts it takes a function reference (`&name`), and between two operands it is the bitwise and. `^` and `~` have been operators since story 114.8; the character set is normative in `docs/spec/toke-spec-v0.4.md` §G.

**What is excluded:** whitespace separates tokens but has no other structural role -- indentation, line breaks, and spacing between tokens are all equivalent (the semicolon is the universal statement terminator). toke source is comment-free by design -- comments are not part of the language. Documentation lives in companion files (`.tkc`), not inline. The lexer silently discards `(* ... *)` sequences for backward compatibility, but this is not a language feature. Uppercase letters, `_`, `[`, `]`, `#`, backtick, backslash, single-quote, comma, and question-mark do not appear in structural positions.

**Why restricted:** every character in the set must be necessary. Every token in generated output must carry semantic information. A smaller, predictable character set means fewer token boundary splits in BPE tokenizers and a tighter generation space for the model. The `$` and `@` sigils replace uppercase type names (`$user` instead of `User`) and bracket-based array syntax (`@T` instead of `[T]`), producing consistent forms that a purpose-built BPE tokenizer can absorb into single merged tokens. A purpose-built BPE tokenizer can merge declaration prefixes (`m=`, `f=`, `i=`), full type signatures (`(n:i64):i64{`) and import patterns (`i=j:std.json`) into single tokens -- the design rationale for the restricted set. The v0.3 Toke-16K measurement of that effect (52% fewer tokens than cl100k_base on the same toke source, N = 42 benchmark programs) is a tokenizer-vs-tokenizer number and is superseded: on canonical v0.4 text the shipped 8K SentencePiece tokenizer needs 15.4% more tokens than cl100k_base (N = 2,000), so the effect is unproven until the v0.4 retrain (116.9). See `docs/metrics-baseline.md`.

## Backtrack-free Grammar

The toke grammar is **backtrack-free**: the parser never rescans consumed input, and no production needs semantic context to resolve. It is not strictly LL(1) — a small, enumerated set of productions require bounded lookahead of up to 3 tokens (documented in Appendix A of `grammar.ebnf`). A valid toke source file parses to exactly one unambiguous syntax tree.

This matters for two reasons:

1. **Backtrack-free parsing.** The parser reads the token stream once, front to back: it never rescans consumed input and never defers a disambiguation, so parsing is fast and predictable. (The compiler as a whole runs separate lexer, parser, name-resolution, type-checking and IR-lowering stages; see [canonical facts](/docs/about/canonical/) §5.)
2. **Reduced generation space.** At every syntactic position, there is exactly one valid interpretation. The set of syntactically invalid programs the model can generate is as small as the grammar allows.

## 14 Keywords

toke reserves exactly 14 identifiers as keywords (`docs/spec/toke-spec-v0.4.md` §A, verified against the lexer keyword table). For comparison, Python has 35 and JavaScript has 64. The v0.3 "13 keywords" wording is retired -- both `mut` and `sc` are keywords.

| Keyword | Role | Why it exists |
|---|---|---|
| `m` | Module declaration | Every source file begins with `m=module.path;`. Identifies the compilation unit. |
| `f` | Function definition | `f=name(args):$returntype{body};` -- the only way to define a function. |
| `t` | Type definition | `t=$name{fields};` -- the only way to define a struct type. |
| `i` | Import declaration | `i=alias:module.path;` -- explicit aliased imports, no wildcards. |
| `if` | Conditional branch | `if(condition){body}` -- standard conditional. |
| `el` | Else branch | Follows the closing `}` of an `if` block. Two characters instead of four. |
| `lp` | Loop | The single loop construct. No `for`, `while`, `do`, or `foreach` variants. |
| `br` | Break | Exits the innermost `lp` block. |
| `let` | Immutable binding | `let x=42;` -- binds a value that cannot be reassigned. |
| `mut` | Mutable qualifier | `let x=mut.0;` -- marks a binding as reassignable. Reassign with `x=newvalue;` (no `let`). |
| `as` | Explicit type cast | No implicit conversions. Every cast is visible in the source. |
| `rt` | Return (long form) | Equivalent to the `<` operator. Two characters instead of six. |
| `mt` | Match expression | `mt expr{$variant:binding result; ...}` -- exhaustive pattern matching on sum types and error results. |
| `sc` | Structured concurrency: the scope block, the task and the handle type | `sc{...}` opens a scope, `sc f(x)` starts the call as a task in it and yields a handle of type `sc():T`, and `h()` reads the typed result. Every exit from the block joins its tasks, so a join cannot be forgotten. One keyword, no import (`docs/spec/semantics.md` §7.1, ADR-0017; implementation stories 127.569-127.572). |

Single lowercase characters for declarations (`m`, `f`, `t`, `i`). Two-character lowercase for control flow, match and scope (`if`, `el`, `lp`, `br`, `mt`, `sc`). Three-character lowercase for bindings (`let`, `mut`). Every keyword is as short as it can be while remaining unambiguous.

## Explicit Everything

toke prohibits implicit behaviour at every level:

- **No implicit returns.** Every function body must contain an explicit return (`<` or `rt`).
- **No optional semicolons.** The semicolon is the universal statement terminator. It is always required.
- **No structural whitespace.** Whitespace separates tokens but has no other structural role -- indentation, line breaks, and spacing between tokens are all equivalent. Two programs that differ only in whitespace between tokens are lexically identical.
- **No implicit conversions.** Type casts use `as` and are always visible in the source.
- **No undefined behaviour.** Every operation in a well-typed program has a defined result or a defined trap.
- **No hidden state.** No context-sensitive semantic changes. No global mutable state without explicit declaration.

## Strong Explicit Typing

All values, interfaces, and function signatures have explicitly stated types. There is no type inference. The model always knows what type it is working with, and the compiler always has enough information to validate without cross-file analysis beyond declared imports.

## Structured Error Handling

Errors in toke are values, not exceptions. There is no `try`/`catch`, no `throw`, no stack unwinding.

Functions that can fail return a result-or-error type. The `!` operator propagates errors to the caller. The compiler enforces that every error path is handled explicitly. This means:

- The model never forgets a `try` block.
- Error handling is visible in the type signature.
- The compiler can verify error handling completeness statically.

## Memory Model

No garbage collector and no manual `free()` calls. Values the runtime creates are not released before the program exits, apart from closure environments and the number conversions of a string interpolation, so pure toke code cannot use memory after it is freed or free it twice. The cost is memory growth in long-running programs. Release by explicit `{arena}` blocks is planned under an ADR (story 127.525); the [memory model](/docs/spec/memory-model/) states what ships.

## Structured Diagnostics

The compiler emits all diagnostics as structured JSON with a stable schema. Every diagnostic includes:

- A stable error code
- A machine-parseable source location (file, line, column, span)
- A severity level
- A suggested fix, where one is mechanically derivable

This means the generate-compile-repair loop does not require the model to parse English error messages. Repair can be partially mechanical -- the compiler tells the model exactly what is wrong and, in many cases, exactly how to fix it.

## The Tradeoff

toke is more concise than Python, but not less readable. The syntax is compressed, not obfuscated. A developer can read `f=fib(n:i64):i64{if(n<2){<n;}<fib(n-1)+fib(n-2);};` and understand it -- it is a function named `fib` that takes an integer and returns an integer.

The real tradeoff is breadth. toke does not have the ecosystem of Python or the flexibility of JavaScript. It is not designed to. It is designed to do one thing exceptionally well: be the most efficient language an LLM can generate, compile, and repair.

Human readability is a requirement, not a casualty. But where human convenience conflicts with token efficiency -- verbose keywords, optional syntax, synonym constructs -- token efficiency wins.
