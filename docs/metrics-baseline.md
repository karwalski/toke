# toke — Honest Metrics Baseline

**Purpose.** A single, honest reference for every quantitative claim about toke —
token efficiency, compile rate, functional correctness. External, academic, and
marketing claims MUST cite these numbers and this methodology, **not** headline
figures stripped of context (e.g. "Gate 2 PASS 100%", a verdict withdrawn on 2026-11-15). This exists because the
project's thesis is *falsifiable research* (risk R001) and its credibility depends
on numbers that survive peer review (R008, R015).

**Last updated:** 2026-09-20 (stories 127.24, 127.51, 127.55 — three conformance scripts added). Numbers are sourced from `docs/progress.md`
stories; each row cites its origin.

---

## The load-bearing caveats (read first)

1. **All trained-model numbers below are from a v0.3-syntax model.** Gate 2 was a
   fine-tuned Qwen 2.5 Coder 7B (QLoRA), trained on the v0.3 corpus. Epic 116 then
   shipped the **breaking v0.4** change (`=`/`==`, expression-`if`, `&&`/`||`).
   The corpus, tokenizer, and model must be refreshed before any Gate-2 number
   carries forward to v0.4. **No from-scratch ~1B model (the actual north-star
   deliverable) has been trained yet.**
2. **"Gate 2 100% compile-Pass@1" is on a *curated* hidden+eval set** the model was
   optimised against. A **full-local re-audit of all 1,748 corpus programs
   (101.R1, v0.3.9)** is the harsher, honest real-world floor: **37.5% compile,
   ~2.2% fully-correct.** Never cite the 100% without this context. The Gate 2 PASS
   (recorded 2026-05-24) was **withdrawn on 2026-11-15** (owner decision D4): Gate 2 has
   no standing verdict (`docs/decisions/gate2-decision.md`).
3. **Efficiency must be measured on the `--min` canonical form**, not readable
   source. Measuring readable source understated toke by **28.2%** (116/B2). Any
   cross-language token comparison must use the same tokenizer basis on both sides.
4. **Functional correctness — not compile rate — is the open weakness.** Compile
   Pass@1 is high on curated sets; functional correctness is ~56% at best, on a curated
   set whose 200-eval half may be corpus-derived (provenance unresolved; D4).

---

## Project facts (story 132.14)

**These are the only sanctioned project-scale counts.** Every one is derived from
the tree by `scripts/verify_project_facts.py`; the command in each row reproduces
it in one line. `make ci` runs `verify_project_facts.py --check`, which fails if
this table and the tree disagree, so the table cannot silently rot.

Measured on tkc **toke 2.8.0**, regenerate with
`python3 scripts/verify_project_facts.py` (add `--json` for the machine-readable
sheet, `--probe` to re-derive the character set against the built compiler).

<!-- PROJECT-FACTS BEGIN -->

| Fact | Value | Derived by |
|---|---:|---|
| `charset_total` | **59** | `python3 scripts/verify_project_facts.py --probe` — 26 lowercase + 10 digits + 23 symbols, from `src/lexer.c` |
| `charset_symbols` | **23** | `!"$%&()*+-./:;<=>@^{|}~` — the `case` arms of the symbol switch in `src/lexer.c` that do not emit E1003 in `PROFILE_DEFAULT`, plus `"` |
| `keywords` | **14** | `sed -n '/KEYWORDS_DEFAULT/,/};/p' src/lexer.c` — 10 reserved words (`if el lp br let mut as rt sc mt`) plus the 4 declaration heads `m= i= t= f=` |
| `grammar_productions` | **56** | `grep -cE '^[A-Za-z][A-Za-z0-9_]*[[:space:]]*=' docs/spec/grammar.ebnf` |
| `stdlib_modules` | **66** | `ls stdlib/*.tki \| wc -l` |
| `conformance_cases_yaml` | **487** | `find test -name '*.yaml' \| wc -l` (grammar 108, diagnostics 292, lexical 37) |
| `conformance_cases_shell` | **779** | `ls test/conform/*.sh \| wc -l` |
| `conformance_cases_total` | **1,266** | the two rows above; `make conform` runs both |
| `diagnostic_codes_documented` | **103** | `grep -cE '^### [EW][0-9]{4}' docs/reference/errors.md` |
| `diagnostic_codes_in_src` | **103** | `python3 scripts/check_error_codes.py --list` — codes `src/` defines or emits; the gate fails on any divergence from the documented set |
| `corpus_records_v04_frozen` | **23,382** | `jq .total ../toke-corpus/regen/freeze/freeze_129_summary.json` — freeze `129-freeze-2026-08-19`, reopened by Epic 131 |
| `corpus_records_v02_2026_04` | **46,754** | `jq .total_entries ../toke-corpus/corpus/manifest.json` — the **v0.2-era** corpus of 2026-04-01, historical |
| `patterns_catalogue_entries` | **47** | `jq '.entries \| length' patterns/catalogue.json` — the pattern catalogue the canonical paragraph names ("a 47-pattern catalogue"; story 131.145) |
| `patterns_catalogue_families` | **10** | `jq '[.entries[].family] \| unique \| length' patterns/catalogue.json` |
| `patterns_provisional` | **46** | `jq '[.entries[] \| select(.verdict.status == "provisional")] \| length' patterns/catalogue.json` |
| `patterns_blocked` | **1** | `jq '[.entries[] \| select(.verdict.status == "blocked")] \| length' patterns/catalogue.json` |
| `patterns_hot_path` | **9** | `jq '[.entries[] \| select(.verdict.hot_path != null)] \| length' patterns/catalogue.json` — entries that carry a distinct hot-path form |
| `epics` | **139** | `grep -oE '^#{2,3} Epic [0-9]+' docs/progress.md \| awk '{print $3}' \| sort -u \| wc -l` — *live, not gated: re-derive before citing* |
| `stories` | **3,660** | `grep -oE '^\| [0-9]+\.[0-9]+[a-z0-9.]* \|' docs/progress.md \| sort -u \| wc -l` — *live, not gated: moves with every tracker commit, re-derive before citing* |

<!-- PROJECT-FACTS END -->

### The character set: 59, not 55 and not 56

Two normative documents disagreed and **neither matched the compiler**. The RFC
(`spec/rfc/draft-karwalski-toke-lang-00.md` §5.1) said 56 — and its own table
listed 21 symbols while totalling 20, so 56 was wrong even on its own arithmetic.
`docs/about/positioning-2026-09.md` and `docs/glossary.md` said 55 (19 symbols),
which is the RFC's list minus `^` and `~`.

`src/lexer.c` settles it. In `PROFILE_DEFAULT` the lexer rejects exactly eight
printable ASCII characters in structural position with E1003 — `` ' , ? [ \ ] _ ` ``
— and accepts every other symbol. Three of the accepted ones are absent from both
documents:

- **`^` and `~` are not reserved.** Story **114.8** assigned them bitwise XOR and
  bitwise NOT. `let e=a^b; let g=~a;` compiles today. The RFC's "reserved and
  unassigned … MUST NOT be used in toke source" is simply out of date.
- **`%` and `&` are live operators** (modulo, bitwise-and, and `&&` short-circuit),
  yet the RFC's §5.1 exclusion list names both as excluded.

That gives 26 lowercase + 10 digits + 23 symbols = **59**. Uppercase `A-Z` is
excluded because the parser rejects an uppercase identifier (E2002), and `_` is
excluded by the no-underscore rule (113.2a); `#` is accepted with W1020 only as
Python-comment *recovery* and is not a member of the alphabet; `\` is legal inside
string literals but not in structural position.

59 is also the number this project already ratified once: story **75.1.1**
(2026-04-30) decided "recount to 59, retire the 56 branding", and the count
regressed to 55/56 during the v0.3 documentation rewrite. The design property was
never the number — it is that the set is small and closed — so prefer "a closed
alphabet of 59 printable ASCII characters, lowercase only" to a bare figure.

### Claims deleted rather than corrected (132.14)

These were published, are not derivable from any artefact in any repo, and have
been removed rather than re-stated: loke's "698 `.tk` files / 87,318 lines" (the
loke tree is not in this workspace and no manifest records it), "3 months of daily
development", "84% compilation via production API" and its gap analysis (a 21/25
sample from 71.5.4, published as a project-scale capability figure), and the "67%
of Gate 2 functional failures hardcode their inputs" rate (no baseline row and no
script reproduces it). A claim nobody can reproduce is worse than no claim.

Added 2026-09-19 (story 132.22, measured by 134.6): loke's **"a lightweight local
classifier analyses each prompt in under 10ms"**
(`toke-website/templates/loke.tkt`). It is a claim about loke's prompt intent
classifier, not about web serving, and the 134.6 serving benchmark measures a
different thing entirely. **This claim does have a source, and the source
retires it:** loke's own withdrawn-claims table (`loke/docs/metrics-baseline.md`)
lists "**< 10ms** (intent classification) | README, design-principles, website |
No timing test exists anywhere. The classifier is a keyword and pattern
cascade", and `loke/README.md` already restates it and the "< 1 second" pipeline
overhead as "**Targets, not measurements** … Neither is currently benchmarked".
So the figure was never a measurement in the first place; our site published a
design target as an observed latency. Deleting it from the site is the correct
outcome and loke's register is where it is recorded.

Also 2026-09-19 (132.22): the **`<5ms TTFB`** stat tile on `/ooke`
(`toke-website/templates/ooke.tkt`). Unlike the others this number is not false —
134.6 measures worst-case p95 server-side TTFB at 0.583 ms, an 8.6× margin — but
the claim **as published** is unsupportable and so the tile is removed rather than
requalified: it was attributed to `ooke`, which could not serve the site at all,
a bare "TTFB" reads as user-observed when the measurement is loopback
service time, and it carried no method, machine or sample size. A latency stat
returns to that page only from ooke itself (134.8) and only with its method.

Also 2026-09-19 (132.22): three surviving copies of loke's withdrawn scale, found
by re-grepping after the 132.14 deletion above — "+ 698 loke production modules"
in `toke-website/templates/tokenizer.tkt` and its `static/tokenizer.html` mirror,
and "(87K lines of working toke)" in `toke-console/templates/home.php`. Removed.

**Correction to the grounds, same day.** 132.14 and the first version of this
entry said loke could not be counted because "the loke tree is not in this
workspace". True of `~/tk`, and the wrong reason to give: a working copy of
`github.com/karwalski/loke` exists outside this workspace, it was counted
(read-only) at commit `b9bc9a9`, and loke keeps its own claims register. The
published figures split three ways rather than all being unsourceable:

| Published | Status |
|---|---|
| **172 modules** | **Sourced.** `loke/docs/epics-and-stories.md` and `loke/docs/linker-gaps.md` both state "all 172 modules compile" — a count of loke's own modules, which is *not* the same unit as a `.tk` file count. Age unverified. |
| **80,000+ lines** | **True.** `git ls-files '*.tk'` at `b9bc9a9` gives **85,059** lines. |
| **698 `.tk` files** / "698 loke production modules" | **Does not reproduce: 692 tracked.** It also conflates the two units above — loke has 172 modules, not 698 — so the site was quoting a file count under the word "modules". |
| **87,318 lines** / "87K lines" | **Does not reproduce: 85,059 tracked.** |
| **699 companion files** | 703 in the working tree (`docs/spec/toke-spec-v0.3.md`, historical). |

The working copy is **dirty — 554 modified paths** — so the untracked-inclusive
counts (702 files / 85,646 lines) are not a citable basis, and none of these is
restored to a public surface: the counts move with the tree and no manifest pins
them. The two site withdrawals stand on their own numbers failing to reproduce,
not on loke being unreachable.

The two surviving statements of the corpus split ("25,953 v0.3 toke programs +
698 loke modules" and "25,953 records — 18,890 synthetic + 6,069 from loke")
**contradict each other** about whether the 25,953 includes loke at all; the
18,890/6,069 split is not withdrawn here because no story owns it yet, and it has
no source either. `docs/spec/toke-spec-v0.3.md` keeps its "699 companion files
across 87K lines" as part of a dated historical document.

---

## Efficiency (token reduction)

| Metric | Value | Basis / caveat | Source |
|---|---|---|---|
| Gate 1 criterion 1, token reduction | **12.5%** | Recorded as met on 2026-04-03 at 12.5%, a tokenizer-vs-tokenizer figure: the 8K purpose-built toke BPE against cl100k_base on the same toke text. Withdrawn as a gate measure 2026-09-19 (TEMSpec §8.1). Against Python, the comparator named in the 2026-03-27 proposal, a reduction is not shown. | Gate 1 (2026-04-03); wording: owner decision D3 (2026-11-15), `docs/decisions/gate1-decision.md` |
| `--min` vs readable-source understatement | **28.2%** | published library used readable source; canonical basis is `--min` | 116/B2 |
| Target (1B model, north star) | illegal-char <0.1% | — | `architecture/1b-model-design.md` |

**Rule:** re-measure the public library on the `--min` form with the toke tokenizer
(vs cl100k for Python, etc.) before republishing — tracked as **118.4** (compute-gated).

---

## Canonical wording for token-efficiency claims (story 132.6)

**These two blocks are the only approved public wording for the "52% token reduction"
and "42% reduction vs Python" claims.** Stories 132.1, 132.8, 132.9, 132.10 and 132.13
copy them **verbatim**; do not paraphrase, do not drop a qualifier, do not quote a bare
percentage. Both carry the four TEMSpec §6.3 reporting fields — metric type, tokenizer(s),
baseline, and N.

### Long form (documentation, whitepaper, site pages)

> **Token efficiency, stated per TEMSpec §6.3 (metric type · tokenizer · baseline · N).**
>
> - **Tokenizer-level reduction — same text, two tokenizers.** The v0.3 Toke-16K BPE
>   (16,384 vocab, trained on 25,953 v0.3-syntax programs) encoded toke source in **~52%
>   fewer tokens than cl100k_base encoded the same toke source** — N = 42 v0.3 benchmark
>   programs, 2026-05-22. It compares two tokenizers on one text; it was never a comparison
>   with Python. **It is superseded and must not be republished as a headline:** on
>   canonical v0.4 `--min` text (N = 2,000 stratified corpus records, 2026-09-18) every
>   shipped toke tokenizer is *worse* than cl100k_base — the 8K SentencePiece needs **15.4%
>   more** tokens (ratio 1.154 [1.147, 1.160]) — and `tokenizer_v03.json` only appears to
>   win (ratio 0.545) because its null `unk_token` silently drops every backslash (2,606 in
>   that sample). No "purpose-built tokenizer beats cl100k" claim is supportable until the
>   v0.4 tokenizer is trained and locked (116.9).
> - **Cross-language density — one shared tokenizer, two languages (TEMSpec §2.3,
>   informational).** On the 60 Gate-1 tasks, hand-written v0.4 toke costs **1.34×
>   [1.22, 1.48]** the cl100k_base tokens of equivalent Python (4,787 vs 3,565; N = 60,
>   2026-09-19); on the four execution-verified v0.4 sample pairs it is **1.28×** under
>   cl100k_base and 1.30× under o200k (N = 4, re-cut 2026-12-23). **toke currently costs about 30% more tokens
>   than Python under the tokenizers models actually use**, not fewer. The v0.3-era text
>   measured 1.76×.
> - **Never cross the lanes.** `proxy8k` and `tokenizer_v03` are trained on toke text;
>   applied to Python they measure their own training bias, not the language. Quoting a
>   toke-trained tokenizer on the toke side against cl100k on the Python side is the
>   methodology error behind the withdrawn "42% reduction vs Python" (story 132.13). Any
>   cross-language number uses **one** tokenizer on both sides.
>
> Sources: `docs/metrics-baseline.md`, `docs/about/samples-v04.md`,
> `toke-eval/docs/gate1-60-v04.md`, `toke-tokenizer/docs/baseline_v04_pre131.md`.
> Methodology: TEMSpec §2.1, §2.3, §6.3.

### Short form (READMEs, registry descriptions, cards, one-liners)

> **Token efficiency, measured:** under one shared tokenizer (cl100k_base) toke costs
> **1.34× [1.22, 1.48]** the tokens of equivalent Python on the 60 Gate-1 tasks (N = 60,
> 2026-09-19) — more, not fewer. The v0.3-era "52% fewer tokens" figure was a
> *tokenizer-vs-tokenizer* measurement on identical toke text (Toke-16K v0.3 vs cl100k_base,
> N = 42) and is superseded: on canonical v0.4 text the shipped 8K tokenizer needs **15.4%
> more** tokens than cl100k_base (N = 2,000). See `docs/metrics-baseline.md`.

### What is withdrawn outright

| Claim | Why it cannot be requalified | Replacement |
|---|---|---|
| "42% reduction vs Python" (and "56% vs Java") | Applies a **toke-trained** tokenizer to the toke side and cl100k to the Python/Java side — it measures tokenizer training bias, not the language | The §2.3 density ratios above (1.34× on the 60 Gate-1 tasks; 1.28× cl100k_base and 1.30× o200k on the four v0.4 sample pairs), stated as toke costing *more* |
| "*N* toke BPE tokens vs *M* for Python on cl100k" (fibonacci 14 vs 27, 24 vs 41, …) | Same two-tokenizer error in per-example form | `docs/about/samples-v04.md`, which reports every lane side by side |
| "52% average token reduction vs cl100k" with no metric type / tokenizer / N | Reads as "52% fewer than Python", which is false by a factor of ~2 | The long or short form above, verbatim |

**Provenance check on the 52% itself (2026-09-19, story 132.6).** The number could not be
traced to a primary artefact in any repo. The only published N = 42 dataset behind the
headline is `docs/reference/token-comparison.md`, and re-aggregating it gives **61.6%**
(sum-ratio) / **62.6%** (per-task mean) / 63.8% (median) for Toke-16K vs cl100k_base on the
same toke text — not 52%. That table *does* reproduce the two withdrawn cross-tokenizer
headlines exactly (Toke-16K-on-toke vs cl100k-on-Python = 31.1%; vs Go = 48.2%), which is
how those got published. So "52%" is a v0.3-era headline with no reproducible basis **and**
a superseded one. It may be described as a withdrawn past claim; it must not be restated as
a measurement.

The guard `scripts/check_metrics_claims.py` (`make check-metrics`, wired into `make ci`)
fails CI on any percentage stated next to "token" without a tokenizer name and an N, and on
any toke-trained tokenizer named alongside a non-toke baseline.

---

## Correctness (compile + functional Pass@1)

| Evaluation | Compile Pass@1 | Functional | Set / model | Source |
|---|---|---|---|---|
| Gate 2 (curated) | **100%** | **55.6%** (272/489) — the 200-eval half may be corpus-derived; its provenance is unresolved | 500 hidden + 200 eval; Qwen 2.5 Coder 7B + QLoRA (v0.3) | 2.5.1 (2026-05-22); functional corrected 2026-05-25 from ~8% after an `io.readln` stdlib fix; PASS withdrawn 2026-11-15, owner decision D4 (`docs/decisions/gate2-decision.md`) |
| **Full-local re-audit (honest floor)** | **37.5%** (655/1748) | **~2.2%** (38 PASS) | all 1,748 programs, v0.3.9 | 101.R1 / 102.17 (2026-05-28): 38 PASS, 141 WRONG_OUTPUT, 64 RUN_FAIL, 9 BUILD_FAIL, 1093 COMPILE_FAIL |
| `toke_generate` sample | 84% (21/25) | 78% (18/23) | 25-prompt benchmark, new model | 71.5.4 (2026-05-24) |
| Corpus after v0.4 mechanical migration | **84.3%** (1781/2112) | n/a | `=`→`==` only, not yet idiomatic | 118.2 (2026-07-02) |

Baseline comparison (Gate 1): the fine-tuned-7B baseline was **58.8% Pass@1**
(588 of 1,000 solutions generated), ~2.5% illegal-char, ~15 tok/s on an M4.

*Pass@1 corrected 2026-09-19 (story 128.19): 58.8%, not 63.7%.* 1,000 solutions were
generated, 923 compiled, 588 passed every hidden test. The published 63.7% was
588/**923**: the 77 solutions that failed to compile were dropped from the
denominator, which measures Pass@1 *given that the solution compiled* — a different
and strictly more generous quantity. The denominator is the 1,000 generated:
588/1,000 = **58.8%**. No re-run was needed; the correction is arithmetic.
**58.8% is below the `pass_at_1_minimum: 0.60` Gate 1 declared. The verdict was
re-opened on 2026-09-19, and on 2026-09-22 the owner decided Gate 1 NOT PASSED
(story 128.19)** — criterion 2 is not met. Criterion 1, as worded by owner decision D3
(2026-11-15): Recorded as met on 2026-04-03 at 12.5%, a tokenizer-vs-tokenizer figure: the 8K purpose-built toke BPE against cl100k_base on the same toke text. Withdrawn as a gate measure 2026-09-19 (TEMSpec §8.1). Against Python, the comparator named in the 2026-03-27 proposal, a reduction is not shown. The verdict stays NOT PASSED. See
`docs/decisions/gate1-decision.md` and `toke-eval/docs/suspect-numbers-128-1c.md` §1.

---

## What is NOT yet measured (gaps that block honest claims)

- **v0.4-native model numbers** — none exist; everything above is v0.3.
- **`--min`-basis efficiency for the public library** — 118.4 (compute-gated).
- **Runtime/functional correctness under runtime verification** — CI checks compile
  (`--check`) only; runtime miscodegen (e.g. anonymous functions, the `$none` arm —
  see `known-limitations.md` #3/#5, Epic 123.5) is invisible to `--check`. A runtime
  (exit-code) correctness gate is needed (123.6/123.8) before functional numbers are
  trustworthy.
- **User-observed TTFB.** 134.6 measures server-side service time on loopback.
  Nothing measures a real visitor's time to first byte through DNS, TLS, the
  network and the CDN, and no published page may state one until something does.
- **ooke serving a real-sized site.** `ooke-toke serve` cannot serve the toke
  website (134.6 §7); every ooke serving number is from a 3-page scaffold.
  Blocked on 134.8.
- **Sustained-load behaviour.** The longest load window in 134.6 is 3 s, and RSS
  is still climbing at 20,000 requests. Nothing measures an hour, a day, or
  production hardware.
- **loke's scale, and anything else about loke.** A working copy exists outside
  this workspace and was counted on 2026-09-19 (above): the published figures do
  not reproduce against it, the tree is dirty, and no manifest in any repo
  defines "module" or "production" or records classifier latency. Every loke
  figure any surface has ever published stays withdrawn. What would lift this is
  a pinned manifest in the loke repo — a commit, a file glob and a count — not
  another ad-hoc `find`.

---

## How to use this file

- Cite the **specific row + caveat**, not a headline number.
- When a new evaluation runs, add a row here **and** update `PROJECT_STATUS.md`; never
  publish a number that isn't reflected here first.
- The `--min` measurement machinery is `tkc --min` (`src/fmt.c`); the idiom/efficiency
  gate is `qwen_judge.py` (116/B3).

## 2026-09-18 — v0.4 tokenizer baseline (Epic 131.20, PRE-rewrite)

Measured on 2,000 stratified records from the 2026-08-19 freeze (ids + SHAs in
`toke-tokenizer/data/baseline_sample_ids_v04.txt`), canonical `tkc --min` text with
string bodies masked to `"_"`, per TEMSpec. Report: `toke-tokenizer/docs/baseline_v04_pre131.md`.

| tokenizer | total tokens | tokens/program | vs cl100k |
|---|---:|---:|---:|
| cl100k_base | 242,427 | 121.2 [118.9, 123.6] | 1.000 |
| o200k_base | 245,217 | 122.6 | 1.012 |
| Qwen2.5-Coder | 250,287 | 125.1 | 1.032 |
| SentencePiece 8k (shipped) | 279,672 | 139.8 | **1.154** |
| SentencePiece 32k | 279,143 | 139.6 | 1.152 (13,605 unk) |
| tokenizer_v03 (16,384) | 131,998 | 66.0 | 0.545 — **lossy: drops 2,606 `\` chars** |

**Reading:** the shipped 8k tokenizer needs 15.4% *more* tokens than cl100k on v0.4 text, and the
v0.3 HF tokenizer only appears to win because its null `unk_token` silently deletes every backslash.
No "purpose-built tokenizer beats cl100k" claim is supportable until 116.9 trains and locks the v0.4
tokenizer; the Phase-3 gate anchors on cl100k = 242,427 on this exact sample. Cross-language density
(toke vs Python under cl100k) is a separate, informational number — see the KERN review
(`docs/about/reviews/kern-2026-08.md`): on the 60 Gate-1 tasks toke/Python ≈ 1.76 under cl100k.

---

## 2026-09-19 — web-serving baseline (story 134.6, PRE-uplift)

**What this is.** The first measurement of toke's HTTP stack serving a real
site. It exists to source or withdraw the two latency claims 132.22 flagged.
Harness, method and every caveat: `toke-ooke/bench/serving/README.md`; data:
`toke-ooke/bench/serving/results/2026-09-19.json`; narrative:
`toke-ooke/bench/serving/RESULTS.md`. Reproduce with
`python3 toke-ooke/bench/serving/run_serving.py --allow-load --site-snapshot <dir>`.

**Read these four caveats before citing any row.**

1. **Loopback, not the internet.** Every latency here is server-side on
   `127.0.0.1`: no DNS, no TLS handshake, no network RTT, no CDN — the terms
   that dominate a real visitor's TTFB. These numbers bound *service time*, and
   a user-observed TTFB is **not** measured and not measurable this way.
2. **Loaded machine.** `Mac14,10`, 12 CPUs, 16 GB, macOS 26.5.1. A background
   process permanently pins a core, so the 1-minute load average floor is ~5;
   it was 5.4–7.1 during the measured phases and `load_warning: true` is stamped
   on every row. Latencies are an upper bound and throughput a lower bound
   relative to an idle machine. Not the production Lightsail host.
3. **`ooke` is not the row that served the site.** The site is served by the
   `website` binary (`toke-website`, built on `std.http` directly). `ooke-toke
   serve` **could not serve the toke website at all** — it hung after route
   registration and needed `SIGKILL` (same area as the 132.20 / 134.8 RT005
   blocker). The `ooke` rows are its own 3-page `testproj` scaffold, whose pages
   are rendered once at startup and served from memory.
4. **Comparison scope.** The reference is `caddy file-server` v2.11.3 over the
   same `build/` directory, the same bytes, the same machine, the same session
   and the same client. It proves whether toke's server is in the same class as
   a mainstream production static file server for a plain file over loopback.
   It proves nothing about template rendering (caddy cannot render a `.tkt`),
   real networks, TLS, HTTP/2, compression, production hardware, or sustained
   traffic — the longest load window here is 3 s.

### Latency and throughput

| Metric | `website` (real site) | `ooke` (testproj) | caddy (reference) | Basis |
|---|---:|---:|---:|---|
| Cold start, launch → first byte of first 200 | **16.64 ms** [16.00, 18.52] | **11.87 ms** [11.60, 12.19] | 54.23 ms [52.50, 56.78] | median of n=20 fresh processes, bootstrap CI95 |
| TTFB, static file, 63,058 B | **0.194 ms** median / 0.301 p95 | — | 0.497 median / 0.906 p95 | n=150 fresh connections, connect included |
| TTFB, page rendered per request, 63,058 B | **0.422 ms** median / 0.581 p95 | — | n/a (cannot render) | n=150 fresh connections |
| TTFB, API route (in-memory JSON, 58 B) | **0.142 ms** median / 0.174 p95 | 0.155 / 0.208 | n/a | n=150 fresh connections |
| TTFB, service time on a reused connection | 0.027–0.311 ms median | 0.027–0.029 ms | 0.215–0.246 ms | n=1,000 per route |
| Throughput, static 63 KB file | **3,294 rps** @ c=8 | — | 7,139 rps @ c=8 | keep-alive, 3 s/level, server restarted per level |
| Throughput, API route | **31,863 rps** @ c=64 | 26,689 @ c=2 | n/a | as above |
| Latency stability, static 63 KB, c=1→128 | p50 **0.185–0.227 ms** (flat) | — | p50 0.250 → **34.6 ms** (p95 193 ms) | same sweep |
| Resident memory, idle | **10.3 MB** (3 procs; parent 6.4 MB) | **3.8 MB** (5 procs; parent 1.5 MB) | 41.9 MB (1 proc) | sum of `ps` RSS over the process group, 1 s after first 200 |
| Resident memory after 20,000 requests, 58 B constant response, one connection | 10.3 → **36.0 MB** | 7.7 → **37.4 MB** | 42.0 → **48.9 MB** | single keep-alive connection |
| Resident memory, peak across the c=1→128 sweep | **718 MB** | 106 MB | 64 MB | max of 100 ms RSS samples |
| Binary size | **929,624 B** | **879,928 B** | 46,162,978 B | `stat`, sha256 in the results file |
| Clean build, `make clean && make` | **10.83 s** | **9.93 s** | — | n=1, throwaway copy, pinned tkc 2.8.0, machine at load ~15 |

### Findings the baseline hands to other stories

- **Memory grows with requests served.** RSS climbs monotonically — about
  **1.3 KB per request** (`website`) and **1.5 KB per request** (`ooke`) — even
  when the response is a 58-byte constant string held in memory. caddy over the
  same 20,000 requests moves 42.0 → 48.9 MB and stops. On larger responses the
  figure rises and falls (allocator churn, peaking at 668 MB), so only the
  constant-response routes are evidence of growth rather than high-water. For
  **134.2 / 134.4**.
- **~1 MB is allocated and zeroed per request.** `http.c:731-740` mallocs
  `max_header + max_body + 8` = 1,056,776 B per connection
  (`HTTP_DEFAULT_MAX_BODY_SIZE` 1 MiB, `http.h:167-169`) and `memset`s the whole
  buffer on **every** request in the keep-alive loop — consistent with the
  measured 27 µs floor on reused-connection service time. For **134.4**.
- **A hard-coded per-IP connection limiter.** `http.c:664-701`: 200 connections
  per 60 s per source IP, applied per TCP connection, keyed on the socket peer
  with no `X-Forwarded-For`, one table per forked worker. Measured: 396 fresh
  connections in 0.057 s, then HTTP 429, full recovery after 62 s. Behind a CDN
  every connection arrives from a small set of edge addresses. For **134.2 /
  134.8**.
- **Neither toke server exits on `SIGTERM`** — `SIGKILL` was required in every
  trial. caddy exits cleanly. For **134.2**.
- **Rendering costs 2.2×.** `/` and `/index.html` are the same 63,058 bytes;
  rendering the `.tkt` per request costs 0.23 ms more than reading the finished
  file (0.422 vs 0.194 ms median). For **134.4**.
- **No real-site ooke number exists.** Blocked on **134.8**.

---

## 2026-08 — **no model gate ran.** August produced a corpus-quality freeze, not a gate result

**This is the entry Epic 132 criterion 6 must cite for "the August gate result", and the
honest answer is that there is no August gate number to cite.** The M3 milestone line in
`PROJECT_STATUS.md` ("week-12 GO/NO-GO mid-August") is a *plan*, not a result. Nothing was
trained, fine-tuned or evaluated as a model in August 2026: every Epic 128 training story
(128.1–128.15) is still `planned` and compute-gated, and the last — and only — trained-model
evaluation on record remains **Gate 2, 2026-05-22** (the v0.3 QLoRA Qwen 2.5 Coder 7B, rows
above). **Do not manufacture an August gate number, and do not present the August work as a
model result.**

What August actually delivered, and what may be claimed for it:

| Date | Deliverable | Measured on | Number | Caveat |
|---|---|---|---|---|
| 2026-08-19 | **Training-data freeze** (Epic 129.6; record of source `toke-corpus/regen/AUDIT_129.md`) | v0.4 regen corpus, 23,382 records, under tkc **toke 2.8.0** | **14,727 pass all tightened gates**; 8,531 not-executable (no harness); 124 driver-limit; **test_fail 0, build_fail 0** | Data quality, not model quality. "Pass" = compiles + builds + exact test match + exit 0 + no extra output + idiom ≥ 0.6 + structure within rubric. It says nothing about what a model can generate. |
| 2026-08-19 | Library re-verification (129.3) | 1,583 library programs | **1,583/1,583 PASS** all gates (incl. gazeta 123) | Hand-written/curated library, not model output. 597 orphan solutions outside the manifests: **239 compile-fail (40%)** — excluded from training. |
| 2026-08-19 | A-category test coverage (129.7) | 631 A-category base tasks | 3–5 **execution-verified** test cases each; 2,894 A-side records executed for the first time | Exposed 1,100 failures that were then repaired (129.5). Before this, all 10,116 A-category specs had **zero** test cases — they had never been verified at all. |
| 2026-08-19 | Repair/compaction waves (129.4/129.5) | audit-flagged records | **2,639 records repaired or rewritten**; idiom-below-floor 0; fn-bytes p99 622 → 501 | Every replacement independently re-audited before banking; originals archived. |
| 2026-08-12→19 | Repo cleanup (Epic 130) | 15 repos | 33G → ~12G; every repo committed | Infrastructure, no metric content. |

**The August freeze has since been reopened.** Epic 131 reopened it on 2026-09-18; the frozen
state is preserved byte-for-byte (`freeze-129-20260819`) and the successor freeze will be
`AUDIT_131.md`. So even the corpus numbers above are a *superseded* snapshot, and the
September findings below show why.

**One-sentence form for downstream copy (132.2/132.3):** *"August 2026 produced a
training-data quality freeze — 23,382 audited v0.4 corpus records, 14,727 passing every
execution gate, and 1,583/1,583 library programs — not a model gate; the most recent model
gate remains Gate 2 of 2026-05-22 (100% compile-Pass@1, 55.6% functional on a set whose
200-eval half may be corpus-derived, on a v0.3-trained model; its PASS was withdrawn on
2026-11-15), and no v0.4-native model has been trained."* (The caveat and the withdrawal
were added 2026-11-15, owner decision D4; copies made before then lack them.)

---

## 2026-09 — post-freeze findings (Epic 131 / 133)

These are the numbers now available to Epic 132. All are **compiler-and-corpus**
measurements under tkc **toke 2.8.0**; none is a model evaluation.

| Date | Evaluation | Measured on | Result | Caveat |
|---|---|---|---|---|
| 2026-09-19 | **Pattern/conformance sweep** (131.13) | all 23,382 regen records + 1,583 library programs, 18 tests, `regen/pattern_sweep.py` | regen buckets **EXEMPT 1,678 · AUTO 643 · AGENT 1,197 · LEAVE 14,215 · REGEN 5,649**; library **AUTO 53 · AGENT 1,272 · LEAVE 258**. Top savings by Σ estimate: `str-interp-vs-join` 7,896, `iter-map` 2,748, `str-build-loop` 2,342 (proxy8k tokens). AGENT saving p50/p90 = **4/16 tokens**. | Savings are **proxy8k** estimates on `--min`+masked text, not cl100k and not a published reduction. "AGENT/AUTO" is a rewrite backlog, not a defect rate: 14,215 records needed no change. tkc sha `936ce131` on every row. |
| 2026-09-19 | **A-ERR error-union gaming scan** (131.42) | 576 A-ERR / error-union single_function records, `regen/err_union_check.py`, verdicts from the driver run | **429 records across 69 bases are gamed** (175 more than a text search found): 389 `target_returns_str`, 40 `wrapper_returns_str`; 424 build the harness's `{'err': …}` marker as a literal, **5 construct it at run time from string operations**. Correct: **147**. `wrong_return_type`: **0**. | The generation model learned to defeat a literal-matching test. This is the clearest evidence in the project that **passing a test is not evidence of correctness when the test can be gamed** — it directly qualifies any "% pass" figure taken from the corpus. All 429 routed to the 131.15 rewrite wave; a hard `return_type` gate now blocks the shape. |
| 2026-09-19 | **a_tests re-authoring recheck** (131.47) | 336 records of the 54 re-authored packed-arity bases | **pass 249 · fail 68 · driver_fail 19**; 40 previously-failing records **resolved**, 0 regressed | The 68 failures are the finding: records that only ever "passed" against wrong-arity or gamed tests and are **genuinely wrong** against correct ones (→ 131.49). Same lesson as 131.42: the test, not the record, was the weak link. The 19 driver_fails are a pre-existing driver limit (map inputs), not record faults. |
| 2026-09-19 | **Gate-1 60 v0.4 re-delivery** (133.4 Part A) | the 60 KERN-benchmarked task ids, `toke-eval/docs/gate1-60-v04.md` | **60/60 `tkc --check`, 60/60 hidden tests** (120 cases each), lint 0/0. Tokens (cl100k of `--min`, 60 programs): **4,787** (o200k 4,778; 11,537 bytes) vs Kern 3,012 / Python 3,565 / old toke 6,347. **toke/Python 1.34× [1.22, 1.48]** (was 1.76×); Kern/toke 0.63 (was 0.48). | **Hand-written, not model-generated** — 27 ids are pure `--migrate` output, 33 were hand-repaired. It measures what the *language* can express, not what a *model* produces; see `docs/about/toke-eval-drift-decision.md` for what this set may and may not claim. toke/Python is a cross-language density ratio (TEMSpec §2.3), not a reduction. |
| 2026-09-19 | **v0.4 sample side-by-side** (132.0(b)) | 4 execution-verified toke/Python pairs, all lanes | `docs/about/samples-v04.md` + `.json` — cl100k: toke 344 vs Python 264 (**1.30×**); bytes 693 vs 753 (0.92×); proxy8k on the toke side 178 | **Superseded 2026-12-23 by the 127.473 re-cut below.** N = 4, illustrative only. `proxy8k`/`tokenizer_v03` are toke-trained and must **never** be applied to the Python side for a comparison. Replaces the v0.3-era "42% reduction vs Python" site copy, which compared two different tokenizers. |
| 2026-12-23 | **v0.4 sample re-cut** (127.473) | the same 4 pairs; `vowels.tk` now reads `t.charat(i)` (the receiver `t.slice(i;i+1)` it used is `str!$sliceerr` from 127.462 and fails `--check`); the other three are unchanged | `docs/about/samples-v04.md` + `.json` — cl100k: toke **338** vs Python 264 (**1.28×**); o200k 343 vs 264 (1.30×); Qwen2.5-Coder 358 vs 268 (1.34×); bytes 689 vs 753 (0.92×); proxy8k on the toke side 169. vowels alone: cl100k 106 → 100 | N = 4, illustrative only; same lane rules as the row above. Measured with `scripts/about/samples_v04.py`, every pair execution-verified, tkc and tokenizer sha256 in the JSON. |

**What is still NOT measured (unchanged):** no v0.4-native model exists; no model has been
trained since April 2026; every functional-correctness number on this page is v0.3-era.

## 2026-11-23 — the 60-task ratio against minified Python (story 132.155)

The 1.34× in § Canonical wording is measured against the Python side of KERN's 60 pairs as
`ast.unparse` prints it (formatted, with type hints and the JSON-CLI wrapper;
`docs/about/reviews/kern-2026-08.md` § Method). The 2026-11-15 positioning review reported
the same ratio against other treatments of that Python. One of them can be sourced from
committed measurements, and only that one is recorded here.

| Metric type (TEMSpec) | Tokenizer | Baseline (Python treatment) | N | toke | Python | Ratio |
|---|---|---|---|---|---|---|
| Cross-language density (§2.3, informational) | cl100k_base | the same 60 programs through python-minifier 3.2.0 (locals renamed, globals kept) | 60 | 4,787 | 2,892 | **1.66×** — toke costs more |
| Cross-language density (§2.3, informational) | o200k_base | the same, as above | 60 | 4,778 | 2,945 | **1.62×** — toke costs more |

Sources: the toke side is the 133.4 re-delivery row in § 2026-09 (hand-written v0.4,
`tkc --min`, `toke-eval/docs/gate1-60-v04.md`); the Python side is the `totals` of
`docs/about/reviews/kern-2026-08.repro.json` (story 133.1, tiktoken 0.14.0, 2026-09-18),
whose 60 `per_task` rows sum to the same figures. The ratio is the quotient of those
committed totals, recomputed on 2026-11-23.

**Caveats.** Point ratios only: no confidence interval, because the per-task v0.4 toke counts
are not committed in this repository, so a paired bootstrap cannot be run from it. Same
hand-written-not-model-generated caveat as the 133.4 row. The two sides were tokenized a
day apart, by separate scripts.

**Not recorded, because no committed measurement or runnable script in this repository
holds them:** the review's ratio against Python as committed (readable, blank lines),
against Python with type hints removed, on 1,123 larger model-written pairs, in raw bytes
(the committed Python figure is characters, not bytes), and its 59-task v0.3 → v0.4 figure
(needs per-task v0.4 counts). None of these may be quoted until it is added here with its
fields. The review's note that the 3,565 denominator is a constant copied into the 133.4
measuring script stands for that script; the same figure is also the sum of the 60
committed per-task rows of the 133.1 reproduction, which tokenized the programs itself.

## 2026-12-24 — edit-format survival and patch size (story 131.57)

Deterministic: no model was run. Source: `bench/edit/results/20261224.json`, produced by
`bench/edit/run_edit_bench.py` (sha256 recorded in the file) with tkc 3.2.0
built at toke main `11b12292`. It replaces the 2026-12-23 run, whose applier split two-character
operators and float literals. N = 2,634 edit pairs from 689 git-tracked `.tk` files of this repository
(623 literal, 592 insertion, 566 deletion, 507 rename, 257 `--lint --fix`, 74 pattern
rewrites, 15 `--migrate`); 2,619 of them have a `--min` layout and 225 an `--fmt` layout
(story 131.157). Tokenizers informational; no verdict depends on them.

| Metric | Tokenizer | Baseline | N | Result |
|---|---|---|---|---|
| Patch applied to another layout gives the intended program (`tkc --min` equal), `srw` | none | — | 6,138 crossings | 6,128 ok, 10 refused, 0 wrong |
| Same, byte spans (`span`, the lint fix shape), readable to `--min` | none | — | 2,619 | 395 ok, 536 refused, 1,688 wrong |
| Same, unified diff 3 context (`udiff3`), readable to `--min` | none | — | 2,619 | 80 ok, 2,539 refused, 0 wrong |
| Median patch size, `srw`, as written / `--min` | cl100k_base | — | 2,634 / 2,619 | 26 / 25 tokens |
| Median patch size, `srw`, as written / `--min` | o200k_base | — | 2,634 / 2,619 | 27 / 26 tokens |
| Median patch size, whole file, as written / `--min` | cl100k_base | — | 2,634 / 2,619 | 156 / 143 tokens |

Caveat: these measure what a dialect does once written. Whether a model writes it correctly
is not measured (story 131.156); no claim about model edit accuracy may cite this section.

## 2026-12-24 — tkc --compress on JSON records (story 131.168)

Deterministic: no model was run. Token counts of generated record sets, each as compact
JSON (`JSON.stringify(records)`), as pretty-printed JSON (indent 2) and in the form
`tkc --compress` writes (branch `feature/compress-json-records`), made with gpt-tokenizer
4.1.2 as toke-mcp installs it. N is the number of records in one input; each row is one
input, and the baseline is the same records as JSON. Record `i`, from 0:

- one key: `{a:i+1}`
- long keys, numbers: `{customer_id:i+1, order_total_amount:((i*7919)%100000)/100,
  items_in_basket:(i*7)%12, days_since_last_order:(i*13)%90}`
- long values: `` {id:i+1, t:`Order ${i+1} was delivered late to ${C[i%5]}, and ${P[i%5]} asked
  for a refund of the shipping cost.`} `` on one line, with `C` = Oslo, Rome, Lima, Perth,
  Kyoto and `P` = Alice Moore, Bob Tan, Carla Diaz, Dev Patel, Erin Walsh
- many flags: `{id:i+7, active:true, verified:true, admin:false, deleted:false, locked:false,
  public:true, archived:false, pinned:true, starred:false}`

| Records | N | Tokenizer | Pretty JSON, tokens | Compact JSON, tokens | Compressed, tokens |
|---|---|---|---|---|---|
| one key | 1 | cl100k_base | 13 | 6 | **10** (more) |
| one key | 2 | cl100k_base | 24 | 10 | **12** (more) |
| one key | 5 | cl100k_base | 57 | 22 | 18 |
| one key | 20 | cl100k_base | 222 | 82 | 48 |
| one key | 200 | cl100k_base | 2,202 | 802 | 408 |
| long keys, numbers | 1 | cl100k_base | 43 | 27 | **32** (more) |
| long keys, numbers | 2 | cl100k_base | 86 | 54 | 42 |
| long keys, numbers | 5 | cl100k_base | 215 | 135 | 72 |
| long keys, numbers | 20 | cl100k_base | 860 | 540 | 222 |
| long keys, numbers | 200 | cl100k_base | 8,598 | 5,398 | 2,020 |
| long values | 1 | cl100k_base | 39 | 30 | **33** (more) |
| long values | 2 | cl100k_base | 76 | 58 | 56 |
| long values | 5 | cl100k_base | 187 | 142 | 125 |
| long values | 20 | cl100k_base | 742 | 562 | 470 |
| long values | 200 | cl100k_base | 7,402 | 5,602 | 4,610 |
| many flags | 1 | cl100k_base | 70 | 45 | 40 |
| many flags | 2 | cl100k_base | 138 | 88 | 51 |
| many flags | 5 | cl100k_base | 342 | 217 | 84 |
| many flags | 20 | cl100k_base | 1,362 | 862 | 249 |
| many flags | 200 | cl100k_base | 13,602 | 8,602 | 2,229 |

So a single record can take more tokens or fewer: one with several `true`, `false` or `null`
fields took fewer, though its form is 7 bytes longer.

Records chosen because they do worse, found by a sweep of 33 kinds of value under 16 keys.
Their forms are shorter in bytes than the compact JSON from the second or third record on,
and still take more tokens for longer, the last for as many records as were counted:

- negative numbers: `{delta:-(i+1)}`
- paths: `` {path:`/usr/lib/f${i}`} ``
- two short strings: `{name:P[i%4], city:C[i%4]}` with `P` = Ann, Bob, Cho, Dev and
  `C` = Oslo, Rome, Lima, Perth
- empty key: `{"":-(i+1)}`

| Records | N | Bytes, compact JSON -> compressed | Tokenizer | Pretty JSON, tokens | Compact JSON, tokens | Compressed, tokens |
|---|---|---|---|---|---|---|
| negative numbers | 1 | 14 -> 21 | cl100k_base | 13 | 6 | **12** (more) |
| negative numbers | 2 | 27 -> 24 | cl100k_base | 24 | 10 | **15** (more) |
| negative numbers | 3 | 40 -> 27 | cl100k_base | 35 | 14 | **18** (more) |
| negative numbers | 5 | 66 -> 33 | cl100k_base | 57 | 22 | **24** (more) |
| negative numbers | 6 | 79 -> 36 | cl100k_base | 68 | 26 | **27** (more) |
| negative numbers | 7 | 92 -> 39 | cl100k_base | 79 | 30 | 30 (the same) |
| negative numbers | 20 | 272 -> 90 | cl100k_base | 222 | 82 | 69 |
| negative numbers | 200 | 2,893 -> 912 | cl100k_base | 2,202 | 802 | 609 |
| paths | 1 | 24 -> 31 | cl100k_base | 16 | 10 | **14** (more) |
| paths | 2 | 47 -> 45 | cl100k_base | 30 | 17 | **20** (more) |
| paths | 3 | 70 -> 59 | cl100k_base | 44 | 24 | **26** (more) |
| paths | 5 | 116 -> 87 | cl100k_base | 72 | 38 | 38 (the same) |
| paths | 6 | 139 -> 101 | cl100k_base | 86 | 45 | 44 |
| paths | 7 | 162 -> 115 | cl100k_base | 100 | 52 | 50 |
| paths | 20 | 471 -> 308 | cl100k_base | 282 | 143 | 128 |
| paths | 200 | 4,891 -> 3,109 | cl100k_base | 2,802 | 1,403 | 1,208 |
| two short strings | 1 | 30 -> 37 | cl100k_base | 21 | 12 | **16** (more) |
| two short strings | 2 | 59 -> 50 | cl100k_base | 40 | 21 | **22** (more) |
| two short strings | 3 | 88 -> 63 | cl100k_base | 59 | 30 | 28 |
| two short strings | 5 | 147 -> 90 | cl100k_base | 97 | 48 | 40 |
| two short strings | 6 | 176 -> 103 | cl100k_base | 116 | 57 | 46 |
| two short strings | 7 | 205 -> 116 | cl100k_base | 135 | 66 | 52 |
| two short strings | 20 | 586 -> 290 | cl100k_base | 382 | 183 | 130 |
| two short strings | 200 | 5,851 -> 2,676 | cl100k_base | 3,802 | 1,803 | 1,210 |
| empty key | 1 | 9 -> 16 | cl100k_base | 12 | 5 | **10** (more) |
| empty key | 2 | 17 -> 19 | cl100k_base | 22 | 8 | **13** (more) |
| empty key | 3 | 25 -> 22 | cl100k_base | 32 | 11 | **16** (more) |
| empty key | 5 | 41 -> 28 | cl100k_base | 52 | 17 | **22** (more) |
| empty key | 6 | 49 -> 31 | cl100k_base | 62 | 20 | **25** (more) |
| empty key | 7 | 57 -> 34 | cl100k_base | 72 | 23 | **28** (more) |
| empty key | 20 | 172 -> 85 | cl100k_base | 202 | 62 | **67** (more) |
| empty key | 200 | 1,893 -> 907 | cl100k_base | 2,002 | 602 | **607** (more) |

Caveat: generated data. What a real record set saves depends on its keys and values;
toke-mcp's `toke_analyse` measures any one input. Whether a model reads the compressed form as
well as it reads JSON is not measured, and no claim about that may cite this section.
