---
title: Owner decisions and actions — 2026-11-12
---

# Owner decisions and actions — 2026-11-12

This register lists every decision or action in the workspace that is waiting on the owner on
2026-11-12, with the options, the evidence, a recommendation, what it unblocks, and how urgent it
is. It replaces docs/owner-decisions-2026-10-01.md as the live list. That file stays as the record
of what was decided on 2026-10-01.

Sources: every open row in `docs/progress.md` at toke main `c26c1623` that is blocked on the owner,
awaits an owner review, or was decided but not carried out; the batch row files
`~/tk/tmpwork/Z1*_rows.json` and `Z1*_new.json` (Z100–Z146, several not yet merged or filed);
`~/tk/tmpwork/HANDOFF-2026-11-09.md`; and the 2026-11-09 run checkpoint. Before it was listed, each
item was checked against main or its branch to confirm it is still open. Numbers were re-measured
where that was cheap (marked **re-measured**); the rest are quoted from the row or batch report
named in the item.

**Answers recorded 2026-11-15:** the items in "Answers recorded" below are decided. Every other item still carries a recommendation only.

**How to use this:** answer an item with its number and a letter (e.g. "1.2 a", or "1.2 rec" to
accept the recommendation). The main thread then records the decision in the row, lifts the block
and schedules the work.

**Urgency key:** **critical path**: it blocks the corpus → tokenizer → Gate 2 chain or the loke
release hand-off. **Quality**: a silent wrong result, a live wrong claim, or a security gap.
**Cosmetic**: a consistency or wording matter.

**Branch note (updated 2026-11-12, late):** batches Z131, Z133 and Z135–Z144 and Z146 are merged
into toke main (`integrate/z-wave-1110b`; conform 516/0) and their rows, with IDs 127.340–127.351,
131.117 and 136.82, are filed. Z132 (135.18) and Z145 (127.342) sit together on
`integrate/z-wave-1112c`, held for 1.14 and 1.15.

---

## Answers recorded 2026-11-15

The owner approved the decision plan of 2026-11-15, which accepted the "decide now" answers below.
Each was researched against the tree and red-teamed by a second agent first (workflow
`wf_23130273-504`). Every other item in this register is still open; the plan's recommendations
for them are recorded in the item rows of `docs/progress.md` as recommendations only.

| Item | Answer | Rows |
|---|---|---|
| 1.1 | **(a) migrate, then flip.** The semantics were settled by 127.30. Port the std half of the Z92 patch (`tmpwork/Z92/full_std_union.patch`) onto main with the 127.323 positions. The `$err` filler lives only in an internal migration script for the toke tree, toke-test-programs and ooke: never a `--fix` rule, never the E4031 `fix` field, never corpus records. Measure with the real checker in one batched pass. Vehicle: toke 3.3.0 (R1). | 127.319, 127.323 |
| 1.2 | **(a) refuse** `==`/`!=` with an array operand (E4031, the 138.9 block). `fix` only when the other operand is the literal `@()` and the operand has array type (`x.len==0` / `x.len!=0`); none for a handle, a str or two named arrays. The three regen records whose banked output came from the defect (A-ARR-0033v2, A-ARR-0090v2, MIG-P2-A-A-ARR-0010v2) go through correctness repair. Ships in the next release; not held for 1.1. | 138.20 |
| 1.6 | **(a), ratified as shipped:** an array has no `.concat` method (E4036); `a+b` is the one spelling. Five records cited this answer before it was recorded. | 127.318, 127.358, 127.359 |
| 4.1 | **(a) waive** the --min-bytes and proxy-token gates where a row's merged patches meet a declared, tested correctness set (regen: 131.42, 131.43, 131.67, 131.105, 131.106, 131.111, 131.114; library: 131.106, 131.117), recorded as `size_gate_note: waived(<story>)` with the byte delta. | 131.108, 131.15, 131.17 |
| 4.2 | Map nested-if-ladder to cond-elif-chain form b, deterministic, judge weight **0.02**. Scan the 641 rows' style mandates first and add `MANDATE_EXEMPTIONS` where a mandate asks for nesting. | 131.107 |
| 4.3 | **(a)** exact match plus an allowlist of i32→i64 and u32→u64/i64 only, each justified by identical stdout. Mismatches go through a new route_merge patch that joins the 4.1 correctness set. | 131.99 |
| 4.7 | **Defer GPU spend explicitly.** Trigger: the 131.29 export exists, Lane A is scored on BENCH-128 and published at G0 (128.17), and a named trained lane has a written §7.1 case. Review date: G0 + 2 weeks, when the owner approves a capped spend for one named lane or records NO-TRAIN under training-reset-128 §7.3. | 128.4 |
| 4.11 | **(d) amend patterns protocol §6:** forms proven to lower to identical code are tied, and a tie keeps the incumbent, so `.append` stays canonical. toke-spec-v0.4 §J's example changes so it no longer teaches a non-canonical accumulator. | 127.437, 127.440 |
| 5.2 | **(a), executed:** toke v3.2.0 released 2026-11-15 (`ea7ddf22`), without 138.20. | 138.17 |
| 3.8 | Owner action, now: state the Stripe key roll date and the request-log review outcome (roll it now if it never happened); then, with owner approval, delete the stale ref and gc. | 130.21 |
| 3.9 / 6.7 | One owner cloud inventory (Lightsail and EC2 instances, static IPs, key pairs, snapshots): delete the workers and stale hosts, rotate the website host's key, confirm the firewall admits only Cloudflare ranges. toke-web history (31adaab..c812cd9) carries an old host address and key filename; the tree is clean. No history rewrite (AGENTS §7.5). | 130.22, 130.25 |
| 6.6 | Enable GitHub private vulnerability reporting on every public repo, then Cloudflare Email Routing for security@. | 100.0 |
| 5.3 | Send the loke reply now, after its corrections (138.32 paragraph, PKCE padding note, the 127.452 ask, the 1.1 release vehicle). | 138.17 |

**Answers outside the item list (same approval):**

- **R1 release vehicle:** the acceptance batch (1.1, 1.2, 1.3, 1.9, 4.3, 127.360, 1.15, 2.4 as each is answered) ships in **toke 3.3.0**, cut from the main commit that carries it. **ooke 3.0.1 ships first**, with `run.tk`/`build.tk` migrated to spellings valid on 3.2.0; Homebrew ooke moves with or before tkc.
  *(Order replaced by the owner 2026-12-24: **toke 3.3.0 is released first, then the matching ooke.** 127.596 changed `process.wait` to `i32!$waiterr`, so no single ooke source builds on both toke 3.2.0 and 3.3.0. Homebrew: the `tkc` and `ooke` formulae move together, once the matching ooke is out. The rest of R1 stands.)*
- **R2 corpus repair route for 1.1:** agent repair only, with a catalogue pattern for single-character reads through `str.charcode` (no union). No mechanical filler rewrite.
- **R3 131.15 pin:** not v3.2.0. Land the batch on main, measure once, cut a `corpus_pin` from that commit (131.103 convention), re-prep 131.15 once.
- **D7 kill rules F1–F6:** the owner is the decider; each verdict is computed by its story's script and published whatever it shows. Dates: F6 2027-01-31; F2 2027-02-28; F1 static half 2027-02-28, generation half 4.7 trigger + 8 weeks; F5 = 131.19 done + 6 weeks (backstop 2027-04-30); Lane A G0 2027-04-30; F4 = G0 + 6 weeks, with Lane A pre-named and a ratio CI. Conditional on the corpus-batch items being answered by 2026-11-30.
- **132.7:** ratify the positioning brief once, as v2 merged with the 2026-11-15 review, before any registry text is published. Keep the 19-word one-liner; drop "compact to emit" and "compact in whatever unit"; §3's numbers become pointers to metrics-baseline; delete its PENDING entry in `check_metrics_claims.py`.
- **D3 (amends the 2026-09-22 ruling in 128.19):** Gate 1 criterion 1 reads "Recorded as met on 2026-04-03 at 12.5%, a tokenizer-vs-tokenizer figure: the 8K purpose-built toke BPE against cl100k_base on the same toke text. Withdrawn as a gate measure 2026-09-19 (TEMSpec §8.1). Against Python, the comparator named in the 2026-03-27 proposal, a reduction is not shown." The verdict stays NOT PASSED.
  *(Corrected 2026-11-15: "held-out" removed, a transcription error; the 12.5% was measured on the tokenizer's training corpus, `docs/decisions/gate1-decision.md`.)*
- **D4:** withdraw the Gate 2 PASS of 2026-05-24 in a dated `docs/decisions/gate2-decision.md` ("no standing verdict"), folding in Gate 3 (void, never ran). 55.6% is not restated without the possibly-corpus-derived caveat.
- **D-rel-1:** edit the published v3.2.0 release body: correct the signing statement (the signature and SBOM cover a CI rebuild, not the archives), link the breaking-change table, and state the glibc ≥ 2.38 and macOS 15 floors.

**Answers recorded later on 2026-11-15 (loke's third handoff).** loke's handoff of 2026-11-15
(`loke/docs/upstream/handoff-2026-11-15.md`, drafted, not sent) asked for these. The owner answered
each when asked directly; the recommendation in each case was the register's own.

| Item | Answer | Rows |
|---|---|---|
| 2.1 | **(a) opt-in controls on the HTTP client, defaults off:** a whole-request deadline covering connect, TLS handshake, headers and body, and a body cap that stops the read and answers `$err` for an over-cap body (as 138.23 does for a short one). Defaults are revisited at the next major. One spec amendment with 2.2 and 2.3, which also corrects the per-read `timeoutms` documentation (138.34); it ships in the first release it is ready for. | 138.24, 138.34 |
| 2.2 | **A client option `connectaddr`** (connect to a caller-checked address while SNI and certificate verification use the URL's host) **plus `net.resolve`** returning every address, gated by the `net` capability. Same amendment. | 138.25 |
| 2.3 | **Accept as proposed:** `http.getheaders(url;headers)`, typed like `http.postheaders`, with 138.8's header rules (Host and Content-Length reserved, CR/LF refused). Same amendment. | 138.27 |
| 3.4 | **Accept D1–D4** of `docs/decisions/138.19-scoped-capability-grants.md` as written; **D5** (OS-level enforcement) becomes its own story. | 138.19, 138.44 |
| T-67 (new) | **Checker and runtime.** `--check` refuses an integer other than the literal `0` where an opaque std handle or a runtime C string is read, in std slots and in user parameters declared `$handle`; and the process runtime answers a handle it did not create as it answers NULL (-1, `$err`, false). Breaking for code that carries handles in an `i64`: loke's helpers move to `h:$handle`, which is valid on 3.2.0. | 138.35, 138.36 |

**1.12 is overtaken rather than answered.** Measured on v3.2.0 (2026-11-15): `$handle` already names
the type in a parameter (`f=waitfor(h:$handle):i64` checks, and a str argument to it is E4031);
`h:handle` is E2005 only because a v0.4 type takes the `$` sigil. What loke needed from 1.12 (b),
call sites of its own helpers judged, comes from the T-67 answer.

## Decide these first

These block the most work. 1–3 sit on the corpus critical path (131.15 → 131.16/131.17 → 131.19 →
131.27 → 131.29 → the Epic 128 lanes). 4–5 block the loke hand-off. 6 is the only blocker on Gate 2
compute.

1. **4.1 (131.108) size gate for correctness repairs** and **4.2 (131.107) nested-if-ladder judge
   weight.** Both are named as blocking the 131.15 agent wave. The 2026-10-01 hold (Epic 127 at
   zero P0) is met: there is no open 127.x row at P0 on main. §4.1 of the 2026-10-01 register was
   accepted, so these two are what still stop the launch.
2. **1.1 (127.319 + 127.323) enforce stdlib `T!E` returns.** This is a breaking change that
   rejects 1,370 files at the measured point. If it lands *after* the corpus waves, the banked
   corpus has to be swept again. Decide its order relative to 131.15 now.
3. **4.3 (131.99) return-type gate** and **1.3 (127.334) uppercase identifiers.** Both change
   which records are accepted, so the 131.15 re-prep should run after they are decided.
4. **5.1 push + tags** and **5.2 (138.17) a release past v3.1.0.** The loke fixes on main
   (T-55, T-62, and 138.21–138.33) reach loke only through a tag. 138.7 (ooke rc tag), 132.27
   (homebrew checksums) and 132.122 (packaging) wait on the release too.
5. **1.2 (138.20) array `==`.** It is a silent wrong result, re-measured on main today. It should
   land before the release in 5.2 so that the tag carries it.
6. **4.7 (128.4) GPU spend: defer explicitly** (re-check, below). Lane A (128.10) needs no GPU;
   the trained lanes need the 131.29 export and a scored Lane A first.

## Re-check against the specification and intent (2026-11-13)

Every recommendation below was re-checked against toke's stated purpose (canonical.md §3:
small, strictly structured, canonical; cheap to constrain, cheap to verify, compact) and
the spec. The tests were: the closed alphabet (59 characters, lowercase, no `_`) and the
14 keywords; the grammar property of spec v0.4 §E (backtrack-free, never rescans,
lookahead of at most 3 tokens on an enumerated set of productions; toke is **not** LL(1),
a claim §E retired); one canonical form reproduced by `tkc --min`; no silent wrong
results; token, runtime and memory efficiency; and positioning §7, "the language base does
not move" (conformance fixes are fine; anything else needs a spec amendment).

**No recommendation adds a keyword, a character, a production or any lookahead.** Two
remove surface: 1.3 removes uppercase from identifiers (and must shrink `toke.gbnf`, which
admits `[A-Z]` today), and 1.4 (revised) refuses a second spelling.

**Revised recommendations** (the table rows below are unchanged; these supersede them):

- **1.1 — (a), ordered before 131.15.** It is a conformance fix: v0.3 §16 makes stdlib
  signatures normative and `str.tki` declares `i64!parseerr`; on main `s.toint("x")+1`
  yields 1. Measure the corpus, then flip before the wave, so one sweep suffices; drop the
  "after, with a sweep" option. The `$err:e 0` rewrite may be used by the `--fix` migration
  tool for the tree, ooke and toke-test-programs, never in the E4031 `fix` field (it is not
  deterministically correct, AGENTS §6) and never for corpus records, which go through the
  pipeline to get a real error arm.
- **1.4 — (b), not (a).** grammar.ebnf admits a trailing `;` in no list; the parser
  tolerates it in some (struct, array, match) and not others (arguments, parameters), and
  `tkc --min` keeps it, so it is a second spelling. Refuse it in type declarations with a
  deterministic `fix` (delete the `;`), and settle the existing tolerance as one question
  (127.360).
- **1.13 — a normative amendment, not a documentation fix.** memory-model.md is normative
  and promises per-function arenas; `{arena}` is a no-op today. Amend §1.1, §1.3 and §2.3
  under an amendment story, saying what `{arena}` and E5001 mean afterwards, and keep the
  explicit `{arena}` block as the ADR's first target (request-scoped release for servers),
  designed together with S1's never-freed sealed strings.
- **1.14 — accept the memory win, but do not merge yet.** 127.342 judges four positions
  only; struct, array and map literals still let a compact `[byte]` into `@f64`/`@i64`
  (out-of-bounds reads under 2.11(c)), and struct-literal fields are not type-checked at
  all (127.356, P0). Land 127.356 and 127.357 first, then re-measure whether `@i64` can
  skip the width test (which may recover the +35.8% `sum_array` cost), then sign off what
  remains.
- **2.1 — opt-in controls, in the existing `with` pattern:** `http.withdeadline(c;ms)` and
  `http.withmaxbody(c;bytes)`, defaults off; one spec amendment with 2.2 and 2.3, which
  also corrects `timeoutms` (per read, not per request; 138.34). A default cap would be a
  loud `$err`, not a silent break; defaults off still matches loke's ask.
- **2.2 — `http.withaddr(c;ip)`** (an IP literal; SNI and verification stay on the URL host;
  `$err` with `withproxy`) and `net.resolve(name:$str):@($str)!…` gated by `TK_CAP_NET`,
  with its error type defined in the amendment (`neterr` does not exist). Signatures use
  the spec's `@(…)` notation; `[`/`]` are outside the alphabet.
- **2.3 — flip the shape: `http.withheaders(c;headers)`, not a URL-taking `getheaders`.** A
  third GET entry point could not carry the 2.1/2.2 controls; a client option gives every
  client method headers, adds no request function, and still meets loke's T-58.
- **2.6 — add the install sandbox** (ADR-0004 §4) to the scheduled work, before any
  third-party package exists.
- **3.1 — holds, as a spec amendment;** settle whether `std.pqc` reuses `encrypt.keypair`,
  and consider ML-DSA alone as the first slice (no consumer for ML-KEM yet).
- **3.2 — split by role.** Servers (`servetls` family): TLS 1.3 minimum, no opt-down, as
  std.tls already is. Clients (http, llm): an explicit 1.2 floor, set in the http client
  too (it sets none today). A 1.3 client floor adds no post-quantum protection (RFC 8446
  §4.1.3 already stops downgrade) and only loses 1.2-only servers. Option (c)'s opt-down is
  not reachable from toke, so it would be new stdlib surface.
- **3.6 — holds, with conditions:** every `SSL_set_fd` (http server accept, HTTP/2 over
  TLS, tls.c, llm.c) moves to the guard first, `SIG_IGN` stays only where neither
  `SO_NOSIGPIPE` nor `MSG_NOSIGNAL` exists, and it is verified on Linux.
- **3.8 — also record the request-log review outcome** before deleting the ref.
- **3.9 — (a), and (b) is barred, not merely owner-gated:** AGENTS §7.5 forbids
  force-pushing `main`.
- **4.1 — holds, on the right basis:** patterns-protocol §5.1 (size is comparable only
  between forms that print the same output), not positioning §8 F2 (a falsification rule
  for 131.54, which has not run). Waive only on rows routed by a correctness rule, record
  the size delta in provenance, keep +16 bytes as a warning, and exempt the three 131.105
  records from the `single-use-let` charge.
- **4.2 — weight revised:** map and deterministic status hold; give the hint the hint band
  (0.02–0.05), not 0.15 — the ladder is token- and runtime-tied with form a, and
  "cond-elif-chain's weight" does not exist in the judge.
- **4.3 — holds;** the return-position allowlist must be justified by identical stdout
  (leave out `f32→f64`), and it is decided together with 1.1 for one re-prep.
- **4.4 — scope revised:** retire the Phase A path in `main.py`, `trial/runner.py` and
  `scripts/regenerate.py` (and their tests) in the same change, then archive the prompts.
- **4.6 — holds;** `_rusage_run` must also return `ru_utime+ru_stime` (it returns only wall
  time and max RSS); keep the RSS gate.
- **4.7 — defer explicitly now.** Positioning §8 F3 and §7: no lane advances without beating
  the no-training baseline, and Lane A (128.10) needs no GPU. There is also no v0.4
  training export yet (131.29). Trigger for spend: the 131.29 export exists, Lane A is
  scored on 128.15, and a trained lane has a stated case for beating it on cost per solved
  task. 4.8 defers with it.
- **5.1–5.3 — order revised.** (1) Secret scan, push `main` (a fast-forward) and the
  missing `v3.0.0` and `v3.1.0` tags (GitHub stops at v2.8.0; loke's pin 86c432da cannot
  be fetched from GitHub today). (2) Decide 1.2 and land 138.20 before the cut. (3) Do not
  let 138.24, 138.25 or 138.27 gate the tag: they are new API needing the 2.1–2.3
  amendment; loke has a curl workaround, and the reply says they are pending. (4) Leave
  127.342 out of the release notes unless 1.14 lands first. (5) Bump the version and fix
  canonical §5 in the same edit (132.141). (6) Gates, tag, push. (7) Re-run loke's
  reproducers against the tag, then send the reply.
- **5.4 — revised: absolute paths only.** Option (c)'s "clang on PATH" reverses 121.28 /
  §2.10. Search `TKC_CC`, the baked path, `xcrun --find clang` on macOS, then a fixed list
  of absolute paths; E9027 names each path tried.
- **5.5 — holds,** after fixing the deployed `llms.txt` (compiler line, twelve vs thirteen
  public repositories; 132.141).
- **5.7 — steps (1)–(4) hold; the Ollama readme and the HF upload wait for 6.2.** They
  restate Gate-2 figures that the 2026-10-01 §4.11 decision says may not be restated until
  that investigation is done, and `eval_results.json`'s `token_reduction` lacks its
  TEMSpec §6.3 fields.

**Holds as written:** 1.2 (refuse; the fix `x==@()` → `x.len==0` is deterministic), 1.3
(plus `toke.gbnf`, `m=T;`, E1003 in the lexer, no `fix`), 1.5 (on a stronger basis: v0.3
§15.2/§15.4/§15.5 already export constants), 1.6 (array `+` is the one spelling; fix the
whole TY_UNKNOWN chain class, 127.358), 1.7–1.12, 1.15 (expect a small further breakage
list once literals are judged), 2.4, 2.5, 2.7, 3.3, 3.4 (no new underscored manifest
keys), 3.5, 3.7, 4.5, 4.8–4.10, 5.6, 5.8–5.11, 6.1–6.7.

**Batch the acceptance changes.** 1.1, 1.2, 1.3, 1.9, 4.3 and 127.356 all change which
programs are accepted: measure them in one corpus pass and sweep once, before the 131.15
re-prep.

**Register claims corrected by the re-check:** 1.4 ("every other list"), 1.5 ("no spec
text"), 1.3 (gbnf and module names not covered), 1.13 ("documentation honesty"),
1.14/1.15 (the rule's coverage), 2.1 ("silent break"), 2.2/2.3 (bracket notation,
`neterr`), 3.1 (127.30 citation), 3.2 (line numbers; the client sets no minimum; the
opt-down is unreachable), 3.9 (§7.5), 4.2, 4.4, 4.6, Decide-first item 6 (Lane A needs no
GPU), 5.1 (1,740 commits; both tags missing on GitHub), 5.2 (127.342 is not on main), 5.4,
5.5 (43 commits).

---

## 1. Language semantics

| # | Story | Question | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 1.1 | 127.319, 127.323 | Should std calls that declare `T!E` (str.toint, str.slice, json.*, …) be enforced as error unions, the way `m.get` already is (127.244, on main)? | (a) migrate first, then flip enforcement: a checker-driven `--fix` rewrites a value use `str.toint(s)` to `mt str.toint(s){$ok:v v;$err:e 0}`, which keeps today's runtime result exactly, and runs only where T's zero filler is unambiguous; (b) flip now with no migration; (c) leave it unenforced and document that. Evidence (Z92, patch `tmpwork/Z92/full_std_union.patch`): **1,370 files** go from clean to E4031, **1,323 of 3,573** toke-test-programs files plus 47 others, among them ooke `src/run.tk:112`, 35 bench/patterns programs, 9 test/standalone programs and 2 doc blocks. The breakage lists were re-counted: 1,323 + 47 lines. By error type: parseerr 786, sliceerr 660. The corpus was **not measured**. loke accepts the break (70 `str.toint` sites) and asks for a date (Z108). 127.323 adds the positions still unjudged: interpolation, std-call argument, assignment to an existing mut binding, if/loop condition, `!x`. | **(a), with the order fixed against 131.15**: measure the corpus first, then flip either before the wave (the wave banks code under the final rule) or after it with a sweep. For 127.323: reject a union in a condition and in `!x` (it is the zero-filler defect 127.30 removed), and reject it in interpolation rather than printing the payload. | 127.319, 127.323; loke LS1.1w; one corpus sweep instead of two | critical path (ordering) |
| 1.2 | 138.20 | Should `==`/`!=` on arrays be refused, or defined as element-wise equality? | (a) refuse with a diagnostic pointing at `.len`, as 138.9 (T-14, C249) did for struct and sum values; (b) element-wise equality, which is a language-semantics change. **Re-measured** on main `c26c1623`: `@(1;2)==@(1;2;3)` and `@(256)==@(512)` are both true (program exit 3, expected 0). Z108: `a==@()` is false for an empty `@str` (address compare). In loke every `h==@()` spawn-failure check (202 sites) was dead. | **(a)**. It matches the T-14 precedent and invents no semantics. Sweep the tree, the corpus and ooke for array `==` before landing. | 138.20; loke's 202 sites get a compile error instead of a dead check | quality (silent wrong result; P1) |
| 1.3 | 127.334 | Should the lexer reject uppercase letters inside identifiers, as v0.4 §G says? | (a) enforce §G: a breaking error, migrate `test/standalone/test_io_eof.tk` (`sawEof`) and the test programs (20 of 281 in a 1-in-9 sample), with `--migrate` lowercasing only where no collision results; (b) amend §G to allow uppercase after the first letter, which changes the character set, the 131.22 tokenizer charset filter and the tree-sitter regex. **Re-measured:** `m=t; f=main():i64{let aB=1;<aB};` passes `--check` (rc 0) on main. Z131's new E1003 text (127.338, branch `fix/z131-mt-std-e4011` `a1e9828f`, not merged) already says "a-z, 0-9". | **(a)**. §G, 57.17, 131.22 and the new E1003 text all assume no uppercase. Correct the `grammar.ebnf` IDENT note either way. Measure the corpus before the 131.15 re-prep. | 127.334; tree-sitter and tkc agree (132.124 left this one case open) | quality |
| 1.4 | 127.339 | Should a type declaration accept a trailing `;` before `}`? | (a) accept it, like struct literals, `@(1;2;)` and match arms (consume it in `parse_field_list`, then update grammar.ebnf, toke.gbnf `typedecl` and tree-sitter); (b) keep rejecting it, with one E2002 and a corrected parser comment. **Re-measured:** `m=a;t=$p{x:i64;};` gives E2002, E2004, E2002, E2002 from `--dump-ast`. | **(a)**, for uniformity with every other `;`-separated list. Regenerate the gbnf fragments afterwards (`scripts/gbnf_gate.py --write-fragments`; fragment `test/gbnf/extra/x57.tk`). | 127.339; one gbnf rule (131.52) | cosmetic |
| 1.5 | 127.310 | Are module constants exported, and if so, how does an importer spell one? | (A) module-private: reject `alias.name` and drop const records from `.tki`, which contradicts semantics §6.2; (B) exported as `alias.name`, with the `.tki` const record carrying type and literal and the importer folding it; (C) a link-level global with no value in `.tki`. The in-module half is done (Z82 `d56197da`, C820/C821). Cross-module use today passes single-file `--check` and fails the build with E4034 (row). | **(B)**. It matches §6.2 and the `alias.member` form used for functions and types. | 127.310; the value half of 127.311; the caveat in toke-corpus `prompts/spec-reference.md` | quality |
| 1.6 | 127.318 | Is `.concat` an array receiver method? | (a) no: make the chained form E4036, as the single form already is; (b) yes: lower it to an array concat and add it to the spec. **Re-measured** on main: `a.concat(b).concat(d)` over `@(1;2)`, `@(3)`, `@(4)` checks clean and prints `3 262913 0 0` (expected `4 1 2 3`). | **(a)**. It adds no stdlib surface (AGENTS §9) and turns a silent wrong value into the error the single form already gives. | 127.318 | quality (silent wrong value) |
| 1.7 | 127.279 (carried: 2026-10-01 §2.16) | Can function types be declared fallible? | (a) grammar `')' ':' TypeExpr ['!' TypeExpr]`; (b) keep function types infallible, and callers adapt with a closure. | **(b) for now** (unchanged from 10-01). | 127.279 | cosmetic |
| 1.8 | 127.288 (carried: §2.17) | Is `vecstorehandle` the right spelling for the old VecStore type? | keep it, or use another spelling (a one-line `.tki` change plus the E3011 and `--migrate` tables) | **Keep `vecstorehandle`.** It follows the §2.5 rule and the `vechandle` precedent. | 127.288 | cosmetic |
| 1.9 | 127.289, 127.290 (carried: §2.18) | What does a bare `lp(i=0;..)` init do when an outer `i` exists? | (a) it assigns the existing binding (E4070 if immutable); (b) it always makes a new loop variable, and shadowing warns; (c) `let` is required. 127.290 aligns grammar.ebnf with the result. | **(a), after measuring corpus use** (unchanged). | 127.289, then 127.290 | quality |
| 1.10 | 127.285 | Do types and import aliases share one namespace? | (a) one module namespace, which is what the compiler does now and what E3012's message says since Z69 `91825094`; add one spec sentence; (b) a separate type namespace, which brings back the 127.251 `$json` confusion. | **(a)** plus the spec sentence. | 127.285; decides 1.11 for uniformity | cosmetic |
| 1.11 | 127.284 | Should the six lower-case std types that collide with their module or a sub-namespace be renamed under the `<module><noun>` rule? | (a) rename all six; (b) an explicit exception for all six; (c) rename only `ml.row` → `mlrow` (the one real ambiguity: C732 shows `$row` gets no deterministic E3011 fix) and except `canvas`, `dashboard`, `dataframe`, `router` and `http.res` (34 files use it; it is load-bearing in ooke). | **(c)**, unless 1.10 is answered (b). | 127.284 | cosmetic |
| 1.12 | 138.32 | Should `handle` and the other opaque std records be nameable in type position? | (a) leave them unnameable: after 138.21 the checker judges the value, so no annotation is needed for safety; (b) make imported std record names usable as types (spec + parser change). Today `let h:handle=..` is E2005. | **(a)**. No spec change, and the `process.badhandle()` and `$err:e 0` idioms cover it. | 138.32 | cosmetic |
| 1.13 | 127.299 | Does toke implement the per-function arena that memory-model §1.1 promises, or does the spec change to the model that ships? | (a) implement arenas per the spec; (b) amend the spec to the shipped malloc-and-keep model with a leak budget. Evidence (Z77): 20 lexes of a 70 KB ooke template allocate 147.6 MB with 26 frees, all live at exit. S1 sealed strings (127.170) are never freed by design, and 127.343 (Z140, not merged) hands router strings out as sealed copies per request. | **(b) now, and an ADR for (a)**. The spec should describe what ships. Arenas conflict with S1's lifetime rule, so they need their own design before code. | 127.299; an honest memory-model.md | quality (long-running servers) |
| 1.14 | 135.18 (review; branch `feature/z132-compact-bytes`, integrated with Z145 on `integrate/z-wave-1112c` c7aad761, held for this answer; conform 520/0 after a record-access fix found in integration, see the 135.18 row) | Does the owner accept the perf cost of compact `[byte]` and the re-recorded perf baseline? | (a) accept: under decision 2.11 (c), integer subscripts keep the width test, which costs `sum_array` +35.8% and `binary_search` +15.8% in executed instructions (re-recorded with `--record --only`), against peak RSS for a 64 MiB `file.readbytes` falling from 565,706,752 B to 135,856,128 B; (b) reopen 2.11 (typed `[byte]`). Re-recording a perf entry is a baseline change, so it needs a named sign-off (AGENTS §9). | **(a)**. The memory saving is about 4×, the cost is named in the commit, and (b) is a language change. Merge 127.342 (Z145, `fix/z145-std-array-ret-typed`) with it, because without it a subscript can read past a compact block. | 135.18 → done; 127.342, 131.117, 136.82 | quality |
| 1.15 | 127.342 (Z145; merges with 1.14) | The typing rule now refuses a `[byte]` std return bound to `@i64`, as it already refused a typed `@byte` into `@i64`. That newly rejects 10 toke-test-programs solutions and 8 library corpus records that copy them. Accept the rule, or exempt this case? | (a) accept: the 18 programs were wrong on the compact layout (e.g. MSG-096 hands an i64 block to `enc.b64encode`), and their fixes are already merged (136.82 in toke-test-programs, 131.117 routed in toke-corpus); (b) a special-case exemption, which keeps a silent wrong layout and was ruled out in the Z145 brief. | **(a)**. The fixes have already landed, so accepting costs nothing further. | 135.18 merge | quality |
| 1.16 | 127.433 (blocked: owner; Z193, 2026-11-14) | When a result match's scrutinee is an out-of-range array `.get` (`mt rows.get(9) {$ok:r ..;$err:e ..}`), should it take `$err`, or trap? | Today it traps RT003 on main and on every branch: an array `.get` is typed as the element itself (not `T!E`), so the match only selects `$ok`. (a) keep the trap and say so in the spec (bounds are a runtime fault, like a subscript); (b) make array `.get` a `T!E` whose `$err` is out-of-range, which is a typing change for every array `.get` and overlaps 1.1. | (a) for now; revisit with 1.1. | 127.433 | correctness |
| 1.17 | 127.438 (blocked: owner; Z203, 2026-11-14) | Two E4031 diagnostics still put prose in the `fix` field, which AGENTS §6 reserves for a deterministic repair. (a) The non-integer index hint "cast index to i64 or u64 using 'as'"; (b) the str `+` advice kept on purpose by 127.140/111.12. | (a): no type that reaches the site has one correct cast (`1.5 as i64` is lossy, `"1" as i64` passes silently); keep it, or drop it with a D test and an errors.md line. (b): keep as a documented exception; move it into the message (changes C038/C043/C057); add a non-repair advice field (`note`/`help`) to the diagnostic schema, which needs a schema story; or drop it. | (a) drop it; (b) add the advice field, keeping the text until the field exists | 127.438 | Low |

## 2. Stdlib and tool API

| # | Story | Question | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 2.1 | 138.24 | Should the HTTP client get a whole-request deadline and a body-size cap, and should either be on by default? | (a) an opt-in API only (client options on `httpclient`), defaults off; (b) defaults on with an override, which breaks large legitimate downloads. Evidence (Z108 log `tmpwork/Z108/results-main-52f42ba7.txt`): `drip` (one byte every 5 s) answers ok after 40,041 ms, because `SO_RCVTIMEO` restarts on every byte; `big` reads 67,108,864 B into memory in 52 ms with no ceiling. The server side already has both limits (`http.c` ~1253). This is a spec amendment (stdlib-signatures.md, http.tki, http.md, tests). | **(a) now; revisit defaults at the next major.** loke asked for controls, not defaults, and a default cap is a silent break. | 138.24; loke moke `/api/proxy` stops shelling out to curl | quality (client DoS) |
| 2.2 | 138.25 | What shape do connect-to-address and a full resolver take? | (1) connect to a caller-checked IP while SNI and certificate verification use the URL host; (2) a resolver returning every A/AAAA address. Open points: module (`net` or `dns`), names, error type, and whether resolve needs `TK_CAP_NET`. Today the client resolves inside connect (`http.c` ~3148), and the only `resolve` in std is `mdns.resolve`. | **A client option `connectaddr` on `httpclient`, plus `net.resolve(name:str):[str]!neterr` gated by `TK_CAP_NET`**, so that DNS is a network capability like the connect it enables. | 138.25; DNS-rebinding-safe SSRF filtering in loke | quality |
| 2.3 | 138.27 | Do the name and shape of a header-carrying GET hold? | Proposed: `http.getheaders(url:str;headers:[[str]]):httpresp!httperr`, with 138.8's rules (Host and Content-Length reserved, CR/LF refused). The C side already carries caller headers for any method. | **Accept as proposed**, in one spec amendment with 2.1 and 2.2. | 138.27; loke update checks (the GitHub API needs User-Agent) | quality |
| 2.4 | 127.304 follow-up (138.11) | What should `str.padleft`/`padright` do when the pad is a string? | The `.tki` declares `pad:i64` (a byte code; `docs/stdlib/str.md:234`). The glue's `pad_byte()` (`src/stdlib/str_glue.c:263`) reads a str's first byte, but treats any value below 65536 as "not a string" and pads with a space. The checker does not judge the pad (Z85 `5af5548f`; C313). (a) keep tolerating it, as documented; (b) E4031 on a str pad, with a `fix` only for a one-byte string literal (`"0"` → `48`), which is deterministic in every case it is emitted; (c) retype pad as `str` (a spec amendment; integer callers break). | **(b)**. The declared type stays the contract, loke's `"0"`/`"*"` calls get a mechanical repair, and the address heuristic can go. | the str-pad tolerance retires; C313 states the rule | cosmetic |
| 2.5 | 127.298 | An unclosed `{=`/`{!`/`{#` tag in an ooke template: emit the prefix once, or return `$tplerr`? | Today the text before the tag is emitted twice (`"abc abc {= x"`, row). 138.29 (done, ooke main `26c8c16`) returns `$tplerr` for unknown directives, stray `end` and unclosed blocks. | **`$tplerr`**, for consistency with 138.29 and loke's request. | 127.298 | cosmetic |
| 2.6 | 76.1.3b–d (ADR-0004; on main since 2026-11-12) | The `tkc pkg` product questions ADR-0004 leaves open: central index (URL, format, typosquatting rules), authentication, publishing, signature verification, `tkc pkg update`, and the install sandbox. | Z133 shipped init/add/remove/resolve/fetch/list, git fetch with TOFU pins and lock-driven imports (C1160, C1161, C1162). ADR-0004 (on the branch) lists these as "still open, and product decisions rather than engineering ones", and already sketches signatures (optional per package, required for a `verified` index entry). | **Defer the index and publishing until a second package author exists; adopt the signature policy as sketched; schedule `tkc pkg update` as ordinary engineering.** | the next pkg stories | cosmetic (no external packages yet) |
| 2.7 | 96.7 (on main since 2026-11-12) | Should `--python-view` also get an executable variant? | The design note keeps it display-only (not executable, not round-trippable). An executable variant would be a separate transpiler story. | **Keep it display-only.** | nothing waits on it | cosmetic |
| 2.8 | 127.410 (blocked: owner; Z185) | What does `log.setlevel` return? | docs/stdlib/log.md says bool; log.tki says i64; docs/spec/stdlib-signatures.md is silent, and its whole std.log block is stale (`info(msg):void`, no fields param, no setlevel/setformat/openaccess/openerror/accessformat). Case-insensitive names landed (127.407). (a) bool (true when the name is recognised), as the docs say; (b) i64 (the previous level); (c) void. Whichever: rewrite the std.log block in stdlib-signatures.md. | (a), per Z185. | 127.410 | consistency |
| 2.9 | 127.425 (blocked: owner; Z192/Z193) | Is the rest of 127.295 (S1 sealed strings) in scope, or does the story close? | Every convertible reader and producer is done (tranches 9–17 + db err, on main 947a4400). Left, by rule: (i) caller-owned per the .tki: os.getenv, os.strerror, os.read, os.getcwd, env.get, env.getor; (ii) HTTP request fields a handler borrows (http.c 6, http2.c 4); (iii) `$htmlnode` tag/content (html.c 3); (iv) wipeable secrets tls.keyof, securemem.read (a sealed copy can never be wiped). Untestable here: infer.c (llama.cpp), keychain.c (OS keychain, _WIN32). (a) scope (ii)–(iv) out and close 127.295, deciding (i) as its own story (what 'caller-owned' means for a sealed string); (b) seal everything. | (a). | 127.295, 127.425 | quality (perf) |
| 2.10 | 127.429 (blocked: owner; Z190) | `crypto.randombase64url` is declared `i64` in crypto.tki (`"gen": "abi"`) and is not documented. Bug or intended? | Z190 found it while sealing std.crypto; it was not changed. (a) it should return str (like randomhex): fix the .tki, docs and a test; (b) it is an internal ABI helper: mark it so and keep it out of the published surface. | Decide; (a) looks likely. | 127.429 | correctness |
| 2.11 | 127.354 (backlog; integration C audit, 2026-11-13) | `csv.serialize` reads a packed C block that no toke value has, and csv.tki types the parameter i64 (gen ABI). What is its toke signature? | `[[str]]` rows (the stated intent), fixing glue + .tki + spec + a toke-level conform case together (AGENTS §10); or withdraw it from the toke surface. | `[[str]]` | 127.354 | Low |
| 2.12 | 127.363 (backlog; Z151) | `j.print` of a map is E9002 (internal) since 127.353; an array of maps or sums prints element words. | (a) a map JSON printer from the TY_MAP rtype (json_glue.c then depends on collections_glue.c; check stdlib_deps and check-core-reach); (b) a checker-stage diagnostic with its own code instead of E9002. No tree, conform or corpus program reaches it. | (b) now, (a) when a caller needs it | 127.363 | Low |

## 3. Security

| # | Story | Question | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 3.1 | 122.5 part 3 | The PQC API, decisions A1–A5 in `docs/security/pqc-signatures-roadmap.md` appendix A (on main). | A1 module: `std.encrypt` or a new `std.pqc` (`stdlib_deps.c` links no library for `encrypt`); A2 fixed ML-KEM-768/ML-DSA-65 or a parameter string; A3 raw FIPS 203/204 keys or DER; A4 ML-KEM only, or a hybrid combiner too; A5 a link error or `$err` without OpenSSL 3.5+. Sizes were checked on OpenSSL 4.0.3 (pk 1184 / sk 2400 / ct 1088 B; ML-DSA-65 sig 3309 B). | **A1 (b) `std.pqc`, A2 (a), A3 (a), A4 (a) now with the hybrid as a follow-up, A5 (b)**, as the appendix proposes. This keeps the zero-dependency `std.encrypt` build. | 122.5 → done; six `pqc.*` functions | quality |
| 3.2 | 122.15 (group lists on main since 2026-11-12; the TLS 1.2 minimum is unchanged, so this question stands) | Should the std.http and std.llm TLS contexts require TLS 1.3, which is the only version with a PQ key exchange? | Today: `http.c:4561` sets a 1.2 minimum, `tls_version_from_str` defaults to 1.2 (`http.c:4699`, used at `:4715`), and `llm.c:409` sets 1.2. std.tls is already 1.3-only (`tls.c:250`). (a) 1.3 minimum everywhere; (b) keep the 1.2 floor; (c) 1.3 by default, with `min_version = "1.2"` as an explicit opt-down on the server config. | **(c)**. It closes the classical-only path by default, and a deployment that must serve old clients can say so. | 122.15 → done; HNDL triage H2–H4 fully mitigated | quality |
| 3.3 | 138.31 (done on main) | A TLS close without close_notify on a close-delimited body: is it a clean close or an error? | Current: a clean close (`CLIENT_RECV_IS_CLOSE`, `http.c:3243`), as Python's `ssl` does by default; documented in `docs/stdlib/http.md`. Alternative: RFC 9112 §9.8 strict, a one-line change. Framed bodies are checked against their framing either way. | **Keep the current behaviour.** Strict mode would fail ordinary https bodies from servers that skip close_notify. | confirms 138.31 | cosmetic |
| 3.4 | 138.19 (design note `docs/decisions/138.19-scoped-capability-grants.md`, branch `feature/z136-design-notes` `b33e7a62`) | Scoped capability grants, decisions D1–D5. | D1 grant syntax and manifest form (direction-prefixed `net` scopes inside the existing five classes); D2 runtime flags narrow a baked set (`runtime = "union"` opts out); D3 a new code CAP002 for "class granted, scope not"; D4 a quoted-string grant changes from whole-class to scoped after one warning release; D5 OS-level enforcement (Landlock, seccomp, sandbox-exec) as a separate story. | **Accept D1–D4 as written; D5 as a follow-up story**, per the note. | 138.19 implementation; loke T-59/B9 | quality |
| 3.5 | 132.129 (review) | Does the 2026-09 → 2026-11 period, when the claims guards walked `toke-eval/benchmark/hidden_tests/`, need an incident note against the held-out set? | Z124: about 500 files under hidden_tests were opened per `check-claims-all` run (1,855 files scanned before the fix, 1,355 after). The guard only pattern-matches lines and reports findings, and the logs show no finding under hidden_tests. Fixed on main (`NEVER_READ_DIRS`, merged from `fix/z124-claims-guards`). | **Yes, a short incident note** in toke-eval's held-out ledger, beside the 128.30 incident: the period, the mechanism, that no content left the process, and the fix commit. Then close 132.129. | 132.129 → done; a clean record for BENCH-128 (128.1a) | quality |
| 3.6 | 127.351 (Z143, filed 2026-11-12) | When std.tls and std.llm get the SIGPIPE guard, should the Linux-only process-wide `SIG_IGN` in `http_serve_tls_workers` (127.144) go too? | The same per-socket guard (`tk_ssl_set_fd_nosigpipe`, 127.346) would remove the documented semantic cost in http.md ("What servetls does to SIGPIPE on Linux"). | **Yes**: a per-socket guard is strictly narrower than a process-wide disposition. | 127.351 | cosmetic |
| 3.6a | 127.394 (done, Z179) | Update to 3.6: the first precondition for removing the Linux-only `SIG_IGN` in `http_serve_tls_workers` is now met. | Every `SSL_set_fd` in src/stdlib goes through `tk_ssl_set_fd_nosigpipe` (router 127.350, tls/llm 127.351, llm http 127.388, https server 127.394); the only plain call left is the helper's own fallback. Still needed before removal: Linux verification of a closed-peer servetls test; docs/stdlib/http.md says the ignore no longer protects the server's TLS records. | Remove after a Linux CI run of C1550. | 3.6 | security |
| 3.7 | 121.47 (carried: 10-01 §6.1) | Deployment-posture owner actions. | DEP-02 Cloudflare Origin CA or ACME cert with Full (strict); DEP-03 rotate the TLS key that earlier deploys rsynced; DEP-05 build on a build host; DEP-07 store a hash of the toke-cloud API key. | **Owner actions; DEP-03 first.** | 121.47 | quality |
| 3.8 | 130.21 (decided 2026-09-22: roll the key) | Confirm that the Stripe key was rolled and the request logs reviewed, then decide what happens to the evidence ref. | The decision's sequence was: roll → review logs → strip under 130.15 → delete `refs/original/refs/heads/main`. 130.15 is now won't-do (10-01 §5.6). The ref is still present in toke-test-programs (`2edaa859`) and was never pushed. The tracker records no roll. | **Record the roll date in the row; then delete the stale ref** (no strip is needed: it was never on a remote). Keep the ref until the roll is confirmed. | 130.21 → done | quality (P0 owner) |
| 3.9 | 130.25 (blocked: owner) | Worker IP addresses and SSH key paths sat in public trees (toke-test-programs `infra/`, plus a few in toke-corpus, toke-model and the toke tracker). They are now out of every current tree, but they remain in already-public git history. | (a) rotate or decommission every named server and key pair, then push the cleaned trees and leave history as is; (b) (a) plus a history rewrite of the affected repos (owner-gated, AGENTS §7.5; it breaks every clone and fork, and the values are already public, so it removes nothing an attacker has not been able to copy). The things to rotate are listed by role only, so that this public page names none of them: the corpus-worker key pairs and any worker instances still running; the corpus EC2 host; the epic-60–70, test and console Lightsail hosts if still live; and the website host's key, if it appears in the history scan. | **(a)**. Rotation is what removes the risk. Push the cleaned trees in the 5.1 window, after the per-repo secret scan. | 130.25; the 5.1 push | quality (security) |

## 4. Corpus and training pipeline

| # | Story | Question | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 4.1 | 131.108 | The 131.15 bank's size gates (`--min` bytes ≤ before, proxy tokens ≤ before) reject correctness repairs that must grow the record. How should repair rows be treated? | (a) size gates waived for rows routed by a correctness rule, recorded in provenance as `size_gate: waived(<rule>)`; (b) bounded growth (e.g. ≤ +16 `--min` bytes); (c) a 136.72-style mechanical repair script for 131.105's three records. Evidence (Z95, tkc 3.1.0 `b56e8ca0`): the 131.105 restores are +8 B each (A-ARR-0017v41 77→85, D-CFG-0018v98 272→280, D-FIO-0002v99 237→245); 131.106 probes +6, +9 and +3. Rejected rows burn their single retry (`MAX_ATTEMPTS` → exhausted), which is the 131.69 failure shape again. | **(a) for the 131.106/131.42/131.43 rows and (c) for 131.105's three** (row recommendation). Correctness outranks compaction, and the waiver stays visible per record. | 131.15 launch, then the whole corpus chain | critical path |
| 4.2 | 131.107 | How much should the idiom judge penalise `nested-if-ladder`, does its fix join `DETERMINISTIC_RULES`, and how does it map into `RULE_PATTERNS`? | **Re-measured** from `toke-corpus/regen/freeze/pattern_sweep_131.64.json`: 1,169 hits in 1,107 regen records (all 1,169 carry tkc's fix) and 709 hits in 496 library records (701 with a fix). Every hit lands in `other_lint`, so no bucket moves. Counterfactual with the rule mapped as cond-elif-chain form b: 641 rows move to AUTO (615 from LEAVE, 26 from EXEMPT), and AGENT is unchanged. 513 records in the AGENT bucket carry ladder hits, so the judge weight does affect 131.15 workers' idiom self-check. | **Map it as cond-elif-chain form b, mark it deterministic (lint-rules-v1.md already calls it so), and give it cond-elif-chain's weight.** Handle the 641 in an AUTO pass. Add the prompt-gate agreement test the row asks for, so that the next rule cannot be dropped silently. | 131.15 worker gate; an AUTO pass of 641 rows | critical path |
| 4.3 | 131.99 | Does the return-type gate harden? | (a) exact match plus a lossless-widening allowlist mirroring `SIGNATURE_WIDENING`, with the 50 not already in 131.43's 209 routed to AGENT; (b) keep it soft and say so in AUDIT_131; (c) harden only semantic changes. Evidence (Z73): 172 banked single_function records soft-mismatch, some of them a semantic change (`f64` → `str`). | **(a)**. A declared return the spec does not ask for is a wrong program, and routing it now adds it to the 131.15 batch set instead of a later wave. | 131.99; the 131.15 re-prep | critical path |
| 4.4 | 131.113 (review), 131.96 | Retire or keep gating the phase-era prompts and the `main.py` Phase A path? | The regen (Epic 131) waves never read them: they read only `regen/syntax_card.md` (131.62 finding). 131.96: `main.py` generation accepts nothing under the 131.87 differential test (all 20,084 Phase A records are function-only, and the three references print different cases). Z121 already rewrote the four prompts to v0.4 and gated them (16 tests, toke-corpus `fix/z121-corpus-small`). (a) retire: archive the four files and delete `test_phase_prompts.py`; (b) keep them gated. | **(a) retire, and close 131.96 as won't-do with it.** A generator that accepts nothing should not have maintained prompts, and the archive keeps Z121's rewrite. | 131.113, 131.96 → closed | cosmetic |
| 4.5 | 131.62 (b) | Should 131.16's A-side regeneration widen because the old spec-reference page taught a wrong spec? | Z74: the regen harness never injected that page, so the premise that all 23,382 records were generated against it is unproven. Generation provenance (AUDIT_131) has to be checked first. | **No widening unless provenance shows records generated under the old page**; record the prompt per record in AUDIT_131 either way. | 131.62; a stated basis for 131.27 | cosmetic |
| 4.6 | 131.100 (policy note) | Should the Tier-1 perf gate decide on CPU time instead of wall time? | The gate fails a rewrite when the wall ratio is > 1.5 and the delta is > 5 ms. Z84 measured identical-cost evaluations at load ~30 reaching a ratio of 1.491, with deltas over 5 ms. The programs take 19–70 ms of wall time for about 2 ms of CPU. `pattern_common._rusage_run` already measures rusage. | **Decide on user+sys CPU time and keep wall time as a reported field.** A 2 ms program cannot be judged by a wall clock on a shared host, and the waves will not always get a quiet machine. | robust 131.15–131.17 banking | quality |
| 4.7 | 128.4 (carried: 10-01 §4.8) | Approve GPU EC2 spend for Gate 2 training, or defer it explicitly. | Nothing in Epic 128's lanes moves without it or local hardware. | **Owner call (cost).** If deferred, write the deferral and its trigger into the row, so that 128.10 Lane A (no training) runs alone. | Epic 128 lanes B–E | critical path (Gate 2) |
| 4.8 | 132.92, 132.117 (carried: §6.2) | An IAM instance profile scoped to the model-store prefix for the training instance, and the Dependabot training-stack holds that go with it. | Without the profile, `post_train.sh`'s `aws s3 cp` has no credentials, and the failure guard terminates a spot instance whose adapter is then lost. | **Owner action, taken together with 4.7.** | 132.92, 132.117 | quality (only when 4.7 runs) |
| 4.9 | 133.5 (carried: §4.9) | Grade the classified toke-eval solutions with `scripts/solutions_v04.py`, which grades against hidden tests. Only the owner may run it. | 130 ids are classified and 88 rewritten from public descriptions, but none is harness-verified. | **Owner runs it, or authorises the run explicitly.** | 133.5 | quality |
| 4.10 | 114.28 (done; flag) | toke-test-programs SEC-053 now uses recorded responses instead of a live endpoint. Keep that, or build harness support for a live mock server? | A live mock server would also unblock the 122 `[requires-network]` specs. | **Keep the recorded responses; file the mock-server harness story only if the 122 specs are wanted.** | optional | cosmetic |
| 4.11 | 127.437, 127.440 (blocked: owner; Z202, 2026-11-14) | acc-array: `x.append(v)` (a) and `x=x+@(v)` (b) now lower to the same in-place append (127.229), so the catalogue's runtime ranking is noise; a tie makes b canonical on the 5-byte token tie-break, flipping the card rule "never x=x+@(v)". str-array-render was re-measured and ingested (canonical unchanged). | (a) keep `.append` canonical, ingest a run that keeps a, reword the card rule; (b) let the protocol decide (b canonical); (c) amend protocol §6 so forms lowered to identical code are runtime-tied by construction, then (b). | (a): same code, the corpus already teaches `.append`, and a flip rewrites every accumulator for no runtime gain | 127.437, 127.440 (corpus card resync, sweep recount) | Medium |

## 5. Release and publishing

| # | Story | Question / action | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 5.1 | 10-01 §1.1 (138.17, 138.7) | Push the local work and the tags. | Commits on local main not on `origin/main` (counted with `git rev-list origin/main..main`): toke 1,675, toke-ooke 107, toke-model 108, toke-corpus 102, toke-website 97, toke-eval 51, toke-test-programs 36, toke-mcp 35, toke-spec 21, toke-tokenizer 7. `origin/main` of toke does not contain the `v3.1.0` tag. `git ls-remote` could not reach GitHub from this host (the known intermittent SSH reset), so the remote tag state is unconfirmed. | **Push after a secret scan per public repo (AGENTS §2)**: `main` and the two tags, one repo at a time, verifying each with `git ls-remote`. | every publish item below; loke can fetch | critical path (loke) |
| 5.2 | 138.17, 138.7, 132.27, 132.122 | How do loke and the packagers get the fixes made after v3.1.0? | (a) cut v3.2.0 from a green main after the unmerged branches land (Z131–Z146), with ooke `v3.0.0` or a new rc from ooke main; (b) tell loke to pin a main commit. toke main is `v3.1.0-696-gc26c1623`. Release notes must name the new rejections: 138.22 and 138.33 (E4011/E4031/E4025), 138.21 (opaque handles), 127.342 (`[byte]` into `@f64`/`@str`/`@i64`), and 1.1/1.2 if decided before the cut. | **(a)**. A tag is what loke, homebrew (132.27 checksums) and the packaging decision (5.4) all wait on. | 138.17, 138.7, 132.27 | critical path |
| 5.3 | 138.17, 136.9 | Send the loke reply. | Draft: `~/tk/tmpwork/Z108/reply-draft.md`, updated by Z122 with the ooke-modules-are-internal decision and the fixes since. Its own checklist says to re-run loke's `run.sh` against the release first. | **Send it after 5.2, with the re-run results.** | loke handoff 2026-11-09 close-out | critical path (loke) |
| 5.4 | 132.122 | How should packaged installs find clang (release binaries bake the build host's path; another layout gets E9027)? | (a) the formula sets `TKC_CC`; (b) build from source; (c) tkc gains a short ordered lookup (`TKC_CC`, baked path, `xcrun clang`, `clang` on PATH), with E9027 naming what was tried. | **(c)**. It fixes tarballs as well as brew. | 132.122; 132.27 formulae | quality |
| 5.5 | 132.5, 132.32, 132.37a | Approve a website content deploy. | toke-website main is 27 commits past the last deploy (`27ff386`, 2026-10-01). Since then: Z106 tutorial, Z122 ecosystem card and docs resync, and the `loke.tokelang.dev` content removal (its next `rsync --delete` removes the server copy; DNS/vhost removal is an owner step). The server binary (2026-09-20) was left for a rebuild after the release. | **Approve the content deploy after 5.1; rebuild the binary after 5.2**; remove the `loke.tokelang.dev` DNS record in the same window. | live site matches main | quality (public copy) |
| 5.6 | 116.13, 116.13-H4 | The v0.4 syntax pass for the website's token-visualisation samples waits on "116.9", but Epic 116 is retired (128.23) and tokenizer work moved to 131.20–131.24. Wait, or regenerate now? | (a) wait for the post-131 tokenizer; (b) migrate the sample source programs to v0.4 now and regenerate the visualisations under `tokenizer_v03`, labelled legacy, which is the canonical published tokenizer decided at 10-01 §4.4. The live pages still show v0.3 programs. Then verify the deploy. | **(b)**. It matches §4.4 and 132.106, and the site stops teaching v0.3 syntax months before the new tokenizer exists. | 116.13-H4, then 116.13 | quality (public copy) |
| 5.7 | 132.24, 132.4, 132.26, 132.125, 128.19 | Publish the prepared registry text, take down the HF Space, and upload the corrected HF metadata. | Authorised 2026-09-22 in this order: (1) take the HF Space down (132.26: it displays a constant as a measured reduction); (2) correct the HF `model-index` (`verified: true` on a superseded Pass@1); (3) the empty GitHub descriptions (`scripts/about/github_repo_descriptions.py` prints the `gh repo edit` commands); (4) PyPI toke-tokenizer 0.1.1 (`python/pyproject.toml`), npm, VS Code; (5) "do not publish to Ollama". Added since: the karwalski/toke description and a PyPI licence release (132.125); the corrected `huggingface/eval_results.json` and `config.json` (128.19, toke-model main) are not uploaded. **(5) rested on a wrong URL** (132.37a, Z75 2026-10-27): `ollama.com/karwalski/toke` answers 200 (toke:latest, 4.7 GB, no readme), so the model *is* published. Its fate needs a fresh call: keep it and paste the prepared readme (`toke-model/ollama/README.md`), or remove it. The tracker records none of (1)–(4) as done. `check_canonical.py` on this file lists all nine fields as awaiting publish. | **Run (1)–(4) now, or authorise the main thread to run the printed commands; for Ollama, paste the prepared readme** (reversible, and it makes the live surface accurate; removal can follow 4.7). Then re-run `check_canonical.py --strict`. The AWAITING_PUBLISH failures should clear. | 132.24, 132.4, 132.26, 132.125 → done; `--strict` green | quality (live wrong claims; P0 owner) |
| 5.8 | 132.5 | Grant Search Console and analytics access for the discoverability baseline. | The deploy half was done on 2026-10-01. | **Owner action.** | 132.5 | cosmetic |
| 5.9 | 132.28 (carried: §1.5) | `karwalski/tkc` is public with no description. | describe it, or archive it | **Archive** (unchanged). | 132.28 | cosmetic |
| 5.10 | 132.3 (carried: §7.5) | The article page needs the draft, which was never saved to disk. | — | **Owner supplies the draft, or cancels the row.** | 132.3 | cosmetic |
| 5.11 | 102.12 | The remaining test-programs references: a console home-page link, and a "category coverage" figure. | The console is private (toke-console), outside the batch's scope. Neither the category count (17 directories) nor the requirement count (2,065, from the repo README) is in metrics-baseline.md, so neither may be published (AGENTS §4.7). | **Add the console link; drop "category coverage" unless a metrics-baseline row is wanted.** | 102.12 → done | cosmetic |

## 6. Process and infrastructure

| # | Story | Question / action | Options (evidence) | Recommendation | Unblocks | Urgency |
|---|---|---|---|---|---|---|
| 6.1 | AGENTS.md §2, §10 | The workspace contract still calls the toke-spec tree-sitter grammar v0.3-stale and says it omits `sc`. That is no longer true: 132.124 is done (toke-spec main `b6126fc`, all keywords incl. `sc{}`, `tree-sitter test` 79/0). AGENTS.md is the owner's contract and is not in git. | Reword the §2 repo-map row and the §10 toke-spec note: synced to v0.4 by 132.124, with uppercase identifiers (1.3) the one known disagreement with tkc. | **Owner edits AGENTS.md.** | agents stop treating the grammar as untrusted | cosmetic |
| 6.2 | 132.24 vs 10-01 §4.11 | Story-ID collision: §4.11 ("was the Gate-2 '200 eval' set the corpus-derived `tasks.jsonl`?") was filed against 132.24, which is the registry-publish row, and its acceptance was recorded there. The investigation has no row of its own and has not been done. | File it as a new 128.x story, and remove the §4.11 acceptance line from 132.24's row. | **Approve filing.** No Gate-2 figure should be restated until it is done. | an honest Gate-2 record | quality |
| 6.3 | 134.38 (carried: §6.3) | Record the live server facts (unit name, binary `main` or `website`, `User=`, logs, whether content deploys need a restart). | `systemctl cat` / `show` on the server | **Owner action, during the 5.5 deploy.** | 134.38 | cosmetic |
| 6.4 | 108.13f (carried: §6.4) | TokeCloudStack's gateway still answers for a deleted endpoint. | deploy, keep blocked, or tear down | **Tear down.** | 108.13f | cosmetic |
| 6.5 | 71.2.1 (carried: §6.5) | Hosted MCP deploy. | deploy now, or defer | **Defer until after 128.9.** The hosted API was withdrawn on 2026-09-20. | 71.2.x | cosmetic |
| 6.6 | 100.0 (carried: §6.6) | Email for the project domain. | Postfix on the console server, or Cloudflare Email Routing | **Cloudflare Email Routing**; the owner adds the MX record. | 100.0 | cosmetic |
| 6.7 | 130.22 (carried: §6.7) | Confirm the five Lightsail workers from 108.1 are deleted (fixed monthly billing). | check the Lightsail console | **Owner action.** | 130.22 | quality (cost) |

---

## What happened to the 2026-10-01 register

- **Decided and done:** §1.4 (the tap repo exists; checksums wait on 5.2), §1.6, §1.7, §2.1–2.10,
  §2.12–2.15, §3.1–3.5, §4.2–4.7, §4.10–4.16, §5.1–5.8, §7.1–7.4, and §6.8 (the processes were gone after the 2026-11-04 reboot; 130.23 closed). The rows for 127.170,
  127.196, 127.225, 127.227, 127.251, 127.197, 127.198, 127.161, 138.9, 121.28, 127.264, 131.32,
  121.64, 121.41, 127.246, 121.80, 127.199, 131.1, 132.110, 132.64, 135.34, 136.72, 128.23, 131.22a,
  131.85, 131.82, 131.63, 128.31, 131.87, 135.15a, 132.83, 135.14, 136.67, 136.71, 128.27, 131.84
  and 132.75 are `done`; 124.6c is withdrawn, 124.6e superseded, 130.15 won't-do, 5.1.6 cancelled,
  57.10.4 won't-do, 103.3 deferred.
- **Decided, still in progress as ordinary work:** §2.11 (135.18, now 1.14 for the perf sign-off)
  and §4.1 (131.15, now blocked by 4.1–4.3 here).
- **Still open, carried into this register:** §1.1 → 5.1/5.2; §1.2 → 5.7; §1.3 → 5.8; §1.5 → 5.9;
  §2.16–2.18 → 1.7–1.9; §4.8 → 4.7; §4.9 → 4.9; §4.11 → 6.2 (mis-filed); §6.1–6.7 → 3.7, 4.8,
  6.3–6.7; §7.5 → 5.10.

## Count by theme

| Theme | Items |
|---|---|
| 1. Language semantics | 17 |
| 2. Stdlib and tool API | 12 |
| 3. Security | 10 |
| 4. Corpus and training pipeline | 11 |
| 5. Release and publishing | 11 |
| 6. Process and infrastructure | 7 |
| **Total** | **68** |
