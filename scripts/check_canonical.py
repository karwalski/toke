#!/usr/bin/env python3
"""
check_canonical.py — canonical facts block drift gate (Story 132.1 / 132.12).

Why this exists
---------------
Epic 132 criterion 2: **one** canonical facts block lives in a single source file
(`docs/about/canonical.md` + `docs/about/canonical.json`) and is reproduced *word
for word* on the home page, `/llms.txt`, the README of every toke repo, the
Hugging Face model card and the PyPI/npm/VS Code/Ollama descriptions. A copy that
has been re-worded is how "LL(1)", "13 keywords" and "52% fewer tokens" survived
for months on surfaces nobody was re-reading.

This gate stops a copy from drifting, and stops the two facts the spec has
already retired from coming back.

Rule 1 — BLOCK DRIFT. Every declared surface must reproduce the canonical blocks
it carries, verbatim modulo line wrapping, markdown code-span backticks (story
132.23) and, for HTML/template surfaces, tags and entities. A near-miss is
reported as drift with the first differing fragment; a total absence is reported
as missing.

Rule 1b — REGISTRY SURFACES (story 132.4). A registry description is a field on
someone else's website. Where it is fed by a file we commit (a package manifest,
a PyPI long description, a model card) that file is an enforced surface above.
Where it is only a web form, it is listed in AWAITING_PUBLISH and warns until the
owner publishes it — the nine entries there are the standing record that prepared
text is not the same thing as live text. `--strict` fails on them.

Rule 2 — STALE FACTS (story 132.12). "LL(1)" and "13 keywords" are contradicted
by our own normative spec: `docs/spec/toke-spec-v0.4.md` §E (the v0.3 strict-LL(1)
claim "was not accurate for the real grammar"; the verified property is
backtrack-free with bounded lookahead of up to 3 tokens) and §A (the keyword set
is 14: m i t f let if el lp br rt as mt sc mut). Either string fails unless the
sentence — or a line within CORRECTION_LINES of it — marks it as retired,
historical or quoted. Claim and correction are both read after inline markup is
removed (story 132.23), so a tag, a code span, a link or an entity neither hides
a correction nor smuggles a stale claim past the gate. The mechanical argument is unaffected and is what should be
written instead: a small backtrack-free grammar with bounded lookahead is still
cheap to constrain during decoding and cheap to parse.

Rule 2 also carries one retired VERDICT (story 132.69): Gate 1 was decided NOT
PASSED on 2026-09-22 (story 128.19), so "the verdict is re-opened", "has not been
re-decided" and a present-tense "Gate 1 PASS" are stale. Those sentences always sit
inside the Pass@1 correction, so the generic correction markers cannot excuse them;
only the decision itself ("NOT PASSED" or its date) in the same window does.

Usage:  python3 scripts/check_canonical.py [paths...] [--strict] [--list]
        A path argument resolves against the current directory, like any other
        command-line tool (story 132.87); with no path, the defaults below are
        scanned in this repository wherever the command is run from.
Exit:   0 clean (pending-story surfaces and files warn only), 1 on a violation,
        2 when a path argument does not exist.
        --strict also fails on the pending-story entries.
"""
import difflib
import html
import json
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# sibling repos live beside the MAIN checkout; from a worktree `dirname(ROOT)`
# is ~/tk/tmpwork. 132.68 taught the Makefile to pass the real workspace; 132.95
# makes it this script's own default, resolved as check-claims-all does.
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from verify_project_facts import workspace_root  # noqa: E402
WORKSPACE = workspace_root(ROOT)
CANON_JSON = os.path.join(ROOT, "docs", "about", "canonical.json")
CANON_MD = "docs/about/canonical.md"
CORRECTION_LINES = 1                       # how far a correction marker may sit

# ---------------------------------------------------------------- Rule 1 ----
# Surfaces that must carry the block. `story` marks a surface owned by another
# story: it warns, naming the owner, and only fails under --strict.
SURFACES = [
    # the source of truth itself — the .md must agree with the .json
    {"path": CANON_MD,
     "blocks": ["one_liner", "paragraph", "token_efficiency_short_form",
                "disambiguation", "disambiguation_structured_data", "subprojects"],
     "facts": ["purpose_one_sentence", "compiler"]},

    {"path": "README.md", "blocks": ["paragraph"]},

    # Story 132.126: 132.2 is done, so the home page and llms.txt are enforced.
    # The owner moved the home page's disambiguation into schema.org JSON-LD
    # (toke-website 077064e); a structured-data form (STRUCTURED_FORMS) in the
    # page or the layout it renders through satisfies the block.
    {"path": "../toke-website/templates/index.tkt", "blocks": ["one_liner", "disambiguation"]},
    {"path": "../toke-website/sites/tokelang.dev/llms.txt", "blocks": ["paragraph"]},
    # Story 132.141: llms.txt also copies the `compiler` fact (canonical.md §5).
    # Rule 2's "compiler: single-pass / LLVM-only" entry catches the old wording on
    # every other surface, copied or paraphrased.
    {"path": "../toke-website/sites/tokelang.dev/llms.txt", "facts": ["compiler"]},

    # repo READMEs, rewritten from the canonical block by story 132.10. These are
    # repository front pages, not registry descriptions: 132.4 owns the PyPI, npm,
    # VS Code, Ollama and Hugging Face fields, which are not files in this workspace.
    #
    # 132.14 corrected the paragraph's character-set count (55 -> 59) at the source and
    # 132.10 re-copied it into every README below, so these are enforced, not pending.
    {"path": "../toke-model/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-eval/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-mcp/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-ooke/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-tokenizer/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-corpus/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-spec/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-console/README.md", "blocks": ["paragraph"]},
    {"path": "../toke-test-programs/README.md", "blocks": ["paragraph"]},
    {"path": "../homebrew-toke/README.md", "blocks": ["one_liner"]},

    # Story 132.42: this carried "story": "132.9 / 132.2" and therefore warned.
    # The website README is a published README like every other one above and is
    # now enforced the same way.
    {"path": "../toke-website/README.md", "blocks": ["paragraph"]},

    # ------------------------------------------------------------ registries --
    # Story 132.4. A registry description is not a repo README: it is a field on
    # someone else's website. Where that field is fed by a file we commit — a
    # package manifest, a long description, a model card — the file is an
    # enforced surface here, so the text cannot drift between releases and a
    # publish is a release rather than a retype. Where the field exists only as a
    # web form (every GitHub description, and each registry's live page until the
    # next release), it is in AWAITING_PUBLISH below and warns instead.
    {"path": "../toke-tokenizer/python/pyproject.toml", "blocks": ["one_liner"]},
    {"path": "../toke-tokenizer/python/README.md", "blocks": ["one_liner"]},
    {"path": "../toke-tokenizer/docs/hf-model-card.md",
     "blocks": ["one_liner", "paragraph"]},
    {"path": "../toke-mcp/package.json", "blocks": ["one_liner"]},
    {"path": "../toke-mcp/npm-tkc/package.json", "blocks": ["one_liner"]},
    {"path": "../toke-mcp/vscode-toke/package.json", "blocks": ["one_liner"]},
    {"path": "../toke-mcp/vscode-toke/README.md", "blocks": ["one_liner", "paragraph"]},
    {"path": "../toke-model/huggingface/README.md", "blocks": ["one_liner", "paragraph"]},
    {"path": "../toke-model/ollama/README.md", "blocks": ["one_liner"]},

    # Story 127.495: the toke-model surfaces that state the Gate 2 result copy the
    # canonical `models` fact (canonical.md §8) word for word, so the D4 withdrawal
    # and the 55.6% caveat cannot drift out of them again (they had, until then).
    {"path": "../toke-model/README.md", "facts": ["models"]},
    {"path": "../toke-model/huggingface/README.md", "facts": ["models"]},
    {"path": "../toke-model/ollama/README.md", "facts": ["models"]},
]

# ------------------------------------------------------- awaiting publish ----
# Story 132.4 prepared the text for nine registry surfaces; publishing any of
# them is an outward-facing action the owner has to take, with credentials this
# repository does not hold. Each entry warns — naming what is live today, where
# the prepared text lives, and the command that applies it — and keeps warning
# until the owner publishes and the entry is deleted. Under --strict they fail,
# which is how story 132.5 can assert "every registry surface is live".
#
# The prose, the live text each one replaces and the owner checklist are in
# docs/about/registry-descriptions.md.
sys.path.insert(0, os.path.join(ROOT, "scripts", "about"))
import github_repo_descriptions as _grd  # noqa: E402
OTHER_REPOS = sum(1 for r in _grd.REPOS if r[0] != "toke")

AWAITING_PUBLISH = [
    {"surface": "GitHub karwalski/toke — description, homepage, 5 topics",
     "live": "description empty, no topics, no homepage (2026-09-19)",
     "source": "docs/about/registry-descriptions.md §1",
     "apply": "gh repo edit karwalski/toke --description ... (see §1)"},
    # 132.139: the count is derived from the inventory the apply command runs,
    # never typed -- it said 14 while that inventory held 16 other repositories.
    {"surface": "GitHub — the other %d toke repos" % OTHER_REPOS,
     "live": "every public repo description empty (2026-09-19)",
     "source": "scripts/about/github_repo_descriptions.py",
     "apply": "python3 scripts/about/github_repo_descriptions.py | sh"},
    {"surface": "PyPI toke-tokenizer",
     "live": "0.1.0 still advertises the withdrawn \"approximately 52% token "
             "reduction\" and does not say the wheel is the v0.3 tokenizer",
     "source": "../toke-tokenizer/python/pyproject.toml + python/README.md (0.1.1)",
     "apply": "python3 -m build && python3 -m twine upload dist/toke_tokenizer-0.1.1*"},
    {"surface": "npm @tokelang/mcp-server",
     "live": "0.1.0 description capitalises \"Toke\" and carries no one-liner",
     "source": "../toke-mcp/package.json (0.1.1)",
     "apply": "cd ~/tk/toke-mcp && npm publish --access public"},
    {"surface": "npm @tokelang/tkc",
     "live": "never published",
     "source": "../toke-mcp/npm-tkc/package.json (0.3.0)",
     "apply": "cd ~/tk/toke-mcp/npm-tkc && npm publish --access public"},
    {"surface": "VS Code marketplace tokelang.toke-language",
     "live": "0.2.2 display name and description capitalise \"Toke\"; listing "
             "never says what toke is",
     "source": "../toke-mcp/vscode-toke/package.json + README.md (0.2.3)",
     "apply": "cd ~/tk/toke-mcp/vscode-toke && npx vsce publish"},
    {"surface": "Hugging Face karwalski/toke (model card)",
     "live": "card carries the withdrawn 52% headline, the retired keyword count, "
             "a 55-character alphabet and an unqualified 100%",
     "source": "../toke-model/huggingface/README.md",
     "apply": "huggingface-cli upload karwalski/toke "
              "~/tk/toke-model/huggingface/README.md README.md"},
    {"surface": "Hugging Face karwalski/toke-tokenizer (model card)",
     "live": "card carries the withdrawn 52% and the per-example 19-vs-49 figure",
     "source": "../toke-tokenizer/docs/hf-model-card.md",
     "apply": "huggingface-cli upload karwalski/toke-tokenizer "
              "~/tk/toke-tokenizer/docs/hf-model-card.md README.md"},
    {"surface": "Ollama karwalski/toke",
     "live": "published with no readme (toke:latest, Q4_K_M, 4.7 GB; re-read "
             "2026-10-27 at ollama.com/karwalski/toke -- the 2026-09-19 404 "
             "probed the library/ path, 132.37a)",
     "source": "../toke-model/ollama/README.md § Registry description",
     "apply": "paste the description from the source file into the model's "
              "readme on ollama.com (owner: or remove the model, 132.24)"},
]

NEAR_MISS = 0.55        # similarity above which an absent block is "drifted"

# ------------------------------------------------------ structured data ----
# Story 132.126. A block may be carried as schema.org JSON-LD instead of visible
# text, but only where canonical.json declares that form: a block whose
# "form_of" names the visible block, with the JSON-LD "field" that carries it
# and the "same_as" URLs that must accompany it. The home page does this for the
# disambiguation (toke-website 077064e, owner). The structured form is checked
# word for word like the visible one; a page with neither still fails.
LAYOUT_CALL = re.compile(r"""\{!\s*layout\(\s*["']([^"']+)["']\s*\)\s*!\}""")
JSONLD_SCRIPT = re.compile(
    r"""<script[^>]*type\s*=\s*["']application/ld\+json["'][^>]*>(.*?)</script>""",
    re.S | re.I)


def structured_forms(canon):
    """{visible block key: structured block key} from canonical.json."""
    return {v["form_of"]: k for k, v in canon.get("blocks", {}).items()
            if isinstance(v, dict) and v.get("form_of")}


def jsonld_objects(full):
    """Every JSON-LD object in `full` and in the layout chain it renders through."""
    out, seen = [], set()
    while full and full not in seen and os.path.exists(full):
        seen.add(full)
        text = open(full, encoding="utf-8", errors="replace").read()
        for raw in JSONLD_SCRIPT.findall(text):
            try:
                data = json.loads(raw)
            except ValueError:
                continue
            stack = [data]
            while stack:
                obj = stack.pop()
                if isinstance(obj, list):
                    stack.extend(obj)
                elif isinstance(obj, dict):
                    out.append((full, obj))
                    stack.extend(obj.get("@graph", []) if isinstance(obj.get("@graph"), list) else [])
        m = LAYOUT_CALL.search(text)
        full = os.path.join(os.path.dirname(full), m.group(1) + ".tkt") if m else None
    return out


def check_structured(canon, full, key):
    """None when `full` carries block `key` as structured data, else (why, detail)."""
    spec = canon["blocks"][key]
    field, want = spec["field"], normalise(spec["value"])
    found = [(src, obj) for src, obj in jsonld_objects(full) if field in obj]
    if not found:
        return ("MISSING", "")
    for src, obj in found:
        got = normalise(str(obj[field]))
        if got != want:
            return ("DRIFTED", "%s %s: %s" % (os.path.basename(src), field,
                                             first_difference(got, want)))
        same = obj.get("sameAs", [])
        same = [same] if isinstance(same, str) else same
        lost = [u for u in spec.get("same_as", []) if u not in same]
        if lost:
            return ("DRIFTED", "%s sameAs lacks %s" % (os.path.basename(src), ", ".join(lost)))
    return None

# ---------------------------------------------------------------- Rule 2 ----
# 132.130: spec/ is a default target -- the published RFC lives there.
DEFAULT_TARGETS = ["docs", "spec", "README.md", "PROJECT_STATUS.md", "AGENTS.md"]
SCAN_EXT = (".md", ".txt", ".tkt", ".html", ".json", ".ebnf", ".gbnf",
            # story 132.15: the sibling repos publish facts from code too — MCP tool
            # descriptions (`toke-mcp/tools/*.js`), generator system prompts
            # (`toke-corpus/scripts/*.py`) and console page copy (`*.php`).
            ".py", ".js", ".php")

# Story 132.15: the guard also runs across the sibling repos, by passing their
# paths (absolute, or relative to this repo: `../toke-spec`). Claim surfaces are
# prose and metadata, so the walk prunes dependency trees and generated data —
# `../toke-corpus` alone holds 493,593 corpus JSON records.
EXCLUDE_DIRS = {
    ".git", ".hg", ".svn", "node_modules", "__pycache__", "site-packages",
    ".venv", "venv", ".tox", ".mypy_cache", ".pytest_cache", ".ruff_cache",
    ".cache", ".next", "dist", "build", "target", "vendor", "coverage",
    "corpus", "clean", "data", "store", "logs", "results", "output", "outputs",
    "checkpoints", "training-data",
}

# Files owned by another story: warn, never fail, until that story lands and the
# entry is deleted. Keep this list SHORT and always keyed to a story number.
#
# Story 132.128 deleted the five 132.8 entries (the toke whitepaper and RFC,
# docs/whitepaper/, spec/rfc/ and toke-spec/rfc/): 132.8 landed 2026-09-19, and
# the entries kept downgrading a "55-character set" and an open Gate 1 verdict
# to warnings for seven weeks after it.
PENDING = {
}
PENDING_PREFIXES = (
    # Story 132.42 removed ("../toke-website/", "132.9 / 132.2 — website roadmap
    # + home page"): a single prefix that took the whole public website out of
    # rule one. See the matching note in check_metrics_claims.py. Name
    # individual files with their story, never a repository.
    # 132.15 swept the rest of toke-spec: the v0.2/v0.3 documents now carry dated
    # archive banners and the live ones were corrected, so only the RFC is still pending.
    # 132.61: keyed by repository identity (check_metrics_claims.repo_key),
    # not by a path relative to this checkout.
    # 132.86 deleted the three toke-model entries keyed to 132.69: README.md,
    # huggingface/UPLOAD.md and the unpublished model card now state the
    # 2026-09-22 NOT PASSED decision, so Rule 2 fails them if it comes back.
)

# Not live claim surfaces: the tracker, historical backlogs, third-party reviews
# quoted as published, decision records and audits that record what was believed
# at the time, and the v0.3 spec (historical by definition — it carries a dated
# editor's note instead of an edit).
SKIP_PREFIXES = (
    "docs/progress.md",
    "docs/epics_and_stories.md",
    "docs/about/reviews/",
    # 127.477: docs/decisions/ is no longer here. A decision record is skipped
    # only once it carries the dated Archived banner (RECORD_PREFIXES and
    # skipped() in check_metrics_claims); a live one -- gate2-decision.md holds
    # the current Gate 2 status -- is a claim surface and is scanned.
    "docs/audits/",
    "docs/spec/toke-spec-v0.3.md",
    # canonical.json is NOT skipped: its "forbidden" object names the retired strings,
    # and only that object is exempt (see claims_table_lines below) — the rest of the
    # file is a live claim surface and is scanned like any other.
    "docs/about/canonical.md",        # the rule table, with its correction note
)

ARCHIVE_BANNER = re.compile(r"\*\*Archived\s+20\d\d-\d\d-\d\d", re.I)
ARCHIVE_HEAD = 40

STALE = [
    (re.compile(r"\bLL\(1\)"), "LL(1)",
     "backtrack-free (with bounded lookahead of up to 3 tokens) — toke-spec-v0.4.md §E"),
    (re.compile(r"\b(13|thirteen)[\s-]+keywords?\b", re.I), "13 keywords",
     "14 keywords: m i t f let if el lp br rt as mt sc mut — toke-spec-v0.4.md §A"),
    # Story 132.141 — the retired COMPILER fact. canonical.md §5 said "single-pass
    # C99, zero dependencies beyond LLVM": tkc has separate lexer, parser, resolver,
    # checker and lowering stages, links only libc, libm, zlib and pthreads, and
    # builds binaries by running clang on the LLVM IR it writes.
    # Story 132.143 — the same fact PARAPHRASED (docs/about/design.md:36 before
    # 132.143): "The compiler processes source in one forward pass. No multi-pass
    # resolution".  Only a single-pass claim tied to the compiler (or tkc) or to
    # compilation is caught; a single-pass parser of something else is not.
    (re.compile(r"\bsingle[\s-]+pass\s+C99\b|\bdependencies\s+beyond\s+LLVM\b"
                r"|\b(?:compiler|tkc)\b[^.]{0,60}?\b(?:one|a\s+single|single)[\s-]+(?:forward[\s-]+)?pass\b"
                r"|\bsingle[\s-]+pass\s+(?:compil(?:er|ation|es)|toke\s+compiler)\b"
                r"|\bno\s+multi[\s-]*pass\s+resolution\b", re.I),
     "compiler: single-pass / LLVM-only",
     "the `compiler` fact in canonical.json: C99; links only libc, libm, zlib and "
     "pthreads; emits LLVM IR and drives clang — canonical.md §5"),
    (re.compile(r"\bexactly one token of lookahead\b", re.I), "one-token lookahead",
     "bounded lookahead of up to 3 tokens on an enumerated set of productions"),
    # Story 132.69 — the retired Gate 1 VERDICT. The verdict was re-opened on
    # 2026-09-19 and decided on 2026-09-22: Gate 1 NOT PASSED (story 128.19). A
    # surface that still says the verdict "is re-opened" / "has not been
    # re-decided", or announces "Gate 1 PASS" as current, publishes a verdict that
    # no longer exists. The generic CORRECTION markers cannot excuse it: every one
    # of these sentences sits inside the Pass@1 *correction* ("corrected",
    # "withdrawn"), so that is exactly the wording that let eight surfaces keep the
    # open verdict after the decision. Only the decision itself excuses it -- see
    # VERDICT_DECIDED. Past tense ("was re-opened", "recorded PASS") is history and
    # never matches.
    (re.compile(r"(?i:\bverdict\b[^.\n]{0,30}\b(?:is|remains|stays)\s+re-?opened\b)"
                r"|(?i:\bre-?opened\s+and\s+(?:has\s+not|hasn['’]t)\s+been\s+re-?decided\b)"
                r"|\bGate[\s-]*1\s*[:—-]?\s*PASS\b"),   # PASS: upper case only
     "Gate 1 verdict open / PASS",
     "Gate 1 NOT PASSED — owner decision 2026-09-22, story 128.19 "
     "(docs/decisions/gate1-decision.md)",
     "verdict"),
    # Story 132.127 — the same retired verdict, PARAPHRASED: "Gate 1 required
    # >10% token reduction and Pass@1 >= 60%. Both criteria were met" (toke
    # docs/about/why.md:28 until Z122) passed every rule above. A sentence that
    # says both / all of the criteria (thresholds, conditions, requirements)
    # were met, exceeded, passed or satisfied is the PASS verdict in other
    # words. It is only a Gate 1 claim when "Gate 1" is in the same window
    # (GATE1_CONTEXT), so "both criteria were met" about anything else is left
    # alone; one criterion stated as met ("the token-reduction criterion stands
    # as met") never matches. Excused, like the verdict above, only by the
    # decision itself (VERDICT_DECIDED).
    (re.compile(
        r"(?i:\b(?:both|all)\s+(?:(?:two|three|of\s+(?:the|its))\s+)?"
        r"(?:gate[\s-]*1\s+|gate\s+|go/no-go\s+)?"
        r"(?:criteria|criterion|thresholds?|conditions|requirements|targets)\s+"
        r"(?:(?:were|was|are|is|have\s+been|had\s+been|got)\s+)?(?:both\s+)?"
        r"(?:met|exceeded|passed|satisfied|cleared|achieved)\b)"
        r"|(?i:\b(?:criteria|thresholds|conditions|requirements|targets)\s+"
        r"(?:were|are|have\s+been|had\s+been)\s+(?:both|all)\s+"
        r"(?:met|exceeded|passed|satisfied|cleared|achieved)\b)"
        r"|(?i:\b(?:met|exceeded|passed|satisfied|cleared)\s+(?:both|all)\s+"
        r"(?:(?:of\s+)?(?:the|its)\s+)?(?:two\s+|three\s+)?(?:gate[\s-]*1\s+)?"
        r"(?:criteria|thresholds|conditions|requirements|targets)\b)"),
     "Gate 1 PASS, paraphrased (both criteria met)",
     "Gate 1 NOT PASSED — owner decision 2026-09-22, story 128.19 "
     "(docs/decisions/gate1-decision.md)",
     "verdict-gate1"),
    # Story 127.459 — the retired Gate 2 VERDICT. The PASS recorded 2026-05-24
    # was withdrawn on 2026-11-15 (owner decision D4): Gate 2 has no standing
    # verdict and Gate 3, which never ran, is void. A surface that announces
    # "Gate 2 PASS" / "Gate 2: PASSED" publishes a verdict that no longer
    # exists. As for Gate 1, the generic CORRECTION markers cannot excuse it
    # ("superseded", "corrected" and the like sit beside the PASS on every
    # surface that kept it); only the withdrawal itself does -- see
    # GATE2_WITHDRAWN. Between "Gate 2" and the verdict it allows table cells
    # ("| Gate 2 | **PASSED** |"), punctuation, bold, and one linking word
    # ("Gate 2 verdict: PASS", "Gate 2 was PASSED"). "PASS" is matched in upper
    # case only, so the metric "Gate 2 Pass@1" is never caught; "passed" in any
    # case, since it is never a metric name.
    (re.compile(r"\bGate[\s-]*2\b[\s|:*—–-]*"
                r"(?:(?:verdict|status|result|outcome|was|is|has|had)\b[\s|:*—–-]*)?"
                r"(?:PASS(?:ED)?\b(?!@)|(?i:passed)\b)"),
     "Gate 2 PASS",
     "the Gate 2 PASS was withdrawn on 2026-11-15 (owner decision D4): Gate 2 "
     "has no standing verdict (docs/decisions/gate2-decision.md)",
     "verdict-gate2"),
]

# Story 132.127 — a paraphrased verdict is a Gate 1 claim only beside "Gate 1".
GATE1_CONTEXT = re.compile(r"\bgate[\s-]*(?:1|one)\b", re.I)

# Story 132.69 — the only thing that excuses the retired verdict is the decision
# that retired it, stated within the same paragraph window.
VERDICT_DECIDED = re.compile(r"\bnot\s+passed\b|\b2026-09-22\b", re.I)

# Story 127.459 — the only thing that excuses the retired Gate 2 verdict is its
# withdrawal (owner decision D4, 2026-11-15), stated within the same paragraph
# window AND about the verdict: "withdrawn" has to sit within 120 characters of
# a PASS/verdict word (either order) with no `.` between them, or the window
# says Gate 2 has "no standing verdict". A date or an unrelated "withdrawn headline" nearby does not excuse.
_G2_VERDICT_WORD = r"(?:\bPASS(?:ED)?\b(?!@)|\b(?i:passed|verdict)\b)"
_G2_WITHDRAW = r"\b(?i:withdr[ae]w(?:n|s|al)?)\b"
GATE2_WITHDRAWN = re.compile(
    _G2_VERDICT_WORD + r"[^.]{0,120}?" + _G2_WITHDRAW
    + r"|" + _G2_WITHDRAW + r"[^.]{0,120}?" + _G2_VERDICT_WORD
    + r"|\b(?i:no\s+standing\s+verdict)\b")

# Story 132.29 — a NEGATION of the retired fact itself: "it is NOT strict LL(1)",
# "there are not 13 keywords". This is built per stale fact from that fact's own
# pattern (see negation_of), so it is the claim being denied and not some other
# "not" in the paragraph: the negator has to sit within 40 characters of the
# claim with no sentence boundary between them.
NEGATOR = r"\b(?:not|no longer|never|isn['’]?t|aren['’]?t|wasn['’]?t|weren['’]?t)\b"

# A marker that the claim is being retired, quoted or historicised rather than
# made. It has to be *about* the claim: a bare "not" or "never" elsewhere in the
# sentence ("no backtracking", "the parser never needs...") is not a correction,
# and treating it as one is exactly how the stale wording survived.
CORRECTION = re.compile(
    r"never write|"
    r"\bretire(d|s)?\b|\bsupersede(d|s)?\b|\bwithdraw(n|s)?\b|"
    r"(is|was|were|as) wrong\b|\|\s*wrong\s*\||"
    r"\binaccurate\b|not accurate|\bhistorical(ly)?\b|\bformerly\b|"
    r"\bpreviously\b|\bobsolete\b|\bstale\b|\bcorrect(ed|ion)\b|"
    r"editor.s note|\b132\.12\b|except a small|except a closed|\bquot(e|ed|es)\b|"
    r"propagated|describe[sd] toke as|as published|\bassert(s|ed)\b|\bclaim(s|ed)?\b|"
    r"\bis 14\b|\bare 14\b|14 keywords|inherited|no longer", re.I)

_NEGATION_CACHE = {}


def negation_of(pat):
    """Regex matching an explicit denial of `pat`'s claim, wrapped or not."""
    if pat.pattern not in _NEGATION_CACHE:
        _NEGATION_CACHE[pat.pattern] = re.compile(
            NEGATOR + r"[^.\n]{0,40}(?:" + pat.pattern + ")", re.I)
    return _NEGATION_CACHE[pat.pattern]


# Story 132.23 — MARKUP BLINDNESS. This is a different defect from 132.29's
# line-wrap blindness: there the correction was on another *line*, here it is
# behind a *tag*. Rule 2 matched raw source text, so inline markup defeated both
# halves of the test. The built v0.4 spec page states the correction as
# `The keyword set is <strong>14</strong>` and the CORRECTION marker `\bis 14\b`
# could not see it, so a page that gets the fact right was reported as drift.
# The same blindness runs the other way and is the dangerous half: a genuinely
# stale `<strong>13</strong> keywords`, `` `13 keywords` `` or `[LL(1)](...)`
# slipped past the gate entirely. Markup is presentation; the claim is the text
# a reader sees. Both the claim line and the correction window are de-marked-up
# before matching, so emphasis, a code span, a link or an entity changes nothing
# about what the gate reads — in either direction.
INLINE_TAG = re.compile(r"</?[A-Za-z][A-Za-z0-9:.-]*(?:\s[^<>]*)?/?>")
MD_LINK = re.compile(r"\[([^\]\n]*)\]\([^()\s]*\)")


def demarkup(text):
    """The text a reader sees: inline markup removed, entities resolved.

    A tag becomes a space and the run is collapsed, so `is <strong>14</strong>`
    reads as "is 14" and `<strong>13</strong> keywords` reads as "13 keywords".
    Only a well-formed tag is stripped: a bare `<` in prose or code ("a < b > c")
    is left alone, because deleting it could *hide* a claim, and this function
    must never make the gate blinder than the raw text. Tags go before entities
    are resolved, so an escaped, literal `&lt;strong&gt;` stays visible text.
    """
    text = INLINE_TAG.sub(" ", text)
    text = MD_LINK.sub(r"\1", text)
    text = text.replace("`", "")                    # a code span is a delimiter
    text = html.unescape(text)
    text = text.replace("*", "").replace("_", "")   # emphasis is not content
    return re.sub(r"[^\S\n]+", " ", text.replace("\u00a0", " "))


def near_text(lines, i):
    """The window around line `i`, re-joined into the paragraph it belongs to.

    Story 132.29. Prose is hard-wrapped, so a sentence that retires a fact puts
    the negation and the fact on different lines:

        The grammar is backtrack-free with bounded lookahead of up to 3 tokens
        — it is NOT strict LL(1) (spec v0.4 §A keywords, §E grammar).

    Scoring each line on its own cannot see that "NOT", so the gate failed the
    one document that stated the retirement correctly. Re-joining the window
    restores the sentence. What keeps this from excusing real drift is that the
    proximity rules are unchanged: a negator still has to sit within 40
    characters of the claim with no `.` between them, so a "not" belonging to a
    neighbouring sentence is still not a correction — and a blank line is a
    paragraph boundary that is never joined across.

    Story 132.23 then de-marks-up the re-joined window, so a correction that
    is emphasised, linked or written as a code span still reads as one.
    """
    lo = max(0, i - CORRECTION_LINES)
    hi = min(len(lines), i + CORRECTION_LINES + 1)
    window = lines[lo:hi]
    k = i - lo                                   # the matched line, in `window`
    start = k
    while start > 0 and window[start - 1].strip():
        start -= 1
    end = k + 1
    while end < len(window) and window[end].strip():
        end += 1
    text = " ".join(ln.strip() for ln in window[start:end])
    return demarkup(text)                           # 132.23: markup is not content


def load_canonical():
    with open(CANON_JSON, encoding="utf-8") as fh:
        return json.load(fh)


def block_text(canon, key):
    if key in canon.get("blocks", {}):
        return canon["blocks"][key]["value"]
    if key in canon:
        return canon[key]["value"]
    raise KeyError("no canonical block named %r" % key)


ENTITIES = {"&mdash;": "—", "&ndash;": "–", "&amp;": "&", "&quot;": '"',
            "&#39;": "'", "&rsquo;": "’", "&lsquo;": "‘",
            "&ldquo;": "“", "&rdquo;": "”", "&nbsp;": " ",
            "&times;": "×", "&hellip;": "…"}


def normalise(text, markup=False):
    """Collapse the differences a faithful copy is allowed to have.

    Line wrapping, markdown blockquote markers and leading list bullets are not
    drift. For HTML/template surfaces, tags and character entities are not drift
    either. Wording, punctuation and numbers are.
    """
    if markup:
        for ent, ch in ENTITIES.items():
            text = text.replace(ent, ch)
        text = re.sub(r"<[^>]+>", " ", text)
    # Story 132.23 — a backtick is a markdown *delimiter*, not content. The
    # canonical paragraph and disambiguation blocks write `.tk` as a code span;
    # an HTML or template surface renders that as <code>.tk</code>, which the
    # tag-strip above reduces to a bare `.tk`. Comparing the two left a faithful
    # copy stuck at ~98% — indistinguishable from real drift, which is the whole
    # point of the rule. Stripped from BOTH sides so the comparison is of words.
    text = text.replace("`", "")
    text = re.sub(r"^[ \t]*>[ \t]?", "", text, flags=re.M)     # blockquote
    text = re.sub(r"^[ \t]*[-*][ \t]+", "", text, flags=re.M)  # bullet
    text = text.replace(" ", " ")
    return re.sub(r"\s+", " ", text).strip()


def best_window(haystack, needle):
    """Closest same-length window of `haystack` to `needle`, and its ratio."""
    n = len(needle)
    if n == 0 or len(haystack) < 8:
        return "", 0.0
    best, ratio = "", 0.0
    step = max(1, n // 12)
    for start in range(0, max(1, len(haystack) - n + 1), step):
        window = haystack[start:start + n]
        r = difflib.SequenceMatcher(None, window, needle).quick_ratio()
        if r <= ratio:
            continue
        r = difflib.SequenceMatcher(None, window, needle).ratio()
        if r > ratio:
            best, ratio = window, r
    return best, ratio


def first_difference(got, want):
    sm = difflib.SequenceMatcher(None, got, want)
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        return ("published: ...%s...\n                expected:  ...%s..."
                % (got[max(0, i1 - 24):i2 + 24].strip(),
                   want[max(0, j1 - 24):j2 + 24].strip()))
    return ""


def resolve(path):
    if path.startswith("../"):
        return os.path.normpath(os.path.join(WORKSPACE, path[3:]))
    return os.path.join(ROOT, path)


def check_awaiting():
    """Story 132.4 — registry fields whose publish the owner still has to run.

    These are not drifted copies; they are correct text that is not live yet.
    Reported in the warning shape used everywhere else so that --strict turns
    them into failures once story 132.5 expects them all published.
    """
    out = []
    for entry in AWAITING_PUBLISH:
        out.append((entry["surface"], 0,
                    "awaiting an owner-executed publish — live today: %s" % entry["live"],
                    "prepared text: %s\n      apply:         %s"
                    % (entry["source"], entry["apply"]),
                    "132.4 — registry descriptions (publish, then delete this entry)"))
    return out


ABSENT_SIBLINGS = []  # 127.88: surfaces skipped because their repo is not checked out


def check_surfaces(canon):
    """Rule 1 — every declared surface reproduces its blocks verbatim."""
    failures, warnings = [], []
    for surface in SURFACES:
        rel = surface["path"]
        full = resolve(rel)
        owner = surface.get("story")
        sink = warnings if owner else failures
        # 127.88: a sibling repository that is not checked out at all is a
        # fresh clone of toke alone, not a missing surface -- skip it by name,
        # the way check-claims-all does. A sibling that IS checked out but
        # lacks the file still fails below.
        if rel.startswith("../") and \
                not os.path.isdir(resolve("../" + rel[3:].split("/", 1)[0])):
            ABSENT_SIBLINGS.append(rel)
            continue
        if not os.path.exists(full):
            sink.append((rel, 0, "surface not present; the block has nowhere to live",
                         "", owner))
            continue
        markup = full.endswith((".tkt", ".html", ".htm"))
        try:
            hay = normalise(open(full, encoding="utf-8", errors="replace").read(), markup)
        except OSError as exc:
            sink.append((rel, 0, "unreadable: %s" % exc, "", owner))
            continue
        forms = structured_forms(canon)
        for key in surface.get("blocks", []) + surface.get("facts", []):
            want = normalise(block_text(canon, key))
            if want in hay:
                continue
            if markup and key in forms:                       # 132.126
                res = check_structured(canon, full, forms[key])
                if res is None:
                    continue
                if res[0] == "DRIFTED":
                    sink.append((rel, 0, "the %r block is absent and its structured-data "
                                 "form %r has DRIFTED" % (key, forms[key]), res[1], owner))
                    continue
            got, ratio = best_window(hay, want)
            if ratio >= NEAR_MISS:
                sink.append((rel, 0, "the %r block has DRIFTED (%.0f%% match)"
                             % (key, ratio * 100), first_difference(got, want), owner))
            else:
                sink.append((rel, 0, "the %r block is MISSING%s"
                             % (key, " (and so is its structured-data form %r)" % forms[key]
                                if markup and key in forms else ""), "", owner))
    return failures, warnings


def owner_of(rel, path=None):
    if rel in PENDING:
        return PENDING[rel]
    key = repo_key(path) if path else None
    for prefix, story in PENDING_PREFIXES:
        if rel.startswith(prefix) or (key and key.startswith(prefix)):
            return story
    return None


def check_stale(path, rel):
    """Rule 2 — the two retired facts, unless the line marks them as retired."""
    findings = []
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    # Story 132.15: a document that opens with `**Archived YYYY-MM-DD ...**` declares
    # itself a dated record rather than a live claim surface, the way
    # `docs/spec/toke-spec-v0.3.md` does. The banner has to name the correction — the
    # sibling-repo banners written by 132.15 all do — and it lives in the document,
    # where a reader sees it.
    if ARCHIVE_BANNER.search("\n".join(lines[:ARCHIVE_HEAD])):
        return findings
    # Story 132.15: a JSON claims table (canonical.json's "forbidden" object, a
    # "retired_claim" record) names the strings being retired — "LL(1)" and "13
    # keywords" are its KEYS. Only the table's own lines are exempt, located by brace
    # matching in check_metrics_claims.claims_table_lines, so the same wording asserted
    # anywhere else in the file still fails.
    table_lines = frozenset()
    if path.endswith(".json"):
        try:
            sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
            from check_metrics_claims import claims_table_lines
            table_lines = claims_table_lines(path)
        except Exception:                                    # pragma: no cover
            table_lines = frozenset()
    for i, line in enumerate(lines):
        if (i + 1) in table_lines:
            continue
        near = near_text(lines, i)
        # 132.23 — match what a reader sees, not the source: `13 keywords` and
        # <strong>13</strong> keywords are the same claim. The RAW line is still
        # what gets reported, so the human sees the text that has to change.
        claim = demarkup(line)
        for pat, label, fix, *kind in STALE:
            if not pat.search(claim):
                continue
            if kind == ["verdict-gate1"]:                     # 132.127
                if not GATE1_CONTEXT.search(near) or VERDICT_DECIDED.search(near):
                    continue
            elif kind == ["verdict"]:
                if VERDICT_DECIDED.search(near):
                    continue
            elif kind == ["verdict-gate2"]:                   # 127.459
                if GATE2_WITHDRAWN.search(near):
                    continue
            elif CORRECTION.search(near) or negation_of(pat).search(near):
                continue
            findings.append((rel, i + 1, 'stale fact "%s" — write %s' % (label, fix),
                             line.strip()[:200], owner_of(rel, path)))
            break
    return findings


# ---------------------------------------------------------------------------
# Generated mirrors (story 132.36)
# ---------------------------------------------------------------------------
# A directory that is a RENDERED OR COPIED mirror of docs this guard already
# scans at their source. Scanning the mirror reports the same page twice and —
# worse — the copy loses the FACTS_SKIP exemptions its source carries, so a
# changelog or the superseded v0.3 spec comes back as a live claim just because
# it was copied to a different path. Both mirrors below are written by a script
# and by nothing else (`scripts/sync_docs_content.sh`, `ooke build`), so there is
# nowhere in them to make a correction: the fix always belongs upstream.
#
# This is a path list, not a name list: `content/docs` cannot be excluded by the
# directory name `docs` without blinding the guard to every real doc tree.
# 132.61: one definition, recognised by structure (beside the script that
# writes it), shared with check_metrics_claims -- never by the checkout's name.
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from check_metrics_claims import (deployed_source, is_deployed_tree,  # noqa: E402
                                  is_generated_mirror, never_read, repo_key,
                                  walk_readable, RECORD_PREFIXES, sibling_record,
                                  scan_deployed_tree, report_stale_trees, STALE_TREES)
from check_metrics_claims import skipped as _record_skipped  # noqa: E402


def skipped(rel, path):
    """This guard's SKIP_PREFIXES, a sibling's record (138.71), or an archived
    decision record (127.477)."""
    if rel.startswith(SKIP_PREFIXES) or sibling_record(path):
        return True
    return rel.startswith(RECORD_PREFIXES) and _record_skipped(rel, path)


def scan_files(targets):
    out = []
    for t in targets:
        # 132.87: main() hands over absolute paths. A relative one here is
        # resolved against the cwd, never against ROOT -- the bug 132.79 fixed
        # in check_metrics_claims.py: `README.md` typed in toke-model scanned
        # toke's README and passed toke-model's own over.
        p = os.path.abspath(t)
        if never_read(p):              # 132.129: hidden_tests/ is never read
            continue
        if os.path.isfile(p):
            out.append(p)
        elif os.path.isdir(p):
            for dirpath, dirs, files in walk_readable(p):
                # 132.46: the website's deployed build/ is scanned; see
                # check_metrics_claims.is_deployed_tree for why.
                dirs[:] = [d for d in dirs
                           if (d not in EXCLUDE_DIRS
                               or (is_deployed_tree(os.path.join(dirpath, d))
                                   and scan_deployed_tree(os.path.join(dirpath, d))))
                           and not is_generated_mirror(os.path.join(dirpath, d))]
                for f in sorted(files):
                    if f.endswith(SCAN_EXT):
                        out.append(os.path.join(dirpath, f))
    return sorted(set(out))


def relpath(path):
    rel = os.path.relpath(path, ROOT)
    return rel if not rel.startswith("..") else "../" + os.path.relpath(path, WORKSPACE)


# --------------------------------------------------------------- selftest ----
# Story 132.29. Rule 2 was loosened so that a sentence which explicitly retires
# a fact stops being reported as that fact. A loosened gate is only worth having
# if it still fails on real drift, so the cases below pin BOTH halves, and the
# negative half is the point: every ACCEPT case here is a correction the gate
# must let through, and every REJECT case is wording that must keep failing.
SELFTEST = [
    # (accepted?, name, text)
    (True, "wrapped negation (toke-corpus/regen/syntax_card.md:26-27)",
     "The grammar is backtrack-free with bounded lookahead of up to 3 tokens — it is NOT\n"
     "strict LL(1) (spec v0.4 §A keywords, §E grammar, §G character set)."),
    (True, "negation on one line",
     "The grammar is not LL(1)."),
    (True, "explicitly retired",
     "The LL(1) claim was retired by the v0.4 spec."),
    (True, "wrapped keyword-count negation",
     "There are 14 keywords, so the v0.3 wording was not\n"
     "13 keywords as published."),

    # ---- the negative half: genuine drift, which must still fail ----
    (False, "bare claim", "The grammar is LL(1)."),
    (False, "bare claim, wrapped",
     "The grammar is context-free and\nLL(1) (every production is decidable)."),
    (False, "bare keyword count", "toke has 13 keywords."),
    # Story 132.69 — the retired Gate 1 verdict.
    (False, "open verdict inside the Pass@1 correction (README.md:92 before 132.69)",
     "Published as 63.7% until 2026-09-19 -- corrected: 58.8% is below the minimum, so "
     "**the Gate 1 verdict is re-opened and has not been re-decided** (story 128.19)."),
    (False, "open verdict, wrapped (1b-model-design.md:136-137 before 132.69)",
     "solutions generated it is 588/1,000 = 58.8% (story 128.19). 58.8% is below Gate 1's\n"
     "own >= 60% minimum, so the Gate 1 verdict is re-opened; see"),
    (False, "present-tense PASS (changelog.md:16 before 132.69)",
     "- **(2026-04-03)** **Gate 1 PASS**: 12.5% token reduction, corrected 2026-09-19."),
    (True, "verdict decided in the same sentence",
     "The verdict was re-opened on 2026-09-19, and on 2026-09-22 the owner decided "
     "Gate 1 NOT PASSED (story 128.19)."),
    (True, "recorded PASS is history",
     "Gate 1 recorded PASS on 2026-04-03 at 63.7% Pass@1."),
    (True, "open verdict followed by its decision on the next line",
     "The verdict is re-opened by the correction above;\n"
     "it was decided NOT PASSED on 2026-09-22."),
    # Story 132.127 — the verdict paraphrased.
    (False, "both criteria met (docs/about/why.md:28 before Z122)",
     "The project has explicit go/no-go gates. Gate 1 required greater than 10% token "
     "reduction and a Pass@1 rate of at least 60%. Both criteria were met -- the project "
     "proceeds to Phase 2."),
    (False, "both criteria met, wrapped onto the next line",
     "Gate 1 required greater than 10% token reduction and Pass@1 >= 60%.\n"
     "Both criteria were met."),
    (False, "met both thresholds", "toke met both Gate 1 thresholds on 2026-04-03."),
    (False, "all criteria exceeded", "Gate 1: all criteria exceeded."),
    (False, "criteria were both met", "The Gate 1 criteria were both met."),
    (False, "both Gate 1 criteria satisfied, emphasised",
     "**Both Gate 1 criteria were satisfied** (token reduction and Pass@1)."),
    # Story 127.459 — the withdrawn Gate 2 verdict (owner decision D4).
    (False, "present-tense Gate 2 PASS (about/ecosystem.md:12 before 3d88bcc4)",
     "Gate 2 PASS (2026-05-24): 100% compile Pass@1 on the curated set."),
    (False, "Gate 2 PASSED in a table cell", "| Gate 2 | **PASSED** | 2026-05-24 |"),
    (False, "Gate 2 PASSED in a padded table cell", "| Gate 2   |   PASSED   | 100% |"),
    (False, "Gate 2: **PASSED** in one cell", "| Gate 2: **PASSED** | 100% compile |"),
    (False, "lower-case Gate 2 passed", "In May, Gate 2 passed on the curated set."),
    (False, "Gate 2 verdict: PASS", "Gate 2 verdict: PASS (2026-05-24)."),
    (False, "Gate 2 PASS beside an unrelated withdrawn headline",
     "Gate 2 PASS on 2026-05-24.\nThe 12.5% headline is withdrawn (Epic 128)."),
    (False, "Gate 2 PASS beside a bare date", "Gate 2 PASS, reviewed 2026-11-15."),
    (False, "Gate 2 PASS beside a generic correction marker",
     "Gate 2 PASS — superseded figures corrected 2026-05-25 (stdlib fix)."),
    (True, "Gate 2 PASS with its withdrawal in the same sentence",
     "The Gate 2 PASS of 2026-05-24 was withdrawn on 2026-11-15 (owner decision D4)."),
    (True, "Gate 2 PASS, withdrawal wrapped onto the next line",
     "Gate 2 PASS (recorded 2026-05-24) --\nwithdrawn: Gate 2 has no standing verdict."),
    (True, "Gate 2 Pass@1 is a metric, not the verdict",
     "Gate 2 Pass@1 was 55.6% functional on a set whose 200-eval half may be corpus-derived."),
    (True, "one criterion met is not the verdict (docs/about/why.md:28 after Z122)",
     "Gate 1 required greater than 10% token reduction and a Pass@1 rate of at least "
     "60%. The token-reduction criterion stands as met; the Pass@1 criterion does not."),
    (True, "both criteria met, decided in the same sentence",
     "Gate 1 was recorded as passed because both criteria were met, but on 2026-09-22 "
     "the owner decided Gate 1 NOT PASSED."),
    (True, "both criteria met about something other than Gate 1",
     "The tokenizer acceptance review had two criteria. Both criteria were met."),
    (True, "both criteria NOT met",
     "Gate 1 required two criteria; both criteria were not met at the corrected 58.8%."),
    (True, "a requirement, not a result",
     "Gate 1 requires both criteria to be met before Phase 2 opens."),
    (False, "one-token lookahead", "The parser needs exactly one token of lookahead."),
    # Story 132.141 — the retired compiler fact, as it was published.
    (False, "single-pass C99, LLVM-only (canonical.md §5 before 132.141)",
     "tkc, the reference compiler: single-pass C99, zero dependencies beyond LLVM, native"),
    (False, "single-pass C99 in a JSON string (npm-tkc/package.json before 132.141)",
     '  "description": "tkc, the reference toke compiler and checker: single-pass C99, '
     'native binaries, structured diagnostics.",'),
    (False, "LLVM-only vendor claim (soc2-readiness.md:94 before 132.141)",
     "| CC9.1 Vendor management | No third-party dependencies beyond LLVM and libc | x |"),
    (True, "the retired compiler fact, named as retired",
     "It replaced the retired wording \"single-pass C99, zero dependencies beyond LLVM\"."),
    (True, "single-pass about something else",
     "The JSON stream parser is single-pass and not thread-safe."),
    # Story 132.143 — the paraphrase, as docs/about/design.md:36 published it.
    (False, "one forward pass (design.md:36 before 132.143)",
     "1. **Single-pass parsing.** The compiler processes source in one forward pass. "
     "No multi-pass resolution, no deferred disambiguation."),
    (False, "no multi-pass resolution, on its own",
     "There is no multi-pass resolution and no deferred disambiguation."),
    (False, "a single-pass compiler",
     "toke ships a fast single-pass compiler, tkc."),
    (False, "tkc compiles in a single pass",
     "tkc compiles each file in a single pass."),
    (True, "the parser reads its input once (a true claim, design.md after 132.143)",
     "1. **Backtrack-free parsing.** The parser reads the token stream once, front to "
     "back, and never rescans consumed input."),
    (True, "the compiler's real stages",
     "The compiler runs separate lexer, parser, name-resolution, type-checking and "
     "IR-lowering stages."),
    (False, "negation of something else in the previous sentence",
     "The parser does not backtrack. The grammar is LL(1)."),
    (False, "negation of something else, wrapped",
     "The parser does not backtrack over the token stream\n"
     "and the grammar is LL(1)."),
    (False, "negation across a paragraph break",
     "That is not what we do\n\nThe grammar is LL(1)."),
    (False, "negation too far from the claim",
     "It is not the case that the grammar described in ADR-0001 is strict LL(1)."),
    (False, "correction two lines away, outside the window",
     "The v0.3 spec said the grammar is LL(1).\n"
     "It shipped that way for months.\n"
     "That claim was retired."),

    # ---- story 132.23: the same two halves, now behind inline markup ----
    # Accepted: a correction the reader can see but the raw source hides.
    (True, "correction in a <strong> tag (toke-website built v0.4 spec page, 170-171)",
     "<p>The keyword set is <strong>14</strong> (verified against the lexer keyword table):\n"
     "<code>m i t f let if el lp br rt as mt sc mut</code>. The v0.3 &quot;13 keywords&quot; wording\n"
     "(and the <code>grammar.ebnf</code> header) is retired."),
    (True, "correction in a code span",
     "The keyword set is `14` (verified against the lexer keyword table).\n"
     "The v0.3 13 keywords list is the one that shipped."),
    (True, "correction behind a markdown link",
     "The keyword set is [14](/docs/spec/toke-spec-v0.4#a).\n"
     "The v0.3 13 keywords list is the one that shipped."),
    (True, "correction separated by a non-breaking space entity",
     "The keyword set is&nbsp;14.\nThe v0.3 13 keywords list is the one that shipped."),
    (True, "negation inside emphasis tags",
     "The grammar is <em>not</em> <strong>LL(1)</strong>."),

    # ---- and the half that matters: drift dressed up in markup still fails ----
    (False, "stale claim in a <strong> tag",
     "toke has <strong>13</strong> keywords."),
    (False, "stale claim in a code span",
     "toke has `13 keywords`."),
    (False, "stale claim behind a markdown link",
     "The grammar is [LL(1)](/docs/decisions/ADR-0001)."),
    (False, "stale claim in emphasis, wrapped across a line",
     "The grammar is context-free and\n<em>LL(1)</em> (every production is decidable)."),
    (False, "stale claim as an HTML-entity quotation with no correction",
     "The spec calls the grammar &quot;<b>LL(1)</b>&quot; throughout."),
    (False, "markup negation of a different clause in the previous sentence",
     "The parser does <strong>not</strong> backtrack. The grammar is <em>LL(1)</em>."),
    (False, "markup negation too far from the claim",
     "It is <strong>not</strong> the case that the grammar described in ADR-0001 "
     "is strict <em>LL(1)</em>."),
    (False, "a tag is not a paragraph break: the correction is still two lines away",
     "<p>The v0.3 spec said the grammar is <em>LL(1)</em>.</p>\n"
     "<p>It shipped that way for months.</p>\n"
     "<p>That claim was retired.</p>"),
    (False, "an escaped, literal tag is text and hides nothing",
     "Write &lt;strong&gt;13 keywords&lt;/strong&gt; in the card."),
    (False, "a bare less-than in prose is not a tag and must not eat the claim",
     "When a < b > c holds, the grammar is LL(1)."),
]

# Rule 1 (story 132.23). The canonical blocks write `.tk` as a markdown code
# span; an HTML surface renders it as <code>.tk</code>. Before the backtick was
# dropped from both sides, a byte-faithful HTML copy scored ~98% and was
# reported as DRIFTED, so the one signal the rule exists to give — this copy has
# been re-worded — could not be told from a formatting artefact. The negative
# case is the point: a copy that really has been re-worded must still be caught.
SELFTEST_RULE1 = [
    # (should_match?, name, canonical text, surface text, markup?)
    (True, "code span vs <code> rendering",
     "not Tokelau or its `.tk` country-code domain, and not tokelang.com",
     "<p>not Tokelau or its <code>.tk</code> country-code domain, and not "
     "tokelang.com</p>", True),
    (True, "code span vs code span (markdown surface)",
     "not Tokelau or its `.tk` country-code domain",
     "Preamble.\n\nnot Tokelau or its `.tk` country-code domain\n", False),
    (True, "entity and line wrapping are still not drift",
     "toke — a language",
     "<p>toke &mdash;\na language</p>", True),
    (False, "a re-worded HTML copy is still drift",
     "not Tokelau or its `.tk` country-code domain, and not tokelang.com",
     "<p>not Tokelau or the <code>.tk</code> domain, and not tokelang.com</p>", True),
    (False, "a changed number is still drift",
     "It has 14 keywords and a 59-character set",
     "<p>It has <strong>13</strong> keywords and a 59-character set</p>", True),
]


def selftest_rule1():
    """Rule 1 — a faithful copy matches; a re-worded one still does not."""
    bad = 0
    for should, name, want_raw, surface, markup in SELFTEST_RULE1:
        want = normalise(want_raw)
        hay = normalise(surface, markup)
        ok = (want in hay) if should else (want not in hay)
        if not ok:
            bad += 1
            _, ratio = best_window(hay, want)
            print("SELFTEST FAIL [rule 1 %s] %s: %.0f%% match"
                  % ("match" if should else "drift", name, ratio * 100))
    return bad


def selftest_structured():
    """132.126 — a block's structured-data form satisfies it; neither form fails.

    Fixture: a template page that renders through `{! layout("base") !}`, as the
    website's index.tkt does, with the JSON-LD (if any) in the layout. The
    negative controls are the point: a page with neither the visible block nor
    the JSON-LD form, a re-worded JSON-LD description, and a JSON-LD object that
    drops a canonical sameAs URL must all still fail."""
    import tempfile
    global SURFACES
    canon = load_canonical()
    spec = canon["blocks"]["disambiguation_structured_data"]
    visible = canon["blocks"]["disambiguation"]["value"]

    def jsonld(desc, same):
        return ('<script type="application/ld+json">\n%s\n</script>'
                % json.dumps({"@context": "https://schema.org",
                              "@type": "SoftwareApplication", "name": "toke",
                              spec["field"]: desc, "sameAs": same}, indent=2))

    page = '{! layout("base") !}\n{! block("content") !}\n<p>%s</p>\n{! end !}\n'
    reworded = spec["value"].replace("unrelated to the slang term", "not the slang term")
    cases = [
        # (passes?, name, index.tkt body, base.tkt head)
        (True, "visible block, no JSON-LD", page % visible, "<head></head>"),
        (True, "JSON-LD form in the layout (toke-website 077064e)", page % "Hero.",
         "<head>%s</head>" % jsonld(spec["value"], spec["same_as"])),
        (True, "JSON-LD form in the page itself", page % jsonld(spec["value"], spec["same_as"]),
         "<head></head>"),
        (False, "neither the visible block nor the JSON-LD form", page % "Hero.",
         "<head></head>"),
        (False, "JSON-LD present but carries a different field only", page % "Hero.",
         '<script type="application/ld+json">{"description": "%s"}</script>' % spec["value"]),
        (False, "re-worded JSON-LD description", page % "Hero.",
         "<head>%s</head>" % jsonld(reworded, spec["same_as"])),
        (False, "JSON-LD sameAs drops the GitHub URL", page % "Hero.",
         "<head>%s</head>" % jsonld(spec["value"], ["https://tokelang.dev"])),
    ]
    bad, saved = 0, SURFACES
    try:
        for passes, name, index_body, base_body in cases:
            with tempfile.TemporaryDirectory() as tmp:
                for fname, body in (("index.tkt", index_body), ("base.tkt", base_body)):
                    with open(os.path.join(tmp, fname), "w", encoding="utf-8") as fh:
                        fh.write(body)
                SURFACES = [{"path": os.path.join(tmp, "index.tkt"),
                             "blocks": ["disambiguation"]}]
                failures, warnings = check_surfaces(canon)
            ok = (not failures and not warnings) if passes else bool(failures)
            if not ok:
                bad += 1
                print("SELFTEST FAIL [rule 1 structured %s] %s: %s"
                      % ("accept" if passes else "reject", name,
                         failures[0][2] if failures else "not flagged"))
    finally:
        SURFACES = saved
    return bad, len(cases)


def selftest_workspace():
    """132.95: a worktree resolves its siblings beside the MAIN checkout.

    Builds <tmp>/ws/toke (a git repo) with a worktree at <tmp>/ws/tmpwork/wt;
    from the worktree, dirname(ROOT) is <tmp>/ws/tmpwork -- the answer both
    scripts used to give -- and the workspace is <tmp>/ws."""
    import subprocess
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        ws = os.path.realpath(os.path.join(tmp, "ws"))
        main = os.path.join(ws, "toke")
        wt = os.path.join(ws, "tmpwork", "wt")
        os.makedirs(main)
        env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
                   GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t")
        env.pop("GIT_INDEX_FILE", None)
        env.pop("GIT_DIR", None)
        for cmd in (["git", "init", "-q", main],
                    ["git", "-C", main, "commit", "-q", "--allow-empty", "-m", "x"],
                    ["git", "-C", main, "worktree", "add", "-q", "--detach", wt]):
            if subprocess.run(cmd, env=env, capture_output=True).returncode:
                print("SELFTEST FAIL [workspace] could not build the fixture: %s"
                      % " ".join(cmd))
                return 1
        saved = os.environ.pop("TOKE_WORKSPACE", None)
        try:
            got = {"main": workspace_root(main), "worktree": workspace_root(wt)}
        finally:
            if saved is not None:
                os.environ["TOKE_WORKSPACE"] = saved
        bad = 0
        for where, val in got.items():
            if os.path.realpath(val) != ws:
                bad += 1
                print("SELFTEST FAIL [workspace] from the %s the workspace resolved "
                      "to %s, not %s" % (where, val, ws))
        return bad


def selftest():
    import tempfile
    sbad, nstructured = selftest_structured()
    from check_metrics_claims import (selftest_decision_records,   # 127.477
                                      selftest_sibling_records)    # 138.71
    bad = selftest_rule1() + selftest_workspace() + sbad + \
        selftest_decision_records(skipped, "canonical") + \
        selftest_sibling_records(skipped, "canonical")
    for accept, name, text in SELFTEST:
        with tempfile.NamedTemporaryFile("w", suffix=".md", encoding="utf-8",
                                         delete=False) as fh:
            fh.write(text + "\n")
            tmp = fh.name
        try:
            found = check_stale(tmp, "selftest.md")
        finally:
            os.unlink(tmp)
        ok = (not found) if accept else bool(found)
        if not ok:
            bad += 1
            print("SELFTEST FAIL [%s] %s: %s"
                  % ("accept" if accept else "reject", name,
                     "flagged: %s" % found[0][2] if found else "not flagged"))
    total = len(SELFTEST) + len(SELFTEST_RULE1) + 1 + nstructured
    if bad:
        print("\nselftest: %d of %d cases wrong — the canonical-facts gate is not "
              "behaving as documented." % (bad, total))
        return 1
    print("selftest: %d cases OK — %d Rule 2 (%d corrections accepted, %d stale "
          "claims still rejected) and %d Rule 1 (%d faithful copies matched, "
          "%d re-wordings still caught), %d Rule 1 structured-data form (132.126), "
          "plus worktree workspace resolution (132.95)."
          % (total, len(SELFTEST),
             sum(1 for c in SELFTEST if c[0]), sum(1 for c in SELFTEST if not c[0]),
             len(SELFTEST_RULE1),
             sum(1 for c in SELFTEST_RULE1 if c[0]),
             sum(1 for c in SELFTEST_RULE1 if not c[0]), nstructured))
    return 0


def main():
    if "--selftest" in sys.argv:
        return selftest()
    argv = [a for a in sys.argv[1:] if not a.startswith("--")]
    strict = "--strict" in sys.argv
    # 132.87: an argument is the caller's path, so it resolves against the cwd
    # (`README.md`, typed in toke-model, is toke-model's README). Only the
    # DEFAULTS are this repository's own, so only they are joined to ROOT.
    targets = ([os.path.abspath(t) for t in argv] if argv
               else [os.path.join(ROOT, t) for t in DEFAULT_TARGETS])
    for t in targets:
        if not os.path.exists(t):
            print("ERROR: no such path: %s" % t)
            return 2

    canon = load_canonical()
    failures, warnings = check_surfaces(canon)
    warnings += check_awaiting()

    scanned = 0
    for path in scan_files(targets):
        rel = relpath(path)
        # 132.46: a rendered page in the deployed tree takes its source's
        # policy -- skip prefix and archive banner -- and, where the source
        # passes, is reported rather than asserted (see check_metrics_claims).
        src = deployed_source(path)
        if skipped(rel, path) or (src and skipped(relpath(src), src)):
            continue
        scanned += 1
        src_lines = []
        if src:
            src_lines = open(src, encoding="utf-8", errors="replace").read().splitlines()
        if src and ARCHIVE_BANNER.search("\n".join(src_lines[:ARCHIVE_HEAD])):
            continue
        divergent = bool(src) and not check_stale(src, relpath(src))
        for item in check_stale(path, rel):
            if divergent and not item[4] and \
                    demarkup(item[3]).strip()[:40] in demarkup(" ".join(src_lines)):
                item = item[:4] + ("132.46 render divergence: source %s passes"
                                   % relpath(src),)
            (warnings if item[4] else failures).append(item)

    stale_fail = report_stale_trees(strict)   # 132.63
    if strict:
        failures += warnings
        warnings = []
    for path in sorted(STALE_TREES) if stale_fail else ():
        failures.append((os.path.relpath(path, ROOT), 0,
                         "deployed tree is stale, so unscanned (--strict)", "", None))

    if "--list" in sys.argv:
        print("scanned %d files against %s" % (scanned, os.path.relpath(CANON_JSON, ROOT)))

    for rel in ABSENT_SIBLINGS:
        print("skip (not checked out): %s" % rel)

    for rel, lineno, why, detail, owner in warnings:
        where = "%s:%d" % (rel, lineno) if lineno else rel
        print("WARN  %s: %s" % (where, why))
        if detail:
            print("      %s" % detail)
        print("      (owned by story %s)" % owner)

    if failures:
        print("\nERROR: the canonical facts block has drifted, or a retired fact is "
              "published as current:\n")
        for rel, lineno, why, detail, owner in failures:
            where = "%s:%d" % (rel, lineno) if lineno else rel
            print("  %s: %s" % (where, why))
            if detail:
                print("      %s" % detail)
        print("\nFix: copy the block from docs/about/canonical.md / canonical.json word "
              "for word (story 132.1), and write the accurate facts from "
              "docs/spec/toke-spec-v0.4.md §A and §E (story 132.12). If a fact itself "
              "has changed, change canonical.json and canonical.md FIRST, then re-copy "
              "downstream.")
        return 1

    print("canonical facts OK: %d surface(s) checked, %d files scanned, "
          "%d pending-story warning(s) (%d of them registry fields awaiting an "
          "owner-executed publish, story 132.4), %d stale deployed tree(s) not scanned."
          % (len(SURFACES) - len(ABSENT_SIBLINGS), scanned, len(warnings),
             len(AWAITING_PUBLISH), len(STALE_TREES)))
    if ABSENT_SIBLINGS:
        print("  %d surface(s) skipped: their sibling repository is not checked "
              "out beside this one (127.88)." % len(ABSENT_SIBLINGS))
    return 0


if __name__ == "__main__":
    sys.exit(main())
