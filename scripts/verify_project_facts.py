#!/usr/bin/env python3
"""
verify_project_facts.py — derive every countable project-scale fact from the
tree (Story 132.14).

Why this exists
---------------
Story 132.8 tried to source the whitepaper's project-scale numbers and could
verify none of them.  Every one was checkable in seconds and several were
wrong: "65 EBNF productions" (53), "38 standard library modules" (57),
"62+ conformance tests" / "90/90" (222 + 6), "99 epics, 500+ stories" (132 and
2,373).  Worse, two normative documents disagreed on the size of the character
set — the RFC said 56, the spec and the positioning brief said 55, and the
compiler said neither.

A number that nobody can reproduce is worse than no number.  This script is the
reproduction: it reads the tree, derives each fact, and prints the command that
derives it.  `docs/metrics-baseline.md` carries the same numbers in a "Project
facts" table, and `--check` fails when the two drift apart.

Usage:
    python3 scripts/verify_project_facts.py              # human-readable table
    python3 scripts/verify_project_facts.py --json       # machine-readable sheet
    python3 scripts/verify_project_facts.py --check      # diff against metrics-baseline.md,
                                                         # and gate the counts stated in
                                                         # src/** and in `tkc --help`
    python3 scripts/verify_project_facts.py --check-src  # only the src/** + --help gate
    python3 scripts/verify_project_facts.py --probe      # cross-check the character
                                                         # set against the built tkc
    python3 scripts/verify_project_facts.py --sync       # FILL every <!--fact:KEY--> span
                                                         # on the published surfaces
    python3 scripts/verify_project_facts.py --sync-check # fail if a span has drifted
Exit: 0 clean, 1 on drift (--check) or on an internal inconsistency (--probe).
"""
import glob
import json
import os
import re
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def workspace_root(root=ROOT):
    """The directory the sibling repositories live in.

    132.68 taught `make check-claims-all` to find it; 132.95 gives the scripts
    the same default, so a run from a worktree under ~/tk/tmpwork/ answers as a
    run from ~/tk/toke does instead of resolving siblings under tmpwork/. Order:
    $TOKE_WORKSPACE, then the parent of the MAIN checkout (`git rev-parse
    --git-common-dir` is <main>/.git from any worktree), then ROOT/.. .
    """
    env = os.environ.get("TOKE_WORKSPACE")
    if env:
        return os.path.abspath(env)
    try:
        out = subprocess.run(["git", "-C", root, "rev-parse", "--git-common-dir"],
                             capture_output=True, text=True, timeout=10)
        common = out.stdout.strip()
        if out.returncode == 0 and common:
            common = os.path.normpath(os.path.join(root, common))
            if os.path.basename(common) == ".git":
                return os.path.dirname(os.path.dirname(common))
    except (OSError, subprocess.SubprocessError):
        pass
    return os.path.abspath(os.path.join(root, ".."))


WORKSPACE = workspace_root()
# Sibling repo that holds the corpus freeze manifests.
CORPUS = os.path.join(WORKSPACE, "toke-corpus")

# Printable ASCII that the default profile rejects in structural position.
# Derived below from src/lexer.c; asserted against the binary under --probe.
LOWERCASE = 26
UPPERCASE = 26    # legacy profile only; the parser rejects A-Z in default
DIGITS = 10


def _read(path):
    with open(path, encoding="utf-8") as fh:
        return fh.read()


# ---------------------------------------------------------------------------
# Character set — src/lexer.c is the ground truth
# ---------------------------------------------------------------------------

def charset_facts():
    """Derive the default-profile alphabet from the lexer.

    The lexer decides the character set: every character it will not accept in
    a structural position gets E1003.  Three places in lex() matter:

      * `"` opens a string literal (handled before the symbol switch),
      * `#` is accepted with W1020 only as Python-comment *recovery* — it is a
        diagnostic affordance, not a member of the language alphabet,
      * the symbol switch: each `case 'c':` is a member unless that arm emits
        E1003 for PROFILE_DEFAULT (which is what `[` and `]` do).

    Letters are a-z; the lexer tolerates A-Z but the parser rejects an
    uppercase identifier (E2002 "expected identifier"), so uppercase is not in
    the alphabet.  `_` is rejected outright in PROFILE_DEFAULT (no-underscore,
    story 113.2a).
    """
    src = _read(os.path.join(ROOT, "src", "lexer.c"))
    # Isolate the single-character symbol switch inside lex().
    start = src.index("/* 5. Single-character symbols. */")
    end = src.index("default: {", start)
    body = src[start:end]

    arms = [m for m in re.finditer(r"case '(\\?.)':", body)]
    members, rejected, legacy_members = [], [], []
    for i, m in enumerate(arms):
        ch = m.group(1).replace("\\", "")
        arm = body[m.end():arms[i + 1].start() if i + 1 < len(arms) else len(body)]
        # An arm that emits E1003 with no profile guard other than
        # PROFILE_DEFAULT rejects the character in the default profile.
        if "LEX_E1003" in arm and "PROFILE_DEFAULT" in arm:
            rejected.append(ch)
        else:
            members.append(ch)
        # The same arms, read for PROFILE_LEGACY: `$` and `@` are the pair that
        # E1003 there, and `[` / `]` are members again.
        if "LEX_E1003" in arm and "PROFILE_LEGACY" in arm:
            legacy_rejects = True
        else:
            legacy_rejects = False
        if not legacy_rejects:
            legacy_members.append(ch)

    symbols = sorted(set(members) | {'"'})
    total = LOWERCASE + DIGITS + len(symbols)
    # Legacy adds A-Z (the parser accepts an uppercase identifier there:
    # is_ident_start_legacy) and `_` (is_ident_cont_legacy), and drops $ @.
    legacy_symbols = sorted(set(legacy_members) | {'"', "_"})
    return {
        "charset_symbols": len(symbols),
        "charset_symbol_list": "".join(symbols),
        "charset_total": total,
        "charset_lowercase": LOWERCASE,
        "charset_digits": DIGITS,
        "charset_legacy_symbols": len(legacy_symbols),
        "charset_legacy_symbol_list": "".join(legacy_symbols),
        "charset_legacy_total": LOWERCASE + UPPERCASE + DIGITS + len(legacy_symbols),
        "charset_rejected_in_default": "".join(sorted(set(rejected) | set("_\\'`,?"))),
        # `^` and `~` were reserved-and-unassigned in the March 2026 RFC draft;
        # story 114.8 assigned them.  Nothing in the set is reserved today.
        "charset_reserved_unassigned": 0,
    }


def probe_charset(facts):
    """Cross-check the derived alphabet against the built compiler."""
    tkc = os.path.join(ROOT, "tkc")
    if not os.path.exists(tkc):
        print("probe: tkc not built — skipping (run `make` first)")
        return 0
    accepted = set()
    with tempfile.TemporaryDirectory() as td:
        p = os.path.join(td, "probe.tk")
        for o in range(33, 127):
            c = chr(o)
            with open(p, "w", encoding="utf-8") as fh:
                fh.write("m=probe;f=main():$i64{let x=1;%s}" % c)
            r = subprocess.run([tkc, "--check", p], capture_output=True, text=True)
            if "E1003" not in (r.stdout + r.stderr):
                accepted.add(c)
    # The alphabet is lowercase + digits + symbols; the probe also accepts A-Z
    # (parser-rejected) and '#' (warning-only recovery), so exclude those.
    probed = {c for c in accepted if not c.isupper() and not c.isdigit()
              and not c.islower() and c != "#"}
    derived = set(facts["charset_symbol_list"])
    if probed != derived:
        print("probe MISMATCH: lexer.c derives %r, the binary accepts %r"
              % ("".join(sorted(derived)), "".join(sorted(probed))))
        return 1
    print("probe OK: src/lexer.c and the built tkc agree on %d symbols (%s)"
          % (len(derived), "".join(sorted(derived))))
    return 0


# ---------------------------------------------------------------------------
# Story 132.19 — the compiler's own strings may not drift from the lexer table
# ---------------------------------------------------------------------------
#
# Fixing the comments once was not enough: they had already rotted into "56-char"
# (and a list of 26 symbols under a label of 24, including `[` and `]`, which the
# default profile rejects).  These assertions re-derive the alphabet from
# src/lexer.c and then require that every count the compiler *states* — in any
# src/ comment or string, and in the `--help` text the user actually reads —
# agrees with it.

# Every "<N>-char" / "<N>-character" claim in src/** and in --help — but only
# where the line is talking about the language surface.  src/ is full of
# unrelated widths ("1-char str", "a 60-char string", "64-character hex"), so a
# claim counts only when the same line also says syntax / character set /
# alphabet, which every real claim site does.
CHAR_CLAIM = re.compile(r"(\d+)-char(?:acter)?\b")
CHAR_CLAIM_CONTEXT = re.compile(r"syntax|character set|charset|alphabet", re.I)
SRC_EXT = (".c", ".h")


def _expected_for(line, facts):
    """Which profile is this line talking about?"""
    legacy = "legacy" in line.lower()
    key = "charset_legacy_total" if legacy else "charset_total"
    return key, facts[key]


def _scan_char_claims(where, text, facts, bad):
    for n, line in enumerate(text.split("\n"), 1):
        if not CHAR_CLAIM_CONTEXT.search(line):
            continue
        for m in CHAR_CLAIM.finditer(line):
            key, expected = _expected_for(line, facts)
            if int(m.group(1)) != expected:
                bad.append((where, n, "states %r; the lexer table gives %s = %d"
                            % (m.group(0), key, expected)))


def _lexer_comment_facts(src):
    """Pull the counts the lexer.c header comment states, so they can be checked.

    Returns (default_symbols, legacy_symbols, rejected) where each symbol entry
    is (declared_count, listed_characters) or None when the line is missing.
    """
    head = src[src.index("* Character sets"):src.index("* Token storage")]
    out = {}
    profile = None
    for line in head.split("\n"):
        body = line.lstrip(" *")
        if body.startswith("Default mode"):
            profile = "default"
        elif body.startswith("Legacy mode"):
            profile = "legacy"
        m = re.match(r"- Symbols\s+(.*?)\s*\((\d+)\)\s*$", body)
        if m and profile:
            out[profile] = (int(m.group(2)), "".join(m.group(1).split()))
        m = re.search(r"rejects exactly (\d+) with E1003 in structural "
                      r"position:\s*(\S.*?)\s*$", body)
        if m:
            out["rejected"] = (int(m.group(1)), "".join(m.group(2).split()))
    return out


def check_compiler_strings(facts):
    """Story 132.19: src/** and `tkc --help` must state the derived counts."""
    bad = []

    # 1. The lexer.c header comment: declared counts and listed characters.
    lexer = _read(os.path.join(ROOT, "src", "lexer.c"))
    stated = _lexer_comment_facts(lexer)
    for profile, (count_key, list_key) in (
            ("default", ("charset_symbols", "charset_symbol_list")),
            ("legacy", ("charset_legacy_symbols", "charset_legacy_symbol_list"))):
        if profile not in stated:
            bad.append(("src/lexer.c", 0,
                        "the header comment has no '- Symbols ... (N)' line for "
                        "the %s profile" % profile))
            continue
        declared, listed = stated[profile]
        if declared != facts[count_key]:
            bad.append(("src/lexer.c", 0, "%s profile comment labels its symbol "
                        "list (%d); the lexer table has %d"
                        % (profile, declared, facts[count_key])))
        if len(listed) != declared:
            bad.append(("src/lexer.c", 0, "%s profile comment lists %d symbols "
                        "under a label of %d (%s)"
                        % (profile, len(listed), declared, listed)))
        if set(listed) != set(facts[list_key]):
            missing = "".join(sorted(set(facts[list_key]) - set(listed)))
            extra = "".join(sorted(set(listed) - set(facts[list_key])))
            bad.append(("src/lexer.c", 0, "%s profile comment lists the wrong "
                        "symbols: missing %r, should not list %r"
                        % (profile, missing, extra)))
    if "rejected" in stated:
        declared, listed = stated["rejected"]
        derived = facts["charset_rejected_in_default"]
        if set(listed) != set(derived) or declared != len(derived):
            bad.append(("src/lexer.c", 0, "the comment says the default profile "
                        "rejects %d characters (%s); the lexer rejects %d (%s)"
                        % (declared, listed, len(derived), derived)))
    else:
        bad.append(("src/lexer.c", 0, "the header comment no longer states which "
                    "printable ASCII characters the default profile rejects"))

    # 2. Every "<N>-char" claim anywhere under src/.
    for dirpath, _dirs, names in os.walk(os.path.join(ROOT, "src")):
        for name in sorted(names):
            if not name.endswith(SRC_EXT):
                continue
            path = os.path.join(dirpath, name)
            _scan_char_claims(os.path.relpath(path, ROOT), _read(path), facts, bad)

    # 3. The --help text the user actually reads.
    tkc = os.path.join(ROOT, "tkc")
    if os.path.exists(tkc):
        r = subprocess.run([tkc, "--help"], capture_output=True, text=True)
        _scan_char_claims("tkc --help", r.stdout + r.stderr, facts, bad)
    else:
        print("compiler strings: tkc not built — skipping --help (run `make`)")

    if bad:
        print("ERROR: the compiler states a character-set count that src/lexer.c "
              "does not support (story 132.19):\n")
        for where, line, msg in bad:
            print("  %s%s: %s" % (where, ":%d" % line if line else "", msg))
        print("\nThe lexer table is the ground truth. Re-derive with:\n"
              "  python3 scripts/verify_project_facts.py --probe\n"
              "then correct the comment / help string — never the table.")
        return 1
    print("compiler strings OK: src/** and tkc --help state %d (default) and "
          "%d (legacy), matching the lexer table."
          % (facts["charset_total"], facts["charset_legacy_total"]))
    return 0


def check_version_sources():
    """Story 136.60: VERSION, src/main.c and the release tag are three
    independently maintained statements of one fact, with nothing linking
    them.  That is how `2.8.0` survived the entire v0.4 language break --
    the `=`/`==` split, expression-`if`, the capability broker and every
    127.x fix all shipped under a version number nobody moved.

    The file is the ground truth.  `src/main.c` must agree with it, and the
    release workflow must derive its artefact version from the tag rather
    than from a third copy.
    """
    bad = []
    vpath = os.path.join(ROOT, "VERSION")
    version = _read(vpath).strip()
    if not version:
        print("ERROR: VERSION is empty or missing")
        return 1

    # 135.3j: the C sources read the version from src/version.h.  Before it,
    # main.c alone was checked, and the three other hand-written copies (the
    # WASM tkc_version(), the companion frontmatter and the DWARF producer)
    # all still said 0.3.0.
    vh = _read(os.path.join(ROOT, "src", "version.h"))
    m = re.search(r'#define\s+TKC_VERSION\s+"([^"]+)"', vh)
    if not m:
        bad.append(('src/version.h', 'no `#define TKC_VERSION "<x>"` found'))
    elif m.group(1).strip() != version:
        bad.append(('src/version.h',
                    'states %r; VERSION says %r' % (m.group(1).strip(), version)))
    main_c = _read(os.path.join(ROOT, "src", "main.c"))
    if not re.search(r'#define\s+VERSION\s+"toke\s*"\s*TKC_VERSION\b', main_c):
        bad.append(('src/main.c', 'VERSION is not `"toke " TKC_VERSION`'))
    # A version literal anywhere else in these sources is a copy that will
    # drift; each must spell it TKC_VERSION.
    for rel in ("main.c", "companion.c", "llvm.c", "wasm_api.c"):
        text = _read(os.path.join(ROOT, "src", rel))
        for lit in re.findall(r'(?:toke|tkc|compiler_version: \\")\s*\d+\.\d+\.\d+', text):
            bad.append(('src/' + rel, 'hard-codes the version: %r' % lit))

    wf = os.path.join(ROOT, ".github", "workflows", "release.yml")
    if os.path.exists(wf):
        text = _read(wf)
        # A literal semver in the workflow is a third source of the fact.
        for lit in set(re.findall(r'(?<![\w.])(\d+\.\d+\.\d+)(?![\w.])', text)):
            if lit != version and 'GITHUB_REF_NAME' not in text:
                bad.append(('.github/workflows/release.yml',
                            'hard-codes %r instead of deriving from the tag' % lit))

    if bad:
        print("ERROR: the version is stated in more than one place and they "
              "disagree (story 136.60):\n")
        for where, msg in bad:
            print("  %s: %s" % (where, msg))
        print("\nVERSION is the ground truth. Correct the other statement, "
              "never the file,\nand remember the built binary keeps the old "
              "string until `make` reruns.")
        return 1
    print("version sources OK: VERSION, src/version.h (read by main.c, "
          "companion.c, llvm.c, wasm_api.c) and the release workflow all "
          "state %s." % version)
    return 0


# ---------------------------------------------------------------------------
# The rest of the fact sheet
# ---------------------------------------------------------------------------

def keyword_facts():
    src = _read(os.path.join(ROOT, "src", "lexer.c"))
    block = re.search(r"KEYWORDS_DEFAULT\[\]\s*=\s*\{(.*?)\};", src, re.S).group(1)
    words = re.findall(r'\{\s*"([^"]+)"\s*,\s*(\w+)', block)
    reserved = [w for w, kind in words if kind != "TK_BOOL_LIT"]
    literals = [w for w, kind in words if kind == "TK_BOOL_LIT"]
    # m= i= t= f= are declaration heads: plain identifiers to the lexer,
    # disambiguated by the parser.  The published "14 keywords" counts them.
    heads = ["m", "i", "t", "f"]
    return {
        "keywords": len(reserved) + len(heads),
        "keywords_lexer_reserved": len(reserved),
        "keywords_declaration_heads": len(heads),
        "keyword_list": " ".join(heads + reserved),
        "boolean_literals": len(literals),
    }


def grammar_facts():
    path = os.path.join(ROOT, "docs", "spec", "grammar.ebnf")
    heads = re.findall(r"^([A-Za-z][A-Za-z0-9_]*)\s*=", _read(path), re.M)
    return {"grammar_productions": len(set(heads))}


def stdlib_facts():
    mods = glob.glob(os.path.join(ROOT, "stdlib", "*.tki"))
    return {"stdlib_modules": len(mods)}


def conformance_facts():
    # test/fuzz/ holds fuzz seed corpora (123.10), not conformance cases.
    yamls = [y for y in glob.glob(os.path.join(ROOT, "test", "**", "*.yaml"), recursive=True)
             if not os.path.relpath(y, ROOT).startswith(os.path.join("test", "fuzz") + os.sep)]
    shells = glob.glob(os.path.join(ROOT, "test", "conform", "*.sh"))
    by_series = {}
    for y in yamls:
        by_series[os.path.basename(os.path.dirname(y))] = \
            by_series.get(os.path.basename(os.path.dirname(y)), 0) + 1
    return {
        "conformance_cases_yaml": len(yamls),
        "conformance_cases_shell": len(shells),
        "conformance_cases_total": len(yamls) + len(shells),
        "conformance_by_series": by_series,
    }


def diagnostic_facts():
    """Documented codes, cross-checked against the codes src/ can actually emit.

    `scripts/check_error_codes.py` already owns the definition of "live" (a
    code defined by a `#define` or passed to diag_emit) and is the gate in
    `make ci`; reuse it rather than growing a second, subtly different one.
    """
    documented = set(re.findall(
        r"^###\s+([EW]\d{4})",
        _read(os.path.join(ROOT, "docs", "reference", "errors.md")), re.M))
    sys.path.insert(0, os.path.join(ROOT, "scripts"))
    import check_error_codes as cec
    defined = cec.collect_defined()
    live = set(defined) | set(cec.collect_emitted(defined))
    return {
        "diagnostic_codes_documented": len(documented),
        "diagnostic_codes_in_src": len(live),
        "diagnostic_codes_undocumented": sorted(live - documented),
    }


def pattern_facts():
    """Story 131.145: the pattern catalogue, counted rather than retyped.

    The canonical paragraph names the catalogue's size ("a 47-pattern
    catalogue"), and it went stale silently when str-char-read made the
    catalogue 47 entries: nothing derived the number. Rule 4 of
    check_metrics_claims.py now reads `patterns_catalogue_entries` from here.
    """
    entries = json.loads(_read(os.path.join(
        ROOT, "patterns", "catalogue.json")))["entries"]
    status = [e["verdict"]["status"] for e in entries]
    return {
        "patterns_catalogue_entries": len(entries),
        "patterns_catalogue_families": len({e["family"] for e in entries}),
        "patterns_provisional": status.count("provisional"),
        "patterns_blocked": status.count("blocked"),
        "patterns_hot_path": sum(1 for e in entries if e["verdict"]["hot_path"]),
    }


def corpus_facts():
    out = {}
    freeze = os.path.join(CORPUS, "regen", "freeze", "freeze_129_summary.json")
    if os.path.exists(freeze):
        d = json.loads(_read(freeze))
        out["corpus_records_v04_frozen"] = d["total"]
        out["corpus_freeze_id"] = d["freeze"]
    v02 = os.path.join(CORPUS, "corpus", "manifest.json")
    if os.path.exists(v02):
        out["corpus_records_v02_2026_04"] = json.loads(_read(v02))["total_entries"]
    return out


def repo_facts():
    """Story 132.25: the repository map, derived rather than retyped.

    `scripts/about/github_repo_descriptions.py` is the verified inventory — it is
    the file the owner runs against the live account (`--check`), so it is the one
    place in this tree that already knows every repository and its visibility.
    Derive the map from it and gate `docs/about/repos.md` against it, so the
    published map cannot drift back to a repo list that no longer exists (it
    claimed six repositories and named four that 404).
    """
    sys.path.insert(0, os.path.join(ROOT, "scripts", "about"))
    import github_repo_descriptions as grd
    private = {"toke-cloud", "toke-console"}
    archived = {"toke-benchmark", "toke-stdlib"}
    # Repositories prepared but not yet created on GitHub. Empty since the
    # Homebrew tap was pushed on 2026-10-01 (story 132.120); it is now a public
    # repository in the inventory like any other.
    unpublished = {"soke"}  # in development, not public yet
    names = [r[0] for r in grd.REPOS]
    public = [n for n in names if n not in private and n not in archived
              and n not in unpublished]
    return {
        "repos_public": len(public),
        "repos_private": len(private),
        "repos_archived": len(archived),
        "repos_undescribed": len(grd.UNDECIDED),
        "repo_list_public": sorted(public),
        "repo_list_private": sorted(private),
        "repo_list_archived": sorted(archived),
        "repo_list_undescribed": sorted(grd.UNDECIDED),
        "repos_unpublished": len(unpublished),
        "repo_list_unpublished": sorted(unpublished),
    }


def check_repo_map(facts):
    """docs/about/repos.md must name exactly the repositories the inventory knows."""
    path = os.path.join(ROOT, "docs", "about", "repos.md")
    text = _read(path)
    named = set(re.findall(r"karwalski/([A-Za-z0-9][A-Za-z0-9._-]*)", text))
    expected = set(facts["repo_list_public"]) | set(facts["repo_list_private"]) \
        | set(facts["repo_list_archived"]) | set(facts["repo_list_undescribed"]) \
        | set(facts["repo_list_unpublished"])
    missing = sorted(expected - named)
    extra = sorted(n for n in named - expected if n != "karwalski")
    if missing or extra:
        print("ERROR: docs/about/repos.md has drifted from the verified repository "
              "inventory in scripts/about/github_repo_descriptions.py:\n")
        for n in missing:
            print("  missing   karwalski/%s" % n)
        for n in extra:
            print("  not a repository in the inventory: karwalski/%s" % n)
        print("\nFix: update docs/about/repos.md, or the inventory if a repository "
              "was really added or removed. Story 132.25.")
        return 1
    lic_bad = check_repo_licences(text)
    if lic_bad:
        print("ERROR: the Licence/Copyright columns of docs/about/repos.md disagree "
              "with LICENCES/HOLDER in scripts/about/github_repo_descriptions.py:\n")
        for line in lic_bad:
            print("  " + line)
        print("\nFix: correct docs/about/repos.md, or the inventory if a "
              "repository's LICENSE really changed (LICENSING.md too). Story 132.132.")
        return 1
    lic_bad = check_licensing_md(_read(os.path.join(ROOT, "LICENSING.md")))
    if lic_bad:
        print("ERROR: the table in LICENSING.md disagrees with LICENCES in "
              "scripts/about/github_repo_descriptions.py:\n")
        for line in lic_bad:
            print("  " + line)
        print("\nFix: correct whichever is wrong; the repository's LICENSE file "
              "decides. Story 132.164.")
        return 1
    lic_bad, compared = check_licence_files(WORKSPACE)
    if lic_bad:
        print("ERROR: LICENCES in scripts/about/github_repo_descriptions.py disagrees "
              "with a repository's own LICENSE file:\n")
        for line in lic_bad:
            print("  " + line)
        print("\nFix: correct LICENCES, docs/about/repos.md and LICENSING.md. "
              "Story 132.164.")
        return 1
    print("licence table OK: LICENSING.md agrees, and so do the LICENSE files of "
          "%d repositories checked out here." % compared)
    print("repo map OK: docs/about/repos.md names all %d repositories in the inventory."
          % len(expected))
    return 0


def check_repo_licences(text):
    """Story 132.132: every repository the inventory gives a licence must sit
    in a repos.md table row whose Licence cell starts with that SPDX id and
    whose Copyright cell is the holder. The licence column went stale once
    (two repos still said "No licence file" after their LICENSE landed)
    because nothing read it back."""
    sys.path.insert(0, os.path.join(ROOT, "scripts", "about"))
    import github_repo_descriptions as grd
    seen, bad, header = {}, [], None
    for line in text.splitlines():
        if not line.startswith("|"):
            header = None
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if header is None:
            header = [c.lower() for c in cells]
            continue
        if set("".join(cells)) <= set("-: "):
            continue
        m = re.search(r"karwalski/([A-Za-z0-9][A-Za-z0-9._-]*)", cells[0])
        if not m or m.group(1) not in grd.LICENCES:
            continue
        repo = m.group(1)
        row = dict(zip(header, cells))
        lic, holder = row.get("licence"), row.get("copyright")
        seen[repo] = True
        if lic is None or holder is None:
            bad.append("karwalski/%s: its row has no Licence or no Copyright column"
                       % repo)
            continue
        want = grd.LICENCES[repo]
        if not lic.startswith(want):
            bad.append("karwalski/%s: Licence says %r; the inventory says %s"
                       % (repo, lic, want))
        if holder != grd.HOLDER:
            bad.append("karwalski/%s: Copyright says %r; the inventory says %s"
                       % (repo, holder, grd.HOLDER))
    for repo in sorted(set(grd.LICENCES) - set(seen)):
        bad.append("karwalski/%s: has a licence in the inventory but no row in a "
                   "table of docs/about/repos.md" % repo)
    return bad


def check_licensing_md(text):
    """Story 132.164: LICENSING.md's "Licence by repository" table gives every
    repository in LICENCES its licence, and names no other."""
    sys.path.insert(0, os.path.join(ROOT, "scripts", "about"))
    import github_repo_descriptions as grd
    seen, bad, on = set(), [], False
    for line in text.splitlines():
        if not line.startswith("|"):
            on = False
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if cells[:2] == ["Repository", "Licence"]:
            on = True
            continue
        if not on or len(cells) < 2 or set(cells[0]) <= set("-: "):
            continue
        said = cells[1].replace("Apache 2.0", "Apache-2.0")
        # `toke-models` (local `toke-model`): the bracket is a folder name
        for repo in re.findall(r"`([^`]+)`", cells[0].split("(")[0]):
            seen.add(repo)
            want = grd.LICENCES.get(repo)
            if want is None:
                bad.append("%s: in the table but not in LICENCES" % repo)
            elif not said.startswith(want):
                bad.append("%s: the table says %r; LICENCES says %s"
                           % (repo, cells[1], want))
    for repo in sorted(set(grd.LICENCES) - seen):
        bad.append("%s: in LICENCES but not in the table" % repo)
    return bad


# Repositories whose checkout under the workspace has another name.
LOCAL_DIR = {"toke-models": "toke-model", "ooke": "toke-ooke",
             "toke-web": "toke-website"}


def licence_of(text):
    """The SPDX id of a LICENSE file's text, or None when it is neither."""
    head = " ".join(text.split())[:400]
    if "Apache License" in head and "Version 2.0" in head:
        return "Apache-2.0"
    return "MIT" if "MIT License" in head else None


def check_licence_files(workspace):
    """Story 132.164: LICENCES against each LICENSE file at hand. A table checked
    only against itself said MIT for loke, which never was (132.163). A repository
    that is not checked out, or has no LICENSE there, is not judged."""
    sys.path.insert(0, os.path.join(ROOT, "scripts", "about"))
    import github_repo_descriptions as grd
    bad, compared = [], 0
    for repo, want in sorted(grd.LICENCES.items()):
        if want == "Proprietary":
            continue
        base = ROOT if repo == "toke" \
            else os.path.join(workspace, LOCAL_DIR.get(repo, repo))
        path = os.path.join(base, "LICENSE")
        if not os.path.isfile(path):
            continue
        compared += 1
        got = licence_of(_read(path))
        if got != want:
            bad.append("%s: LICENCES says %s; its LICENSE file is %s"
                       % (repo, want, got or "neither MIT nor Apache-2.0"))
    return bad, compared


def tracker_facts():
    t = _read(os.path.join(ROOT, "docs", "progress.md"))
    epics = {h.split(".")[0] for h in
             re.findall(r"^#{2,3}\s+Epic\s+(\d+(?:\.\d+)?)", t, re.M)}
    stories = set(re.findall(r"^\|\s*(\d+\.\d+[a-z0-9.]*)\s*\|", t, re.M))
    return {"epics": len(epics), "stories": len(stories)}


# Each fact carries the command that derives it, so the metrics file can print
# it and any reader can re-run it.
COMMANDS = {
    "charset_total":
        "python3 scripts/verify_project_facts.py --probe  # 26 lowercase + 10 digits + symbols, from src/lexer.c",
    "charset_symbols":
        "sed -n '/5. Single-character symbols/,/default: {/p' src/lexer.c | grep -c \"case '\"  # minus [ ] which E1003 in default, plus \"",
    "keywords":
        "sed -n '/KEYWORDS_DEFAULT/,/};/p' src/lexer.c  # 10 reserved words + m= i= t= f= declaration heads",
    "grammar_productions":
        "grep -cE '^[A-Za-z][A-Za-z0-9_]*[[:space:]]*=' docs/spec/grammar.ebnf",
    "stdlib_modules":
        "ls stdlib/*.tki | wc -l",
    "conformance_cases_yaml":
        "find test -name '*.yaml' | wc -l",
    "conformance_cases_shell":
        "ls test/conform/*.sh | wc -l",
    "conformance_cases_total":
        "find test -name '*.yaml' | wc -l; ls test/conform/*.sh | wc -l",
    "diagnostic_codes_documented":
        "grep -cE '^### [EW][0-9]{4}' docs/reference/errors.md",
    "diagnostic_codes_in_src":
        "python3 scripts/check_error_codes.py --list  # codes src/ defines or emits",
    "corpus_records_v04_frozen":
        "jq .total ../toke-corpus/regen/freeze/freeze_129_summary.json",
    "corpus_records_v02_2026_04":
        "jq .total_entries ../toke-corpus/corpus/manifest.json",
    "patterns_catalogue_entries":
        "jq '.entries | length' patterns/catalogue.json",
    "patterns_catalogue_families":
        "jq '[.entries[].family] | unique | length' patterns/catalogue.json",
    "patterns_provisional":
        "jq '[.entries[] | select(.verdict.status == \"provisional\")] | length' patterns/catalogue.json",
    "patterns_blocked":
        "jq '[.entries[] | select(.verdict.status == \"blocked\")] | length' patterns/catalogue.json",
    "patterns_hot_path":
        "jq '[.entries[] | select(.verdict.hot_path != null)] | length' patterns/catalogue.json",
    "epics":
        "grep -oE '^#{2,3} Epic [0-9]+' docs/progress.md | awk '{print $3}' | sort -u | wc -l",
    "stories":
        "grep -oE '^\\| [0-9]+\\.[0-9]+[a-z0-9.]* \\|' docs/progress.md | sort -u | wc -l",
    "repos_public":
        "python3 scripts/about/github_repo_descriptions.py --check  # verified inventory vs the live account",
}

# Rows that `--sync` writes but no gate pins: they move with every commit to
# docs/progress.md, so failing on them would make the table permanently red for
# reasons that are never a defect. Written so the table stays honest, excluded
# from drift reporting so --sync-check has a reachable green state (132.50).
LIVE_ROWS = {"epics", "stories"}

# Facts that the "Project facts" table in docs/metrics-baseline.md must carry
# verbatim.  --check fails when the file and the tree disagree.
CHECKED = [
    "charset_total", "charset_symbols", "keywords", "grammar_productions",
    "stdlib_modules", "conformance_cases_yaml", "conformance_cases_shell",
    "conformance_cases_total", "diagnostic_codes_documented",
    "diagnostic_codes_in_src", "corpus_records_v04_frozen",
    "corpus_records_v02_2026_04",
    "patterns_catalogue_entries", "patterns_catalogue_families",
    "patterns_provisional", "patterns_blocked", "patterns_hot_path",
    # `epics` and `stories` are deliberately NOT gated: they move with every
    # commit to docs/progress.md, so pinning them in the table would fail CI on
    # unrelated work. The table prints them with a date and the command; rule 4
    # of check_metrics_claims.py still reads the *live* value, so a published
    # "99 epics, 500+ stories" is caught exactly.
]


def collect():
    facts = {}
    for fn in (charset_facts, keyword_facts, grammar_facts, stdlib_facts,
               conformance_facts, diagnostic_facts, pattern_facts, corpus_facts,
               tracker_facts, repo_facts):
        facts.update(fn())
    return facts


BASELINE_MD = os.path.join(ROOT, "docs", "metrics-baseline.md")
BASELINE_BLOCK = re.compile(
    r"<!-- PROJECT-FACTS BEGIN -->(.*?)<!-- PROJECT-FACTS END -->", re.S)
# One row of the "Project facts" table: | `key` | **value** | derived by ... |
# The value cell is the only part this script writes; the "Derived by" prose is
# genuine hand-written documentation and is left alone.
BASELINE_ROW = re.compile(
    r"(?P<open>`(?P<key>[a-z0-9_]+)`\s*\|\s*\*\*)"
    r"(?P<value>[\d,]+)"
    r"(?P<close>\*\*)")
# The conformance row's prose carries the per-series split, which drifts for the
# same reason the values do, so it is derived too (story 132.50).
BASELINE_SERIES = re.compile(
    r"\(grammar (\d+), diagnostics (\d+), lexical (\d+)\)")


def _shown(value):
    """Render a fact the way the table renders it: thousands get commas."""
    return "{:,}".format(value) if value >= 1000 else str(value)


def _baseline_block(text):
    """The text of the PROJECT-FACTS block, or None if the markers are gone."""
    m = BASELINE_BLOCK.search(text)
    return m.group(1) if m else None


def check_against_baseline(facts):
    path = BASELINE_MD
    text = _read(path)
    block = _baseline_block(text)
    if block is None:
        print("ERROR: docs/metrics-baseline.md has no PROJECT-FACTS block.\n"
              "Regenerate it: python3 scripts/verify_project_facts.py --json")
        return 1
    stated = {m.group("key"): m.group("value")
              for m in BASELINE_ROW.finditer(block)}
    bad = []
    for key in CHECKED:
        if key not in facts:
            continue
        if key not in stated:
            bad.append((key, facts[key], "absent from the table"))
        elif int(stated[key].replace(",", "")) != facts[key]:
            bad.append((key, facts[key], stated[key]))
    if bad:
        print("ERROR: docs/metrics-baseline.md 'Project facts' has drifted from "
              "the tree:\n")
        for key, actual, claimed in bad:
            print("  %-30s tree says %-8s file says %s" % (key, actual, claimed))
            print("      derive with: %s" % COMMANDS.get(key, "(see script)"))
        print("\nDo not retype the number — re-derive it:\n"
              "  python3 scripts/verify_project_facts.py --sync\n"
              "Story 132.14; single write path, story 132.50.")
        return 1
    print("project facts OK: %d counts in docs/metrics-baseline.md match the tree."
          % len(CHECKED))
    return 0


# ---------------------------------------------------------------------------
# Story 132.36 — derived surfaces: the number is WRITTEN by this script
# ---------------------------------------------------------------------------
#
# Rule 4 of check_metrics_claims.py catches a published count that disagrees with
# the tree, but it only ever says "this is wrong" — a human then retypes the
# number, and that is where the drift comes from. The stdlib module count drifted
# TWICE in one day: 57 -> 56 when the window module was withdrawn, then back to 57
# when the archive module landed, with three surfaces left saying three different
# things (README 56, toke-model 56, the website "30+").
#
# A span marked `<!--fact:stdlib_modules-->57<!--/fact-->` is not typed. This
# script fills it from the tree, and `--sync-check` fails when a surface has
# drifted from what the tree says. Markdown and HTML both hide the comments, so
# the reader sees only the number.
FACT_SPAN = re.compile(
    r"(?P<open><!--\s*fact:(?P<key>[a-z0-9_]+)(?P<fmt>\|,)?\s*-->)"
    r"(?P<value>[^<]*)"
    r"(?P<close><!--\s*/fact\s*-->)")

# Surfaces that carry a derived span. A sibling repo that is not checked out is
# skipped, exactly as check-claims-all does.
SYNC_SURFACES = [
    "README.md",
    "../toke-model/docs/training-reset-128.md",
    "../toke-website/templates/index.tkt",
]


def sync_surfaces(facts, targets=None, write=False):
    """Fill (or check) every `<!--fact:KEY-->…<!--/fact-->` span."""
    paths = targets or SYNC_SURFACES
    drift, spans, files = [], 0, 0
    for rel in paths:
        if os.path.isabs(rel):
            path = rel
        elif rel.startswith("../"):
            path = os.path.join(WORKSPACE, rel[3:])  # 132.68 / 132.95
        else:
            path = os.path.join(ROOT, rel)
        if not os.path.exists(path):
            print("skip (not checked out): %s" % rel)
            continue
        files += 1
        text = _read(path)

        def fill(m):
            nonlocal spans
            spans += 1
            key = m.group("key")
            if key not in facts:
                drift.append((rel, key, m.group("value"),
                              "no such fact — run the script with no arguments "
                              "to list the fact sheet"))
                return m.group(0)
            value = facts[key]
            shown = "{:,}".format(value) if m.group("fmt") else str(value)
            if m.group("value") != shown:
                drift.append((rel, key, m.group("value"), shown))
            return m.group("open") + shown + m.group("close")

        new = FACT_SPAN.sub(fill, text)
        if write and new != text:
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(new)

    if drift and not write:
        print("ERROR: a published count has drifted from the tree (story "
              "132.36):\n")
        for rel, key, was, now in drift:
            print("  %s: %s is published as %r; the tree says %s"
                  % (rel, key, was, now))
            if key in COMMANDS:
                print("      derive with: %s" % COMMANDS[key])
        print("\nDo not retype the number — re-derive it:\n"
              "  python3 scripts/verify_project_facts.py --sync")
        return 1
    if write:
        print("derived facts: filled %d span(s) across %d surface(s)%s"
              % (spans, files, "; %d were stale" % len(drift) if drift else ""))
    else:
        print("derived facts OK: %d span(s) across %d surface(s) match the tree."
              % (spans, files))
    return 0


def sync_baseline(facts, write=False):
    """Fill (or check) the value cells of the "Project facts" table.

    Story 132.50: this table used to be the one derived surface with no write
    path — `--check` gated it but nothing filled it, so every legitimate change
    to the tree (a new conformance suite, a new error code) turned the gate red
    until a human retyped a number the tree already knew. It went red six times
    on 2026-09-22 alone, never once for a real defect. Now `--sync` writes it
    and `--check` verifies it, like every other derived surface.
    """
    text = _read(BASELINE_MD)
    m = BASELINE_BLOCK.search(text)
    if not m:
        print("ERROR: docs/metrics-baseline.md has no PROJECT-FACTS block.\n"
              "Regenerate it: python3 scripts/verify_project_facts.py --json")
        return 1
    block = m.group(1)
    drift, unknown, rows = [], [], 0

    def fill(row):
        nonlocal rows
        rows += 1
        key, was = row.group("key"), row.group("value")
        if key not in facts:
            unknown.append((key, was))
            return row.group(0)
        now = _shown(facts[key])
        if was != now:
            drift.append((key, was, now))
        return row.group("open") + now + row.group("close")

    new_block = BASELINE_ROW.sub(fill, block)

    # The conformance row states the per-series split in prose; derive it too.
    series = facts.get("conformance_by_series") or {}
    if series:
        def fill_series(sm):
            now = "(grammar %d, diagnostics %d, lexical %d)" % (
                series.get("grammar", 0), series.get("diagnostics", 0),
                series.get("lexical", 0))
            if sm.group(0) != now:
                drift.append(("conformance_by_series", sm.group(0), now))
            return now
        new_block = BASELINE_SERIES.sub(fill_series, new_block)

    # A gated fact with no row at all cannot be written — say so either way.
    present = {r.group("key") for r in BASELINE_ROW.finditer(block)}
    absent = [k for k in CHECKED if k in facts and k not in present]

    if write:
        if new_block != block:
            with open(BASELINE_MD, "w", encoding="utf-8") as fh:
                fh.write(text[:m.start(1)] + new_block + text[m.end(1):])
        print("derived facts: filled %d row(s) in docs/metrics-baseline.md%s"
              % (rows, "; %d were stale" % len(drift) if drift else ""))
    else:
        drift = [d for d in drift if d[0] not in LIVE_ROWS]
    if not write and drift:
        print("ERROR: the 'Project facts' table in docs/metrics-baseline.md has "
              "drifted from the tree (story 132.50):\n")
        for key, was, now in drift:
            print("  %-30s file says %-10s tree says %s" % (key, was, now))
            if key in COMMANDS:
                print("      derive with: %s" % COMMANDS[key])
        print("\nDo not retype the number — re-derive it:\n"
              "  python3 scripts/verify_project_facts.py --sync")
    elif not write:
        print("derived facts OK: %d row(s) in docs/metrics-baseline.md match "
              "the tree." % rows)

    if unknown:
        print("\nERROR: the table states facts this script cannot derive:")
        for key, was in unknown:
            print("  %s (stated %s) — no such fact; run the script with no "
                  "arguments to list the fact sheet" % (key, was))
    if absent:
        print("\nERROR: gated facts with no row in the table (add the row; "
              "--sync cannot create one):")
        for key in absent:
            print("  %s — tree says %s" % (key, _shown(facts[key])))

    if unknown or absent:
        return 1
    return 1 if (drift and not write) else 0


def main():
    facts = collect()
    if "--sync" in sys.argv or "--sync-check" in sys.argv:
        targets = [a for a in sys.argv[1:] if not a.startswith("-")]
        write = "--sync" in sys.argv
        rc = sync_surfaces(facts, targets or None, write=write)
        if not targets:
            rc |= sync_baseline(facts, write=write)
        return rc
    if "--json" in sys.argv:
        print(json.dumps({"facts": facts, "commands": COMMANDS}, indent=2,
                         sort_keys=True))
        return 0
    if "--check" in sys.argv:
        return (check_against_baseline(facts) | check_compiler_strings(facts)
                | check_version_sources()
                | check_repo_map(facts) | sync_surfaces(facts))
    if "--check-src" in sys.argv:
        return check_compiler_strings(facts) | check_version_sources()
    if "--probe" in sys.argv:
        return probe_charset(facts)
    width = max(len(k) for k in facts)
    for k in sorted(facts):
        v = facts[k]
        print("%-*s  %s" % (width, k, v if not isinstance(v, list) else v or "-"))
        if k in COMMANDS:
            print("%-*s    $ %s" % (width, "", COMMANDS[k]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
