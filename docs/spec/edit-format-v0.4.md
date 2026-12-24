---
title: toke v0.4 — the toke edit format (diff/patch dialect)
slug: edit-format-v0.4
section: spec
---

**Status:** proposed, story 131.57 (2026-12-23). **Owner ratification:** pending. **Reference implementation:**
`scripts/edit/toke_edit.py`. **Benchmark:** `bench/edit/run_edit_bench.py`, result
`bench/edit/results/20261224.json`. **Conformance:** C2451. **Tool:** toke-mcp `toke_edit`.

## 1. What it is for

A model that changes an existing toke program can send the whole new file, or only the change. Sending only
the change is cheaper, but only if the change applies to the file the receiver actually has. toke programs
exist in more than one layout: as written, as `tkc --fmt` prints them, and as `tkc --min` prints them (one
line, the canonical form the corpus and the tooling use). A patch written against one layout is often applied
to another. This page fixes one edit format, the **toke edit format**, that applies across those layouts. It
was chosen by measuring candidate dialects on programs from this repository (§5), not by preference.

## 2. The format

An edit is an optional path line followed by one or more **blocks**:

```text
src/main.tk
<<<<<<< SEARCH
  let a=1;
=======
  let a=2;
>>>>>>> REPLACE
```

The search text is everything between the `<<<<<<< SEARCH` line and the `=======` line; the replace text is
everything between the `=======` line and the `>>>>>>> REPLACE` line. Exactly one newline after each marker
line and one before the next is framing; any other newline belongs to the text. Text before the first block
(the path line) is not part of the edit.

A marker line is exactly the marker, with no blanks around it and an LF line end; the newline after the last
marker may be missing. A patch is **refused** when a marker is out of place, when it ends inside a block, or
when any line only reads as a marker: blanks at either end aside, four or more `=` and nothing else, or three
or more `<` or `>` at the start (`<<<<<<< SEARCH` with a trailing blank or a CR, a marker with a character
missing). Skipping such a line would drop a block, or write marker lines into the program, and still report
success. So a text that has such a line, in a string literal or a comment, cannot be written in this framing;
use the JSON framing, one object per block, which carries the same blocks:

```text
{"path": "src/main.tk", "old": "  let a=1;\n", "new": "  let a=2;\n"}
```

### 2.1 Applying a block

Blocks are applied in order, each to the text the previous one produced.

1. **Tokens.** Both the search text and the target are read as the tokens of the toke lexer, so a
   two-character operator (`==`, `<=`, `<<`, `>=`, `>>`, `!=`, `||`, `&&`) and a float literal (`1.5`) are
   one token each. Whitespace and comments are
   not tokens: whitespace has no structural role in toke and comments are not part of the language
   (`docs/about/design.md`), and `tkc --min` drops both. A string literal, interpolations included, is one
   token and is compared byte for byte, so whitespace inside a string is significant.
2. **Exactly one match.** The search text's token sequence must occur exactly once in the target's,
   starting and ending on token boundaries (`x=1` does not match the tail of `xx=1`, `=1` does not match in
   `a==1`, and `<1` does not match in `x<<1`). If it occurs nowhere,
   or more than once, the block is **refused** and the edit fails, naming the block. An applier never picks
   one of several matches.
3. **The splice.** The matched region runs from the first matched token's start to the last one's end, so
   the target keeps its own layout around the match; a comment inside the region is replaced with it.
4. **The edges.** Whatever the search text holds before its first token and after its last (whitespace,
   comments) describes the layout the block was written against. Where the target has exactly that text at
   that edge, it joins the match and the replace text is used as written. Otherwise the replace text's copy
   of that edge, or failing that its edge whitespace, is dropped. So in the layout it was written for, a
   block is byte-exact, and in any other layout it still gives the right tokens.
5. **No fused tokens.** Where the target has no whitespace at an edge and the splice would join two tokens
   into one (two word characters, as in `let`+`x`, or the halves of a two-character token of the lexer:
   `(*`, `*)`, `==`, `//`, `<=`, `<<`, `>=`, `>>`, `!=`, `||`, `&&`, or the parts of a float, as in `t.1`+`.5`),
   the applier inserts one space.

An edit is **reversed** by applying its blocks last to first, each with its search and replace texts swapped.
The order matters: each block was written against the text the blocks before it left, so undoing them in the
original order can give another program. A reversed block obeys the same rules, so an edit whose replace text
is empty or not unique in the edited program is refused, not undone at a guess.

The contract across layouts is the token sequence: applying an edit to any layout of a program gives a
text whose `tkc --min` is the `tkc --min` of the intended program. Within one layout it is the bytes.

### 2.2 Writing a block

Any search text that rule 2 accepts is valid. The reference generator (`toke_edit.gen_blocks`) writes the
smallest: for each changed region, the least surrounding context, grown one token at a time, that makes the
search text match exactly once in the text it meets and the replace text match exactly once in the text the
reversed edit meets, so every generated edit can be undone. Its blocks are also valid as exact-match blocks.

## 3. Where edits come from in tkc

| Source | Shape | Maps to a toke edit |
|---|---|---|
| `tkc --lint` fix object | `{"span":{"start","end"},"replacement"}` (byte offsets) | yes: `toke_edit.patch_from_lint` splices the spans as one `--lint --fix` round does (right to left, an overlapping fix skipped, as `lint_apply_fixes` in `src/main.c`) and re-expresses the change as blocks. A span is valid only against the exact bytes it was computed on; the block is valid against any layout of the same tokens. |
| `tkc --lint --fix --dry-run` | a line diff of the whole file | regenerate from the before and after texts |
| `tkc --migrate` | the whole migrated file on stdout | yes, from the before and after texts (as written only: legacy source has no `--min` form) |
| compiler diagnostic `fix` field | a sentence (`"replace '[' with '@('"`) | no. It is a hint for a reader, not an edit; nothing here turns it into one. |

## 4. Candidate dialects

| id | dialect | match rule |
|---|---|---|
| `whole` | the whole new file | none |
| `udiff3` | unified diff, 3 lines of context (`git diff`) | exact lines at the stated line number, else the nearest exact occurrence (`patch` without fuzz) |
| `udiff0` | unified diff, no context | as `udiff3`; a pure insertion has only its line number |
| `v4a` | the `apply_patch` envelope: context lines, no line numbers, `@@ <line>` anchors | first match after the previous chunk, exact, then ignoring trailing, then surrounding whitespace; the generator adds an anchor where the first match is the wrong one |
| `span` | byte spans `{start,end,replacement}` (the lint fix shape) | none: offsets only |
| `srl` | search/replace blocks of whole lines (aider's form) | exact text, exactly once |
| `sr` | search/replace blocks with the least unique context | exact text, exactly once |
| `srw` | the `sr` blocks | toke tokens, exactly once (§2.1): **the toke edit format** |
| `srwl` | the `srl` blocks | toke tokens, exactly once |

## 5. Measurement and decision

### 5.1 Method

Every number is computed; no model is run. Edit pairs come only from git-tracked files of this repository
(tests, examples, docs samples, benchmark programs, pattern fixtures); nothing is read from toke-corpus.

- 689 tracked `.tk` files (test/fuzz excluded); 47 that `tkc --fmt` does not parse, and 3 on which `tkc --min`
  is not idempotent (story 131.157), are skipped.
- **2,634 edit pairs**: 623 integer-literal changes, 592 statement insertions, 566 statement deletions, 507
  renames of a let-bound name (each at a site chosen by sha256 of the path), 257 `tkc --lint --fix` results,
  74 pattern rewrites (each non-canonical form of a `patterns/` entry to its canonical form), 15
  `tkc --migrate` results.
- **Layouts**: as written (`raw`), `tkc --fmt` (`fmt`), `tkc --min` (`min`). The `fmt` layout is used only
  where `tkc --min` of the `--fmt` text equals `tkc --min` of the source, which holds for 225 pairs:
  `--fmt` changes the tokens of 585 of the 639 programs (560 only by `;` separators, 25 in substance), story
  131.157.
- For each pair, layout A and dialect D, the patch from A(old) to A(new) is generated, then: **apply** (gives
  A(new) byte for byte), **anti-apply** (the reversed patch gives A(old) back), and, applied to the old program
  in each other layout B, one of **ok** (`tkc --min` of the result is that of the new program), **refused**
  (the applier reports failure) or **wrong** (it applies and gives another program). A refusal costs a retry;
  a wrong result is shipped as if correct.
- Size: bytes, and tokens under the published tiktoken encodings `cl100k_base` and `o200k_base`. Informational:
  no verdict depends on a tokenizer.

### 5.2 Decision rule

1. Apply and anti-apply exact on every pair in every layout.
2. Zero **wrong** outcomes in every crossing of layouts.
3. The most **ok** outcomes across crossings.
4. Then the smallest patches.

Rule 2 comes before rule 3 because of `design.md`'s "no silent wrong answer": a dialect that sometimes edits
the wrong place is worse than one that refuses.

### 5.3 Result (tkc 3.2.0 built at toke main `11b12292`, 2026-12-24)

Survival: outcomes ok / refused / wrong when the patch made in the layout on the left is applied to the
layout named in the column. Apply and anti-apply were exact on every pair for every dialect.

| dialect | made in | pairs | to raw | to fmt | to min |
|---|---|---:|---|---|---|
| `whole` | raw | 2,634 | — | 225 / 0 / 0 | 2,619 / 0 / 0 |
| `whole` | min | 2,619 | 2,619 / 0 / 0 | 225 / 0 / 0 | — |
| `udiff3` | raw | 2,634 | — | 43 / 182 / 0 | 80 / 2,539 / 0 |
| `udiff3` | min | 2,619 | 106 / 2,513 / 0 | 0 / 225 / 0 | — |
| `udiff0` | raw | 2,634 | — | 83 / 142 / 0 | 106 / 2,513 / 0 |
| `udiff0` | fmt | 225 | 84 / 134 / **7** | — | 0 / 225 / 0 |
| `v4a` | raw | 2,634 | — | 43 / 182 / 0 | 80 / 2,539 / 0 |
| `v4a` | min | 2,619 | 110 / 2,509 / 0 | 0 / 225 / 0 | — |
| `span` | raw | 2,634 | — | 30 / 2 / **193** | 395 / 536 / **1,688** |
| `span` | min | 2,619 | 414 / 0 / **2,205** | 0 / 0 / **225** | — |
| `srl` | raw | 2,634 | — | 70 / 155 / 0 | 350 / 2,269 / 0 |
| `sr` | raw | 2,634 | — | 108 / 117 / 0 | 1,459 / 1,160 / 0 |
| `sr` | min | 2,619 | 1,494 / 1,125 / 0 | 46 / 179 / 0 | — |
| **`srw`** | raw | 2,634 | — | **225 / 0 / 0** | **2,614 / 5 / 0** |
| **`srw`** | fmt | 225 | **225 / 0 / 0** | — | **225 / 0 / 0** |
| **`srw`** | min | 2,619 | **2,614 / 5 / 0** | **225 / 0 / 0** | — |
| `srwl` | raw | 2,634 | — | 225 / 0 / 0 | 2,606 / 13 / 0 |
| `srwl` | min | 2,619 | 2,596 / 23 / 0 | 225 / 0 / 0 | — |

The full table, every layout of every dialect, is in the result file.

Size, median per pair (2,634 pairs as written, 2,619 in `min`):

| dialect | raw: bytes | raw: cl100k | raw: o200k | min: bytes | min: cl100k | min: o200k |
|---|---:|---:|---:|---:|---:|---:|
| `whole` | 326 | 156 | 157 | 284 | 143 | 145 |
| `udiff3` | 299.5 | 129 | 131 | 602 | 300 | 305 |
| `v4a` | 315 | 126 | 126.5 | 619 | 297 | 301 |
| `span` | 78 | 32 | 32 | 78 | 31 | 31 |
| `srl` | 174 | 66 | 69 | 608 | 290 | 295 |
| `sr` | 75 | 26 | 27 | 70 | 24 | 25 |
| `srw` | 76 | 26 | 27 | 70 | 25 | 26 |
| `srw`, JSON framing | — | 33 | — | — | 30 | — |

What the numbers say:

- **Line-based dialects do not survive `--min`.** `--min` puts a program on one line, so a line diff of a
  `--min` file is the whole file twice (`udiff3`, `v4a`, `srl` cost more than `whole` there), and a line diff
  made on readable source finds none of its lines in the `--min` file: `udiff3` and `v4a` were refused on
  2,539 of 2,619 such crossings.
- **Byte spans corrupt silently.** `span` is the smallest after the search/replace forms, and on another
  layout it applied and gave the wrong program in 1,688 of 2,619 crossings to `min`. A lint fix object is a
  fine thing for `tkc` to emit, against the bytes it read; it is not an edit format.
- **Exact-text search/replace refuses rather than corrupts**, but whitespace stops it: `sr` survived 1,459 of
  2,619 crossings from readable to `min`.
- **`srw` meets every rule.** Exact in its own layout, zero wrong anywhere, ok on 6,128 of 6,138 crossings,
  and the same size as `sr`, the smallest dialect measured. The ten refusals are five edits whose context
  holds text `--min` spells differently: a string literal with raw newlines, which `--min` writes as `\n`
  (examples/pagehandler/main.tk); a `#` line that `--min` drops as a comment (test/gbnf/extra/x66.tk); and a
  chained tuple index with a blank or comment in it, `a.0 .1`, which `--min` joins to `a.0.1`, where the lexer
  reads `0.1` as one token (test/gbnf/extra/x02.tk, x03.tk, x90.tk). All were refused, not misapplied.
- **The lint mapping holds.** For all 257 files with fixable lint findings (434 fix objects), the edit
  built from the fix objects reproduced one `--lint --fix` round, reversed exactly, and applied to the `--min`
  layout with the right result.

**Verdict:** the toke edit format is `srw`, block framing by default. `whole` remains correct for a rewrite
that touches most of a file.

### 5.4 Not measured here

Whether a model **writes** each dialect correctly — the Diff-XYZ and aider question: apply, anti-apply and
generation accuracy by a model, and the rate of malformed patches — needs a model run and an inference budget.
That is story 131.156, which also holds the question of an `edit` family in the pattern catalogue.

## 6. Known limits

- A comment inside the matched region is replaced with it (§2.1 rule 3), so an edit written against `--min`
  text drops the comments of the region it rewrites in a commented file.
- A text that `--min` spells differently from the source (a string literal with raw newlines, a legacy `#`
  comment, a chained tuple index written `a.0 .1`) does not match across those layouts; the block is refused.
- Block framing cannot carry a line that reads as a marker (§2); the JSON framing can.
- `tkc --fmt` and `tkc --min` do not yet agree on every program (story 131.157), so a check that compares a
  result with `tkc --min` is only as good as `--min` on that program.
