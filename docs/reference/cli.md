---
title: Command-Line Reference (tkc)
slug: cli
section: reference
order: 23
---

`tkc` is the reference compiler. One binary type-checks, formats, migrates and builds
toke source, and manages packages with `tkc pkg`. It writes LLVM IR and runs clang to
produce a native binary, so building needs clang; `--check`, `--fmt` and the other
modes that stop before code generation do not.

Diagnostics are structured JSON on stderr by default (`--diag-text` for a human-readable
form, `--diag-sarif` for SARIF); see [Error Codes](/docs/reference/errors/) for the codes
and [Package Manifest](/docs/reference/package-manifest/) for `pkg.toml`.

Common invocations:

```sh
tkc --check hello.tk          # type-check only
tkc hello.tk                  # build ./hello
tkc --out bin/app main.tk     # build to a chosen path
tkc --fmt hello.tk            # print the canonical form
tkc --diag-text broken.tk     # human-readable diagnostics
tkc pkg init myapp            # write pkg.toml
```

A build that links with its own clang command, rather than through `tkc`, links the
standard library C sources and flags `tkc --emit-deps` prints for each of its modules;
see [Build Dependencies](/docs/compiler/build-deps/), "Linking a program yourself".

## Compressing JSON records

`tkc --compress` reads JSON records on standard input and writes them with the keys given
once, for a prompt or any other place where text is paid for by length. `tkc --decompress`
restores the JSON. The only argument either takes is `--diag-json` or `--diag-text`; any
other is refused with [E9041](/docs/reference/errors/#e9041). (`--help` or `--version` alone
beside a mode answers as usual.)

```sh
printf '%s' '[{"id":1,"name":"$PERSON_1"},{"id":2,"name":"Lee, J"}]' | tkc --compress
```

```text
TK:JSON:2
"id","name"
1,"$PERSON_1"
2,"Lee, J"
```

**Accepted:** one JSON array of one or more objects, in UTF-8, where every object has the
first one's keys, in the same order and spelled the same way, and every value is a string,
a number, `true`, `false` or `null`. There is no limit on the number or length of keys,
values or records, only one on the input as a whole: 2,147,483,640 bytes, just under 2 GiB,
so that the form, at most 7 bytes longer, is never more than `--decompress` reads. A larger
input is refused with [E9010](/docs/reference/errors/#e9010).

**Refused:** everything else. That includes prose, CSV, JSON lines, a lone object, an empty
array, an object with no keys, a nested array or object, records whose keys differ or come
in another order, one key twice in a record (`"a"` and `"\u0061"` are the same key), and
malformed JSON. A refusal is an [E9039](/docs/reference/errors/#e9039) diagnostic at the
byte that is wrong, exit code 1, and nothing on standard output. To compress one object, put
it in an array.

**The form:** `TK:JSON:` and the number of records; a line of keys; a line of values for each
record. Keys and values are separated by commas and are the JSON text of the input, byte for
byte, so `1` and `"1"`, `1.0` and `1`, and `"\u0041"` and `"A"` stay apart, and a placeholder
such as `$PERSON_1` is not touched. Every line ends in a line break, the last one too.

**Restoring:** `--decompress` gives back the input without the whitespace between its tokens,
so input without any comes back byte for byte. It accepts only what `--compress` can write.
A text that was cut short or damaged so that it is no longer such a form, or that is in a
form older versions wrote (`TK:JSON:2 a,b`, `TK:CSV:`, `TK:RAW:`, `TK:P`), is refused with
[E9040](/docs/reference/errors/#e9040). There is no checksum: a changed value that is still
valid JSON is not noticed. A short text can stand for a long one, because every record
repeats every key; the JSON is written as it is made, not held in memory, and a text that
stands for more JSON than `--compress` accepts is refused.

**Size in bytes:** the keys are what is saved, so the more records there are and the longer
the keys, the more it helps. Compared with compact JSON a single record always gets longer,
by 7 bytes, and so do two records of one key of at most one byte, by 1 or 2; from three
records on the form is always shorter.

**Size in tokens** does not follow the bytes, in either direction, because a tokenizer has
single tokens for much of JSON's punctuation. In the records counted for
`docs/metrics-baseline.md` ("tkc --compress") most single records took more tokens than
compact JSON, but one of an id and nine `true` or `false` fields took fewer, in 7 bytes more;
two records of a name and a city took more; records like `{"delta":-1}` took more up to the
sixth, in less than half the bytes; and records whose only key is `""` took more at every
size counted, 200 records included. So no number of records is sure to help. Such input is
still compressed, not refused: `tkc` has no tokenizer, and what it accepts depends on the
shape of the input alone. If tokens are what you pay for, count both texts with your model's
tokenizer and send the smaller one.

Everything below this line is generated from the compiler's own help text by
`scripts/render_cli_reference.py`: `tkc --help` for the flags, `tkc pkg --help` and
each `tkc pkg <command> --help` for the package commands, and `src/tkc_limits.h` for
the exit codes.
`make check-docs` fails when this page and the built compiler disagree; regenerate with
`python3 scripts/render_cli_reference.py --write`. Do not edit the tables by hand.

<!-- BEGIN GENERATED: scripts/render_cli_reference.py --write (do not edit) -->

## Usage

```text
tkc [flags] <source-file> [source-file ...]
```

## Flags

| Flag | Description |
|---|---|
| `--target <triple>` | LLVM target triple (default: native) |
| `--out <path>` | Output binary path (default: source stem) |
| `--emit-interface` | Also emit .tki interface file |
| `--emit-llvm` | Emit LLVM IR (.ll) instead of compiling to binary |
| `--emit-asm` | Emit assembly (.s) instead of compiling to binary |
| `--emit-deps` | Print stdlib C sources and linker flags needed, then exit |
| `--emit-tkir` | Write the type-checked program as binary IR (.tkir) |
| `--from-tkir` | Inputs are .tkir files: compile them as their source |
| `--read-tkir` | Print a summary of each .tkir input and exit |
| `-I <dir>` | Add .tki interface search directory (repeatable) |
| `-g / --debug` | Emit DWARF debug metadata for lldb/gdb |
| `-O0/-O1/-O2/-O3` | Optimization level (default: -O2) |
| `--fmt` | Format source to canonical form and print to stdout; layout only. Declines (echoes input, exit 4) if the result would not be the source's tokens (E9037) or a # or // comment cannot be kept as (* *) (E9038) |
| `--min` | Emit the single-line canonical (minified) form and exit |
| `--pretty` | As --fmt, with more whitespace for human readability; declines as --fmt does |
| `--expand` | Expand abbreviated identifiers as inline (* *) comments; the output is the same program, or declines as --fmt does |
| `--sourcemap` | Emit .map source map alongside --fmt/--pretty output |
| `--dump-ast` | Dump parsed AST as JSON to stdout and exit |
| `--python-view` | Print a read-only Python-like view of the source (display only) |
| `--check` | Type check only; no code generation |
| `--companion` | Generate .tkc.md companion file skeleton to stdout |
| `--companion-out <p>` | Write companion file to &lt;p&gt; instead of stdout |
| `--verify-companion <f>` | Verify companion file hash against source |
| `--companion-diff <f>` | Compare source against companion, report divergences |
| `--compress` | Write JSON records from stdin (an array of flat objects with the same keys) with the keys given once (stdout); lossless. Refuses any other input (E9039) |
| `--decompress` | Restore the JSON that --compress read (stdout); refuses anything --compress did not write (E9040) |
| `--lint` | Run lint rules and report diagnostics |
| `--fix` | With --lint, auto-fix mechanical violations in-place |
| `--dry-run` | With --lint --fix, print the diff instead of writing |
| `--migrate` | Migrate legacy .tk file to default syntax (stdout), keeping comments. Declines (echoes input, E9026, exit 4) on source that already compiles or whose comments it cannot place; TKC_MIGRATE_FORCE=1 overrides |
| `--legacy` | Legacy mode (86-char syntax, uppercase keywords) |
| `--profile1` | Deprecated alias for --legacy |
| `--profile2` | Deprecated alias for default mode |
| `--diag-json` | Emit diagnostics as JSON (the default) |
| `--diag-text` | Emit diagnostics as human-readable text with the source line and a caret under the span |
| `--diag-sarif` | Emit diagnostics as SARIF v2.1.0 JSON to stdout |

## Limit overrides (per-session)

| Flag | Description |
|---|---|
| `--max-funcs=N` | Max function signatures (default: 1024) |
| `--max-locals=N` | Max locals per function (default: 128) |
| `--max-params=N` | Max params per function / fields per struct (default: 16) |
| `--max-structs=N` | Max struct type definitions (default: 1024) |
| `--max-imports=N` | Max import alias mappings (default: 32) |
| `--max-in-flight=N` | Max concurrent imports in flight (default: 64) |
| `--max-avail=N` | Max available modules in directory (default: 256) |
| `--arena-block=N` | Arena block size in bytes (default: 65536) |
| `--max-iters=N` | Max loop iterations at runtime (default: 0 = unlimited) |
| `--show-limits` | Print effective limits and exit |

## Capabilities (ADR-0010, deny-by-default; a flag with no =value grants the whole class, with values only those scopes; also declarable in tkc.toml [capabilities] and passable at run time on the compiled binary, where they narrow a baked set)

| Flag | Description |
|---|---|
| `--allow-read[=PATH,...] --allow-write[=PATH,...]` | Grant fs read / write |
| `--allow-net[=connect:HOST[:PORT],listen:ADDR:PORT,...]` | Grant net |
| `--allow-env[=KEY,PREFIX*,...] --allow-run[=CMD,...]` | Grant env write / spawn |
| `--allow-all` | Grant every capability |
| `--cap-enforce` | Accepted for compatibility; enforcement is the default |
| `--cap-os-enforce` | Also have the OS enforce the grants (macOS sandbox, Linux Landlock/seccomp); tkc.toml: os_enforce = true |

## Packages (ADR-0004, docs/reference/package-manifest.md)

| Flag | Description |
|---|---|
| `tkc pkg init\|add\|remove\|resolve\|fetch\|list` | Manage pkg.toml and pkg.lock |
| `--allow-file-source` | Accept file:/// package sources (local override) |

## Configuration

| Flag | Description |
|---|---|
| `--config=PATH` | Load config from PATH (default: ./tkc.toml) |

## Environment

| Flag | Description |
|---|---|
| `TKC_INTERFACE_PATH` | Colon-separated list of .tki search directories |
| `TKC_CC` | Path of clang to build with |

## General

| Flag | Description |
|---|---|
| `--version` | Print version and build commit and exit (--version --json: one JSON object) |
| `--help` | Print this help and exit |

## Package commands

Each row is what `tkc pkg <command> --help` prints for that command.

| Command | Usage | Description |
|---|---|---|
| `init` | `tkc pkg init [<name>]` | Write pkg.toml for a new package (name: the directory's). |
| `add` | `tkc pkg add <name> <constraint> [--git <url>]` | Add a dependency or change its constraint, then write pkg.lock. |
| `remove` | `tkc pkg remove <name>` | Remove a dependency from pkg.toml, then write pkg.lock. |
| `resolve` | `tkc pkg resolve` | Resolve pkg.toml against the package cache and write pkg.lock. |
| `fetch` | `tkc pkg fetch` | Resolve, fetch every package, and write a fully pinned pkg.lock. |
| `list` | `tkc pkg list` | Print the locked packages, direct then transitive. |

## Package flags

Accepted by every `tkc pkg` command.

| Flag | Description |
|---|---|
| `--allow-file-source` | Accept file:/// package sources (local override) |
| `--diag-text` | Emit diagnostics as human-readable text |
| `--diag-json` | Emit diagnostics as JSON (the default) |
| `--help` | Print this help and exit |

## Exit codes

| Code | Meaning |
|---|---|
| 0 | success |
| 1 | compilation error (lex/parse/type/codegen), every limit E9010 (127.264), input --compress / --decompress refused |
| 2 | internal compiler error |
| 3 | CLI usage error |
| 4 | --migrate / --fmt / --pretty (131.157) declined, source echoed unchanged |

<!-- END GENERATED -->
