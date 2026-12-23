---
title: Language Specification
slug: index
section: spec
order: 0
---

Normative specification documents for the toke language, including grammar, semantics, and standard library signatures.

## Documents

- [Error Code Registry](/docs/spec/errors/) -- canonical error codes and their meanings
- [Pattern catalogue protocol v0.4](/docs/spec/patterns-protocol-v0.4/) -- Epic 131: how canonical (token-minimal AND runtime-best) forms are measured, decided and enforced; catalogue schema
- [Edit format v0.4](/docs/spec/edit-format-v0.4/) -- story 131.57 (proposed): the toke edit format, SEARCH/REPLACE blocks matched over toke tokens so an edit applies across `tkc --fmt`/`--min` layouts; how it was measured and chosen
- [Pattern catalogue v0.4](/docs/spec/patterns-v0.4/) -- **generated** from `patterns/catalogue.json`: every measured pattern, its candidate forms, numbers and verdict (canonical / hot path); do not hand-edit
- [Formal Semantics](/docs/spec/semantics/) -- type rules and evaluation semantics
- [Spec-Implementation Delta](/docs/spec/spec-implementation-delta/) -- known differences between spec and compiler
- [Standard Library Signatures](/docs/spec/stdlib-signatures/) -- normative function signatures for `std.*`
- [Language Specification v0.4 (Amendment)](/docs/spec/toke-spec-v0.4/) -- **current**; breaking v0.4 changes (`==` equality, expression-`if`, `&&`/`||`, backtrack-free grammar, `str.fields`)
- [Language Specification v0.3](/docs/spec/toke-spec-v0.3/) -- the full base specification (partially superseded by v0.4)
- [Grammar (EBNF)](https://github.com/karwalski/toke/blob/main/docs/spec/grammar.ebnf) -- machine-readable grammar of record, with Appendix A (FIRST-sets, bounded lookahead)
- [Idiom Standard v0.4](/docs/spec/idiom-v0.4/) -- normative minimal-code idiom rules
- [Memory Model Specification](/docs/spec/memory-model/) -- allocation, lifetime, concurrency, and FFI memory rules
- [Capability Model](/docs/spec/capabilities/) -- deny-by-default fs/net/env/process authority, scoped grants, grant channels, CAP001/CAP002 (ADR-0010, 138.19)
