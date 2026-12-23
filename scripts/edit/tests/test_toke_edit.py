"""Tests for scripts/edit/toke_edit.py (story 131.57).

Pure-python except the `tkc` class at the end, which needs ./tkc (built by
`make`) and is what C2470 runs to prove the canonical dialect survives the
compiler's own canonicalisation on in-tree programs.
"""
import json
import os
import random
import subprocess
import sys

import pytest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, ".."))
import toke_edit as te  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
TKC = os.environ.get("TKC", os.path.join(ROOT, "tkc"))
VECTORS = os.path.join(HERE, "vectors.json")

OLD = 'm=main;\ni=io:std.io;\nf=main():i64{\n  let a=1;\n  io.println("a  b \\(a+1)");\n  <0\n};\n'
NEW = 'm=main;\ni=io:std.io;\nf=main():i64{\n  let a=2;\n  io.println("a  b \\(a+1)");\n  <a\n};\n'
OLD_MIN = 'm=main;i=io:std.io;f=main():i64{let a=1;io.println("a  b \\(a+1)");<0};\n'
NEW_MIN = 'm=main;i=io:std.io;f=main():i64{let a=2;io.println("a  b \\(a+1)");<a};\n'


# --- scanner ---------------------------------------------------------------

def test_scan_covers_text_and_keeps_literals_whole():
    s = 'f=g(){<"x (* not a comment *) \\(h(")"))" (* c (* nested *) *) ab12+=1};'
    toks = te.scan(s)
    assert "".join(s[a:b] for _, a, b in toks) == s
    kinds = [(k, s[a:b]) for k, a, b in toks]
    assert ("str", '"x (* not a comment *) \\(h(")"))"') in kinds
    assert ("comment", "(* c (* nested *) *)") in kinds
    assert ("word", "ab12") in kinds


def test_scan_cuts_operators_and_floats_as_the_lexer_does():
    assert te._sig("a<<1<=b>>=c==d!=e&&f||!g>=1.5")[0] == [
        "a", "<<", "1", "<=", "b", ">>", "=", "c", "==", "d", "!=", "e", "&&", "f", "||", "!", "g", ">=", "1.5"]
    assert te._sig("x.0.y a1.5 0x1f.5 2.")[0] == [
        "x", ".", "0", ".", "y", "a1", ".", "5", "0x1f", ".", "5", "2", "."]


def test_nl_lines_splits_only_on_newline():
    assert te.nl_lines("a\x0cb\nc") == ["a\x0cb\n", "c"]


# --- every dialect round-trips in its own layout ---------------------------

@pytest.mark.parametrize("dialect", te.DIALECTS)
@pytest.mark.parametrize("old,new", [
    (OLD, NEW), (OLD_MIN, NEW_MIN), ("a\nb", "a\nc"), ("x", "x\ny\n"), (OLD, OLD.replace("  let a=1;\n", "")),
])
def test_apply_and_anti_apply(dialect, old, new):
    if dialect == "v4a" and old.endswith("\n") != new.endswith("\n"):
        pytest.skip("the apply_patch envelope cannot say whether the file ends in a newline")
    p = te.Patch(dialect, old, new)
    assert p.apply(old) == new
    assert p.anti_apply(new) == old


def test_repeated_context_gets_unique_blocks():
    body = "".join(f"  if(c=={k}){{<1}};\n" for k in range(5)) * 2
    old = "f=g(c:i64):i64{\n" + body + "  <0\n};\n"
    new = old.replace("if(c==3){<1}", "if(c==3){<9}", 2)          # both copies
    for d in ("sr", "srw", "srl", "srwl", "v4a", "udiff3"):
        p = te.Patch(d, old, new)
        assert p.apply(old) == new, d
        assert p.anti_apply(new) == old, d


def test_v4a_anchor_disambiguates_first_match():
    blk = "".join(f"  v{k}=1;\n" for k in range(9))
    old = "f=x(){\n" + blk + "};\nf=y(){\n" + blk + "};\n"
    half = old.index("f=y")
    new = old[:half] + old[half:].replace("v6=1", "v6=5")
    p = te.Patch("v4a", old, new)
    assert "@@ f=y(){" in p.text
    assert p.apply(old) == new


# --- the canonical dialect survives canonicalisation -------------------------

def _toks(s):
    return te._sig(s)[0]


def test_srw_generated_on_readable_applies_to_min_and_back():
    """Across layouts the contract is the token sequence (what `tkc --min`
    prints), not the bytes: a block's replacement keeps its own layout."""
    p = te.Patch("srw", OLD, NEW)
    assert _toks(te.apply_blocks(OLD_MIN, p.blocks, "tokens")) == _toks(NEW_MIN)
    q = te.Patch("srw", OLD_MIN, NEW_MIN)
    assert _toks(te.apply_blocks(OLD, q.blocks, "tokens")) == _toks(NEW)


def test_exact_dialects_refuse_other_layout_rather_than_corrupt():
    p = te.Patch("udiff3", OLD, NEW)
    with pytest.raises(te.ApplyError):
        p.apply(OLD_MIN)
    with pytest.raises(te.ApplyError):
        te.apply_blocks(OLD_MIN, te.Patch("srl", OLD, NEW).blocks, "exact")


def test_span_patch_silently_corrupts_another_layout():
    """Why `span` (the lint fix shape) is not the edit format: offsets carry
    no content, so on a different layout it applies and is wrong."""
    new = OLD.replace("let a=1", "let a=2")
    p = te.Patch("span", OLD, new)
    out = p.apply(OLD_MIN)
    assert _toks(out) != _toks(OLD_MIN.replace("let a=1", "let a=2"))


def test_srw_whitespace_inside_strings_is_significant():
    with pytest.raises(te.ApplyError):
        te.apply_block_tokens('x("a  b")', '"a b"', '"c"')
    assert te.apply_block_tokens('x("a  b")', '"a  b"', '"c"') == 'x("c")'


def test_srw_ignores_comments_like_whitespace():
    # design.md: comments are not part of the language; --min drops them
    assert te.apply_block_tokens("a;(* k *)b;c;", "a;b;", "z;") == "z;c;"
    # a block written against commented source applies to --min source
    assert te.apply_block_tokens("x=1;y=2;", "(* set x *)\nx=1;", "(* set x *)\nx=3;") == "x=3;y=2;"
    # and in its own layout it is byte-exact, comment included
    src = "(* set x *)\nx=1;y=2;"
    assert te.apply_block_tokens(src, "(* set x *)\nx=1;", "(* set x *)\nx=3;") == "(* set x *)\nx=3;y=2;"


def test_srw_refuses_ambiguous_and_missing():
    with pytest.raises(te.ApplyError, match="more than once"):
        te.apply_block_tokens("x=1;x=1;", "x=1", "x=2")
    with pytest.raises(te.ApplyError, match="nowhere"):
        te.apply_block_tokens("x=1;", "y=1", "y=2")
    with pytest.raises(te.ApplyError, match="no tokens"):
        te.apply_block_tokens("x=1;", "  \n", "y")


def test_srw_matches_on_token_boundaries_only():
    # `x=1` is not the tail of `xx=1`
    assert te.apply_block_tokens("xx=1;x=1;", "x=1", "x=2") == "xx=1;x=2;"


def test_srw_keeps_tokens_apart_at_the_edges():
    # min layout `let x` needs its space; a replacement must not fuse tokens
    assert te.apply_block_tokens("let x=1;", "x", "y") == "let y=1;"
    assert te.apply_block_tokens("a=b;", "b", "=c") == "a= =c;"
    assert te.apply_block_tokens("let  x=1;", "  x", "  yy") == "let  yy=1;"
    assert te.apply_block_tokens("a b", "b", "") == "a "


# --- framing ----------------------------------------------------------------

@pytest.mark.parametrize("blocks", [
    [("a\n", "b\n")], [("x=1;", "")], [("", "y")], [("\n\n", "z\n")],
])
def test_block_framing_round_trips(blocks):
    for framing in ("block", "json"):
        assert te.parse_blocks(te.render_blocks("f.tk", blocks, framing), framing) == blocks


def test_block_framing_refuses_a_marker_line():
    blocks = [('s="\n=======\n"', "x")]
    with pytest.raises(ValueError):
        te.render_blocks("f.tk", blocks)
    assert te.parse_blocks(te.render_blocks("f.tk", blocks, "json"), "json") == blocks


@pytest.mark.parametrize("line", ["======= ", "=====", "<<<<<<< SEARCH\r", ">>>>>>>REPLACE"])
def test_render_moves_near_markers_to_json(line):
    """What parse_blocks refuses, the generator must not write."""
    old, new = f'x("\n{line}\n");y=1;', f'x("\n{line}\n");y=1;x("\n{line}\n");'
    p = te.Patch("srw", old, new)
    assert p.framing == "json"
    assert p.apply(old) == new and p.anti_apply(new) == old


def test_random_edits_reverse_or_refuse():
    """Undoing an edit that applied gives the old tokens back or is refused:
    never another program. And no splice makes or breaks a token."""
    rnd = random.Random(13157)
    atoms = ["a", "b", "1", "2", ".", "=", "<", ">", "!", "&", "|", "(", ")", ";", "/", "+"]
    done = refused = 0
    for _ in range(6000):
        src = "".join(rnd.choice(atoms) for _ in range(rnd.randint(4, 14)))
        text, blocks = src, []
        for _ in range(rnd.randint(1, 3)):
            t = _toks(text)
            if not t:
                break
            i = rnd.randrange(len(t))
            j = min(len(t), i + rnd.randint(1, 3))
            search = " ".join(t[i:j])
            repl = "".join(rnd.choice(atoms) for _ in range(rnd.randint(0, 3)))
            try:
                out = te.apply_block_tokens(text, search, repl)
            except te.ApplyError:
                continue
            assert _toks(out) == t[:i] + _toks(repl) + t[j:], (text, search, repl)
            text = out
            blocks.append((search, repl))
        if not blocks:
            continue
        try:
            back = te.apply_blocks(text, blocks, "tokens", reverse=True)
        except te.ApplyError:
            refused += 1
            continue
        done += 1
        assert _toks(back) == _toks(src), (src, blocks)
    assert done > 1000 and refused > 100


def test_udiff_no_newline_at_eof():
    p = te.Patch("udiff3", "a\nb", "a\nc")
    assert "\\ No newline at end of file" in p.text
    assert te.apply_udiff("a\nb", p.text) == "a\nc"


def test_span_json_uses_utf8_byte_offsets():
    old, new = 'x("é");y=1;', 'x("é");y=2;'
    p = te.Patch("span", old, new)
    e = json.loads(p.text)["edits"][0]
    assert old.encode()[e["start"]:e["end"]] == b"1"
    assert te.apply_spans(old, te.spans_from_json(old, p.text)) == new


# --- tkc --lint fix objects -> patches ----------------------------------------

def test_splice_lint_fixes_skips_overlaps_like_tkc():
    src = "abcdef"
    fixes = [("r", 1, 3, "X"), ("r", 2, 4, "Y"), ("r", 4, 5, "Z")]
    # right to left: (4,5) applied, (2,4) applied (ends at 4 <= 4), (1,3) overlaps
    assert te.splice_lint_fixes(src, fixes) == "abYZf"


def test_patch_from_lint_matches_splice_and_survives_min():
    src = OLD
    s = src.index("let a=1;")
    fixes = [("rule", s + 6, s + 7, "2")]
    p = te.patch_from_lint(src, fixes)
    spliced = te.splice_lint_fixes(src, fixes)
    assert p.apply(src) == spliced and p.anti_apply(spliced) == src
    assert te.apply_blocks(OLD_MIN, p.blocks, "tokens") == OLD_MIN.replace("let a=1", "let a=2")


# --- golden vectors (shared with toke-mcp's toke_edit tool) --------------------

def _vectors():
    with open(VECTORS, encoding="utf-8") as f:
        return json.load(f)["vectors"]


@pytest.mark.parametrize("v", _vectors(), ids=lambda v: v["name"])
def test_vectors(v):
    def run():
        return te.apply_blocks(v["text"], te.parse_blocks(v["patch"]), "tokens", v.get("reverse", False))
    if v.get("error"):
        with pytest.raises(te.ApplyError):
            run()
    else:
        assert run() == v["expect"]


# --- CLI ---------------------------------------------------------------------

def test_cli_diff_apply_reverse(tmp_path):
    o, n = tmp_path / "o.tk", tmp_path / "n.tk"
    o.write_text(OLD)
    n.write_text(NEW)
    cli = [sys.executable, os.path.join(HERE, "..", "toke_edit.py")]
    patch = subprocess.run(cli + ["diff", str(o), str(n)], capture_output=True, text=True, check=True).stdout
    pf = tmp_path / "p.txt"
    pf.write_text(patch)
    m = tmp_path / "m.tk"
    m.write_text(OLD_MIN)
    r = subprocess.run(cli + ["apply", str(m), str(pf)], capture_output=True, text=True, check=True)
    assert _toks(r.stdout) == _toks(NEW_MIN)
    m.write_text(NEW)
    r = subprocess.run(cli + ["apply", "--reverse", str(m), str(pf)], capture_output=True, text=True, check=True)
    assert r.stdout == OLD
    (tmp_path / "e.txt").write_text("no block here\n")
    r = subprocess.run(cli + ["apply", str(m), str(tmp_path / "e.txt")], capture_output=True, text=True)
    assert r.returncode == 1 and "no SEARCH/REPLACE block" in r.stderr and r.stdout == ""
    m.write_text("m=other;")
    r = subprocess.run(cli + ["apply", str(m), str(pf)], capture_output=True, text=True)
    assert r.returncode == 1 and "block 1" in r.stderr


# --- against tkc ---------------------------------------------------------------

needs_tkc = pytest.mark.skipif(not os.access(TKC, os.X_OK), reason="needs ./tkc (run make)")

FIXTURES = ["patterns/cond-bind-if/b.tk", "patterns/acc-sum/b.tk", "bench/programs/binary_search.tk"]


def _tkc(flag, text, tmp_path):
    f = tmp_path / "t.tk"
    f.write_text(text)
    r = subprocess.run([TKC, flag, str(f)], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    return r.stdout


@needs_tkc
@pytest.mark.parametrize("rel", FIXTURES)
def test_srw_survives_tkc_fmt_and_min(rel, tmp_path):
    src = open(os.path.join(ROOT, rel), encoding="utf-8").read()
    nt = src.replace("1", "7", 1) if "1" in src else src + "\n"
    layouts_old = {"raw": src, "min": _tkc("--min", src, tmp_path)}
    layouts_new = {"raw": nt, "min": _tkc("--min", nt, tmp_path)}
    assert layouts_old["min"] != layouts_new["min"]
    for a in layouts_old:
        p = te.Patch("srw", layouts_old[a], layouts_new[a])
        for b in layouts_old:
            out = te.apply_blocks(layouts_old[b], p.blocks, "tokens")
            assert _tkc("--min", out, tmp_path) == layouts_new["min"], (rel, a, b)


@needs_tkc
def test_lint_fix_objects_map_to_patches(tmp_path):
    """A program with a fixable lint finding: the canonical patch built from
    tkc's fix objects reproduces one `--lint --fix` round and applies to
    the --min layout too."""
    src = 'm=main;\nf=main():i64{\n  let a=1;\n  let b=a;\n  <b\n};\n'
    f = tmp_path / "l.tk"
    f.write_text(src)
    fixes = te.lint_fixes(str(f), TKC)
    assert fixes, "expected a fixable lint finding (single-use binding)"
    p = te.patch_from_lint(src, fixes)
    assert p.apply(src) == te.splice_lint_fixes(src, fixes)
    out = te.apply_blocks(_tkc("--min", src, tmp_path), p.blocks, "tokens")
    assert _tkc("--min", out, tmp_path) == _tkc("--min", te.splice_lint_fixes(src, fixes), tmp_path)
