# bench/edit — the toke edit-format benchmark (story 131.57)

Which diff/patch dialect should be toke's canonical edit format? This benchmark answers the deterministic
half of that question: what each dialect does once it is written. The normative result is
[`docs/spec/edit-format-v0.4.md`](../../docs/spec/edit-format-v0.4.md); the generators and appliers are
`scripts/edit/toke_edit.py`.

```sh
make                                     # ./tkc
python3 bench/edit/run_edit_bench.py --out /tmp/edit.json [--rows /tmp/rows.jsonl] [--jobs 6]
python3 bench/edit/run_edit_bench.py --limit 40      # a quick run over the first 40 files
```

Needs `tiktoken` with `cl100k_base` and `o200k_base` in its local cache (the token columns are informational;
no verdict depends on them). Wall time on an M4 Max, 6 jobs: about 20 minutes.

**Edit pairs** come only from git-tracked files of this repository — the toke tree's own tests, examples,
docs samples, benchmark programs and pattern fixtures. Nothing is read from toke-corpus, and no
`hidden_tests/` directory is opened.

| source | what the edit is |
|---|---|
| `pattern` | a non-canonical form of a `patterns/` entry rewritten to its canonical form |
| `lint` | a file before and after `tkc --lint --fix` |
| `migrate` | `test/migrate/*.legacy.tk` before and after `tkc --migrate` (as written only) |
| `lit` `ins` `del` `ren` | one deterministic mutation of each program `tkc --fmt` parses: bump an integer literal, insert `let zq=0;` after a `{`, delete a `let` statement, rename a let-bound name everywhere; the site is chosen by sha256 of the path |

**Layouts**: `raw` (as written), `fmt` (`tkc --fmt`), `min` (`tkc --min`). The fmt layout is left out of a
pair when `tkc --min` of the `--fmt` text differs from `tkc --min` of the source — `--fmt` then changed the
program (story 131.157) and the layout cannot test a dialect.

**Per pair, layout A and dialect D** (patch generated from A(old) to A(new)): `apply` (gives A(new) byte for
byte), `anti` (the reversed patch gives A(old) back), and for each other layout B the outcome of applying it
to B(old): `ok` (`tkc --min` of the result is `tkc --min` of new), `refused` (the applier reports failure) or
`wrong` (it applied and the program is not the intended one). `wrong` is the outcome that matters most: a
refused edit costs a retry, a wrong one ships.

Results: `results/<date>.json` (summary table, the sha256 of both scripts, the tkc version). `--rows` writes
every per-pair row for analysis; it is large and is not committed.
