---
title: "*oke Namespace Specification"
slug: oke-namespace
section: spec
order: 10
---

**Project:** toke ecosystem — [tokelang.dev](https://tokelang.dev) | [github.com/karwalski/toke](https://github.com/karwalski/toke)
**Status:** Draft v0.4
**Date:** 2026-12-26 (first drafted 2026-04-06)
**Audience:** Product and development teams

---

## Purpose

The toke ecosystem uses the `*oke` naming convention — a single letter followed by `oke` — to name layers, tools, and services across the stack. This document establishes the namespace registry, records linguistic and cultural due diligence on each letter, defines the layer architecture, and reserves slots for future expansion.

The convention is intentionally compact: four characters, always pronounceable, always recognisable as part of the toke family. The alphabetical ordering maps naturally to abstraction depth — `zoke` at the hardware layer, `aoke` at the human experience layer — giving the stack a built-in mnemonic.

---

## Etymology of "oke"

The suffix `oke` carries several benign meanings across languages, none of which conflict with the project's identity:

- **English (1920s slang):** Clipping of "OK" — affirmation, approval.
- **West African (Mande):** The phrase "o ke" means "it is so" — an affirmative discourse marker.
- **South African English:** "Oke" means a guy, a bloke — from Afrikaans "outjie" (little chap).
- **Greek/Turkish/Arabic:** An old unit of weight (~2.8 pounds), spelled "oke" or "oka."
- **Middle English:** Obsolete spelling of "oak."
- **Indonesian/Malay:** Borrowed from English "OK" — means the same thing.
- **Edo (Nigerian):** "Òké" means "hill."
- **Esperanto:** Exists as a word in Esperanto dictionaries.

No offensive, trademarked, or culturally sensitive meanings were found for `oke` itself.

---

## Assigned names

These names are actively in use or committed for development.

### toke — the language
The core programming language. 59-character alphabet, 14 keywords, backtrack-free grammar with bounded lookahead of up to 3 tokens. Token efficiency is measured, not assumed: under cl100k_base toke costs 1.34x the tokens of equivalent Python on the 60 Gate-1 tasks (N = 60) and no shipped toke tokenizer yet beats cl100k_base on v0.4 text (N = 2,000) -- see `docs/metrics-baseline.md`. Gate 2 (2026-05-22): 100% compile Pass@1 on a fine-tuned 7B model, on the curated 500-hidden + 200-eval set with v0.3 syntax. The PASS recorded on it 2026-05-24 was **withdrawn on 2026-11-15** (owner decision D4): neither pre-registered Gate 2 criterion is a compile rate, and Gate 2 has no standing verdict ([gate2-decision.md](/docs/decisions/gate2-decision/)). 67 stdlib modules (`ls stdlib/*.tki`; `docs/metrics-baseline.md` § Project facts).
**Traditional stack equivalent:** Programming language and compiler (Rust, Go, TypeScript).

### ooke — static site generator and web framework
Static site generator and web framework built in toke. File-system routing, template engine, Markdown content, build and serve modes. Ships as a single binary. Builds [tokelang.dev](https://tokelang.dev); a toke binary on `std.http` serves the site.
**Traditional stack equivalent:** Web framework (Next.js, Django, Rails, Express).

### loke — intelligence layer
A locally-run intelligence layer that sits between users, their data, and external LLMs. Multi-layer PII detection, token optimisation, intelligent routing, governance controls, memory palace, MCP framework. loke itself runs on the user's machine. A prompt it routes to an external model still leaves the device, after filtering. loke is pre-release software; its [README](https://github.com/karwalski/loke) says what works today and what does not.
**Traditional stack equivalent:** AI/ML inference layer (LangChain, vector DB, RAG pipeline).

### aoke — human experience physics
The topmost layer of the stack. Concerned with sound waves, light waves, perception, and tactics for the human experience. The interface between computation and the senses.
**Traditional stack equivalent:** UX, design systems, accessibility, analytics.

### zoke — fundamental compute physics
The bottommost layer of the stack. Concerned with hardware, silicon, electrons, circuits — the physical substrate of computation.
**Traditional stack equivalent:** Hardware, silicon, drivers, ISA, FPGA.

### moke — demo application
Data analysis demo exercising loke's privacy pipeline, governance controls, and LLM integration end-to-end. 26-detector analysis engine, 16 datasets (15 synthetic, 1 real), client-side ML. Integrated into the loke project.
**Traditional stack equivalent:** Reference application, demo, integration tests.

### woke — principles charter
Holds the principles of the toke projects: open source, transparent, free and fair. It states what the projects are for and what they promise, in a form that can be checked. Not a software layer, and not a rule book: how decisions are made stays in [`docs/governance.md`](https://github.com/karwalski/toke/blob/main/docs/governance.md).

**Status:** repository started 2026-12-26, not yet public. A charter has been drafted but not adopted. It takes effect only when the project owner adopts it.

**Conflict checks, 2026-12-26.** The name is not clear of conflicts.
- **Meaning:** the word comes from African American English, where it means alert to injustice. It is now also a contested political word, often used disapprovingly.
- **Software:** already used by [get-woke/woke](https://github.com/get-woke/woke), which checks source code for non-inclusive language, and by packages on npm, PyPI and crates.io.
- **Not checked:** trade marks, and meanings in languages other than English.

**Traditional stack equivalent:** OSS foundation charter, statement of principles (Apache, CNCF).

### soke — stewardship and assurance
The agentic guardian of toke, its dependencies, its obligations and its purpose.

Watches four things: the components toke is built with, links to or ships; toke itself (code, issues, vulnerabilities, releases and documentation); obligations (licences, sign-off, provider terms and governance rules); and purpose, meaning whether toke still matches what it says it stands for. It finds problems, proves them and prepares fixes.

**soke advises and prepares. The owner decides.** soke does not merge, release, change policy or give legal advice. It cannot change its own rules, its own permissions or the woke charter, and it holds no permission system for other software.

soke is made of agents, but it is not the ecosystem's general agent layer. It has one job, protecting toke, and it oversees the whole stack. See [How woke, soke, loke and yoke differ](#how-woke-soke-loke-and-yoke-differ).

**Status:** assigned 2026-12-26 (story 141.1). In development since that date in its own repository, which is private for now. It is written in toke, with small Python and shell parts, as the owner decided on 2026-12-26. Nothing runs on a schedule and nothing has been posted to any project. See [soke](/docs/about/soke/).
**Traditional stack equivalent:** Dependency assurance, security response, release auditing (Dependabot, OSS-Fuzz, OpenSSF Scorecard).

**Meaning.** In English law a soke was a right of jurisdiction, and also the district it covered. The word comes through Middle English and Anglo-Latin *sōca* from Old English *sōcn*, "a seeking", which was also used for jurisdiction. It is related to *sēcan*, "to seek". It sounds like "soak". (Wiktionary; the 1911 *Encyclopaedia Britannica* through Wikipedia. The OED could not be opened.)

**Conflict checks, 2026-12-26.** This is a screen, not legal advice. The result is usable, but not clear.

| Check | Result |
|---|---|
| Languages | No offensive meaning found in the languages that naming rule 2 lists. Wiktionary has unrelated words spelled this way in Pali ("sorrow") and Yoruba ("up"). Urban Dictionary has one sexual entry |
| Japanese | 宗家 (*sōke*) is the title of the head of a school or art. It is not offensive. Its use as a martial arts title outside Japan is disputed. The lowercase software name makes no claim to it |
| United States trade marks | No software mark found. Two live marks cover physical goods in class 9: Reg. 7649509 (sunglasses and goggles) and Reg. 7021079 (helmets; also scooters and toys in classes 12 and 28) |
| Australian trade marks | Exact word searched. One live class 9 mark, 2527294 (device cases). None in class 42 |
| Packages and accounts | Taken on npm by an unrelated package, and as a GitHub account. Not found on PyPI, crates.io or Homebrew |

**Not checked:** the European Union (EUIPO and TMview) and WIPO trade mark registers, the full USPTO search tool (only individual records were read), similar-sounding marks, and domain names. No native speaker was asked, and spellings in other scripts were only partly checked. The owner chose the name on 2026-12-26 with these checks open, so naming rules 2 and 3 below are only partly met. An EU search and a full US search are still needed, at the latest before any registration or paid product.

### How woke, soke, loke and yoke differ

| Name | Status | What it does |
|---|---|---|
| woke | Assigned, charter not adopted | Says what toke stands for |
| soke | Assigned, in development | Checks toke against that, and protects it |
| loke | Assigned, pre-release | Provides the private, controlled route to AI models. Agents could run through it, but it is not an agent system |
| yoke | Reserved, not planned | Would coordinate agents for any purpose, if that is ever built |

If the part of soke that runs its agents later proves useful to other projects, it could be split out as yoke. It will not be built separately before then.

---

## Reserved names

These names are held for likely future use. Their proposed roles are suggestions, not commitments.

| Name | Proposed role | Rationale | Traditional equivalent |
|------|--------------|-----------|----------------------|
| doke | Data / state management | English dialect: a dimple or dint. In Japanese it is a romanisation of どけ, a form of "to move aside", and close to 道化 (*dōke*), "buffoonery". Urban Dictionary includes offensive slang senses. | State management (Redux, Zustand, signals) |
| hoke | Mock / test framework | English "hoke" means "to fake/exaggerate." Lean into it. | Testing framework (Jest, Vitest, mocks) |
| ioke | I/O and integrations | I/O + oke is a natural compound. Not a clear name: Ioke is an existing [programming language](https://github.com/olabini/ioke), and the npm name is taken. | API clients, SDKs, third-party integrations |
| joke | Easter eggs and fun | English word. Reserve for April Fools features and developer delight. | Developer experience / DX tooling |
| koke | Performance and benchmarking | A spin on "coke" energy without the trademark/slang baggage. | Profiling, APM, observability (Lighthouse, Datadog) |
| noke | Networking / node layer | Not a clear name: Noke is a live US class 9 trade mark for smart locks and their software (Reg. 5209898). Also "earthworm" in Māori, where *toke* is a synonym. | Networking, HTTP, service mesh (Envoy, nginx) |
| qoke | Queue / message layer | Q + oke maps naturally to queue semantics. Unusual spelling keeps it distinctive. | Message queue (RabbitMQ, Kafka, SQS) |
| roke | Caching / ephemeral storage | English "roke" means fog, mist, vapour. Evocative of data that appears and disappears. | Cache layer (Redis, Memcached, CDN edge) |
| voke | Virtualisation / containers | V maps to VM/virtualisation. Not a clear name: two live US class 42 trade marks (Reg. 5481653, software as a service; Reg. 3393440, technology consultancy), two live Australian marks (1167711, class 42, technology consultancy; 2604044, class 9, eyewear), and the npm and PyPI names are taken. Wiktionary also lists ヴォケ (*voke*) as a slang form of ボケ (*boke*), the word avoided below. A Japanese speaker should confirm that before this name is used. | Container runtime (Docker, Wasm, VM isolation) |
| xoke | Extensions / plugin system | X maps to "extension" across many tech contexts. Urban Dictionary has a drug-slang entry. | Plugin / extension API (LSP, WASI, kernel modules) |
| yoke | Binding / orchestration: a general layer that coordinates agents for any purpose | A yoke joins workers so that they pull together. Not planned as separate work; it could start as the agent runner split out of soke. Not a clear name (checked 2026-12-26): taken on PyPI, npm, crates.io and Homebrew, and [Yoke](https://github.com/yokecd/yoke) is an active Kubernetes deployment tool. It works as a name within the toke family, but packages would need scoped or different names. Trade marks not checked. | Agent orchestration (LangGraph, CrewAI) |

### Released role: auth, governance and permissions

Until 2026-12-26 soke was reserved for "Auth / governance / permissions". That is not one layer, and its parts already have homes, so no replacement name is reserved.

| Part of the old role | Where it sits |
|---|---|
| Runtime auth | [`std.auth`](/docs/stdlib/auth/) for the primitives (JWT, API keys, password hashing). Anything that needs a request, cookie or route belongs in ooke |
| Signing in to other services (OAuth) | No shared home works yet. loke has its own OAuth client, PKCE and token store. toke's C library has OAuth and TOTP helpers, but `std.auth` does not expose them and the OAuth token exchange always returns an error. If a second project needs this, the shared part belongs in `std.auth` |
| Permissions | toke's [capability model](/docs/spec/capabilities/), in the compiler and runtime. What one user of an application may do belongs to ooke or the application |
| Governance: principles | woke states them |
| Governance: decisions | The owner decides, under [`docs/governance.md`](https://github.com/karwalski/toke/blob/main/docs/governance.md) (version 0.1, still a draft) |
| Governance: checking | soke watches and reports. It does not hold the rules or enforce them |
| Governance: AI and data use at run time | loke's governance controls |

This is where the work belongs, not a claim that it is finished. ooke has no authentication, sessions, CSRF protection or rate limiting today, as its README says.

A name will be considered again if auth becomes its own repository, with its own releases and at least two projects that use it. None of the open names (`eoke`, `foke`, `uoke`) is an obvious fit. `eoke` ("entry") is the nearest, and it is not reserved.

---

## Open names

These names have no assigned role and are not reserved. They are available for future assignment, after the checks in the naming rules.

| Name | Notes |
|------|-------|
| eoke | No dictionary entry or exact trade mark found in a partial check (2026-12-26). Urban Dictionary has two entries, one a misspelling of "wokeism". Awkward double-vowel opening. Could suit events/streaming, or auth if the condition above is met. |
| foke | Not clean: a vulgar slang entry in Urban Dictionary, and "cockroach" in Ternate, a language of Indonesia. Sounds like "folk" in some accents. Could suit community features. |
| uoke | Vowel-heavy, slightly awkward to pronounce, and can be read aloud as "woke". Could suit utilities/stdlib. |

---

## Avoided names

These names are permanently excluded from the namespace due to trademark, cultural, or linguistic conflicts.

### boke — avoid
**Reason:** In Japanese, ボケ (boke) means "idiot" or "fool." It is widely known through anime, manga, and the manzai comedy tradition (the boke is the "stupid" half of a comedy duo). This meaning is globally recognised in tech-adjacent communities. Using this name for a product would invite ridicule and undermine credibility, particularly in Asian markets.

### coke — avoid
**Reason:** "Coke" is a registered trademark of The Coca-Cola Company and is also widely used as slang for cocaine. Both associations are strong enough to make this name unusable for any serious product.

### goke — avoid
**Reason:** Too phonetically close to "gook," a serious racial slur against people of East and Southeast Asian descent. The slur has roots in the Korean and Vietnam Wars and remains highly offensive. Even though "goke" is not itself a slur, the proximity is too close for comfort, particularly in international contexts.

### poke — avoid (soft)
**Reason:** "Poke" is a common English verb (to prod/jab), was a prominent Facebook feature, and overlaps with Pokémon branding. While not offensive, the namespace is heavily overloaded. Branding and SEO would be difficult. Could be reconsidered for internal tooling only if needed.

---

## Layer architecture

The `*oke` namespace maps to a layered architecture. The alphabetical order provides a rough guide to abstraction depth: letters closer to Z sit nearer the hardware, letters closer to A sit nearer the human.

```
┌─────────────────────────────────────────────────────────────┐
│  aoke   Human experience (perception, UX, light, sound)     │
├─────────────────────────────────────────────────────────────┤
│         Application & presentation layers                   │
│  doke?  eoke?  foke?                                        │
├─────────────────────────────────────────────────────────────┤
│         Intelligence & logic layers                         │
│  hoke?  ioke?  joke?  koke?  loke   moke                    │
├─────────────────────────────────────────────────────────────┤
│         Middleware & services layers                        │
│  noke?  ooke   qoke?  roke?                                 │
├─────────────────────────────────────────────────────────────┤
│         Core language & runtime                             │
│  toke   uoke?  voke?                                        │
├─────────────────────────────────────────────────────────────┤
│         System, governance & infrastructure                 │
│  soke   woke   xoke?  yoke?                                 │
├─────────────────────────────────────────────────────────────┤
│  zoke   Fundamental compute physics (hardware, silicon)     │
└─────────────────────────────────────────────────────────────┘

Legend: name = assigned | name? = reserved or open
        Avoided: boke, coke, goke, poke
```

The z-to-a ordering is a guideline, not a strict rule. Some names will inevitably serve cross-cutting concerns (e.g. woke as a principles charter applies to every layer, and soke oversees every layer). The primary purpose of the ordering is to make the stack intuitive and memorable.

---

## Naming rules

When assigning a new `*oke` name, follow these checks:

1. **Check this registry first.** If the name is listed as avoided, do not use it. If it is reserved, discuss with the team whether the proposed role still fits.
2. **Search for conflicts.** Before committing a new name, search for meanings in English, Japanese, Korean, Chinese, Spanish, Portuguese, Hindi, Arabic, Indonesian, and Afrikaans at minimum. Check Urban Dictionary, Wiktionary, and the OED.
3. **Check trademarks.** Search USPTO, EUIPO, and IP Australia for the four-letter name in software/technology classes.
4. **Prefer names with resonant existing meanings.** A name like "yoke" (joining workers together) or "roke" (mist) that aligns with its technical role is stronger than a completely empty name.
5. **Avoid names that are common English words with strong existing associations** (joke is the exception because it leans into the association deliberately).
6. **Update this document** when any name is assigned, reserved, or released.

---

## Revision history

| Date | Version | Change |
|------|---------|--------|
| 2026-04-06 | 0.1 | Initial draft. Established namespace registry, linguistic audit, layer architecture, and naming rules. |
| 2026-05-23 | 0.2 | Updated assigned names with current production status (Gate 2 PASS, loke in production, ooke serving tokelang.dev, moke reclassified as demo application). *(The Gate 2 PASS was withdrawn on 2026-11-15, owner decision D4: `docs/decisions/gate2-decision.md`.)* |
| 2026-09-19 | 0.3 | Story 132.14: character set corrected to 59, stdlib count to 57, loke size figures withdrawn as unreproducible. |
| 2026-12-26 | 0.4 | Story 141.1: soke moved from reserved to assigned, as stewardship and assurance (the agentic guardian of toke), with its conflict checks. yoke stays reserved, its role now given as general agent coordination, with its name conflicts listed. Added how woke, soke, loke and yoke differ. soke's old role (auth, governance and permissions) released, with the home of each part recorded. woke entry updated: repository started, charter drafted, not adopted, name conflicts listed. Layer diagram updated. Corrected against sources: status line version, name pattern ("letter", not "consonant"), stdlib count (67), tokenizer claim, what serves tokelang.dev, loke's processing claim, moke's dataset count, and the notes on doke, foke, ioke, noke, uoke, voke and xoke. |
