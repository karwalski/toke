#!/usr/bin/env python3
"""
toke_edit.py -- the toke edit format and the dialects it was chosen from
(story 131.57).

The normative description is docs/spec/edit-format-v0.4.md. This module is
the reference implementation: a generator (old text + new text -> patch) and
an applier (old text + patch -> new text) for every candidate dialect the
131.57 benchmark (bench/edit/run_edit_bench.py) measures, plus the mapping
from a `tkc --lint` fix object ({span, replacement}) to a patch.

Dialects (every one is generated deterministically; nothing here is sampled):

  whole    the whole new file
  udiff3   unified diff, 3 lines of context (the `git diff` default)
  udiff0   unified diff, no context (line numbers only)
  v4a      the `apply_patch` envelope: context lines, no line numbers;
           hunks found by first match after the previous hunk, with the
           reference applier's exact -> rstrip -> strip fallbacks
  span     byte-span replacements {start, end, replacement} -- the shape of
           a `tkc --lint` fix object
  srl      search/replace blocks whose text is whole lines (aider's
           SEARCH/REPLACE); the search text must occur exactly once
  sr       search/replace blocks cut at toke token boundaries with the
           least context that makes the search text unique; exact match
  srw      the same blocks as `sr`, matched over toke tokens: whitespace and
           comments between tokens are ignored, so a block written against one layout
           (as written, `tkc --fmt`, `tkc --min`) applies to any other.
           THIS IS THE CANONICAL TOKE EDIT FORMAT (see the spec for why).
  srwl     `srl`'s whole-line blocks, matched over toke tokens like `srw`

Search/replace patches have two framings with the same content, measured
for size only: `block` (SEARCH / ======= / REPLACE markers) and `json`
(one {"old","new"} object per edit).

CLI:
  toke_edit.py diff  OLD NEW [--dialect srw] [--path f.tk]   print a patch
  toke_edit.py apply FILE PATCH [--dialect srw] [--reverse]  print the result
  toke_edit.py from-lint FILE [--tkc PATH]                   lint fixes as a patch

Exit codes: 0 ok, 1 the patch does not apply (message on stderr), 2 usage.
Pure standard library; `tkc` is only needed by from-lint.
"""
import argparse
import difflib
import json
import os
import subprocess
import sys

DIALECTS = ("whole", "udiff3", "udiff0", "v4a", "span", "srl", "sr", "srw", "srwl")
CANONICAL = "srw"

S_MARK, D_MARK, R_MARK = "<<<<<<< SEARCH", "=======", ">>>>>>> REPLACE"


class ApplyError(Exception):
    """A patch that does not apply. The message names the hunk and why."""


# ---------------------------------------------------------------------------
# Scanner: toke source -> tokens with offsets.
#
# Not the compiler's lexer and not a validator: it only has to find token
# *boundaries* the way tkc does, so that whitespace can be told from text.
# Kinds: ws, comment ((* ... *), nesting), str (a whole "..." literal,
# interpolations \( ... ) included, nesting), word (a run of letters, digits
# and `_`, plus the fraction of a decimal literal: `1.5` is one token), punct
# (a two-character operator of the lexer, taken greedily from the left as the
# lexer does, else any other single character). An unterminated string or
# comment runs to the end of the text.
# ---------------------------------------------------------------------------

# Two-character tokens of the lexer (src/lexer.c), `(*` and `*)` apart: the
# first opens a comment, the second is never one token outside a comment.
_OPS = {"==", "//", "<=", "<<", ">=", ">>", "!=", "||", "&&"}
_DIGITS = frozenset("0123456789")


def _is_word(c):
    return c.isalnum() or c == "_"


def _skip_word(s, i):
    """s[i] is a word character; return the index just past the token. A run
    of decimal digits followed by `.` and a digit is a float literal, one
    token, as in lex_number (src/lexer.c)."""
    j, n = i, len(s)
    while j < n and _is_word(s[j]):
        j += 1
    if j + 1 < n and s[j] == "." and s[j + 1] in _DIGITS and all(c in _DIGITS for c in s[i:j]):
        j += 1
        while j < n and _is_word(s[j]):
            j += 1
    return j


def _skip_comment(s, i):
    depth, n = 0, len(s)
    while i < n:
        if s.startswith("(*", i):
            depth += 1
            i += 2
        elif s.startswith("*)", i):
            depth -= 1
            i += 2
            if depth == 0:
                return i
        else:
            i += 1
    return n


def _skip_string(s, i):
    """s[i] == '"'; return the index just past the closing quote."""
    n = len(s)
    i += 1
    while i < n:
        c = s[i]
        if c == "\\" and i + 1 < n:
            if s[i + 1] == "(":
                i = _skip_interp(s, i + 2)
                continue
            i += 2
            continue
        if c == '"':
            return i + 1
        i += 1
    return n


def _skip_interp(s, i):
    """Inside \\( ... ): code up to the matching ')'."""
    depth, n = 1, len(s)
    while i < n:
        c = s[i]
        if c == '"':
            i = _skip_string(s, i)
            continue
        if s.startswith("(*", i):
            i = _skip_comment(s, i)
            continue
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return n


def scan(s):
    """List of (kind, start, end) covering s exactly, in order."""
    out, i, n = [], 0, len(s)
    while i < n:
        c = s[i]
        if c.isspace():
            j = i
            while j < n and s[j].isspace():
                j += 1
            out.append(("ws", i, j))
        elif s.startswith("(*", i):
            j = _skip_comment(s, i)
            out.append(("comment", i, j))
        elif c == '"':
            j = _skip_string(s, i)
            out.append(("str", i, j))
        elif _is_word(c):
            j = _skip_word(s, i)
            out.append(("word", i, j))
        else:
            j = i + 2 if s[i:i + 2] in _OPS else i + 1
            out.append(("punct", i, j))
        i = j
    return out


def nl_lines(s):
    """Lines with their '\\n' (only '\\n' ends a line, unlike str.splitlines)."""
    out, i = [], 0
    while i < len(s):
        j = s.find("\n", i)
        j = len(s) if j < 0 else j + 1
        out.append(s[i:j])
        i = j
    return out


def units(s, granularity):
    """Split s into diff units: 'token' (scanner tokens, whitespace kept as
    its own unit) or 'line' (lines with their newline)."""
    if granularity == "line":
        return nl_lines(s)
    return [s[a:b] for _, a, b in scan(s)]


# ---------------------------------------------------------------------------
# Token-space matching (srw)
# ---------------------------------------------------------------------------

def _sig(s):
    """Significant tokens of s: (texts, starts, ends). Whitespace and
    comments are dropped: design.md -- whitespace has no structural role and
    comments are not part of the language (`tkc --min` drops both)."""
    toks = [(a, b) for k, a, b in scan(s) if k not in ("ws", "comment")]
    return [s[a:b] for a, b in toks], [a for a, _ in toks], [b for _, b in toks]


def _find_all_seq(hay, needle, limit=2):
    """Start indices (at most `limit`) of needle -- a list of token texts --
    as a contiguous run in hay. The lists are joined with NUL separators and
    searched as strings; a NUL inside a token (tkc accepts a raw one in a
    string literal, W1021) is escaped so that it is not a separator."""
    if not needle:
        return []

    def key(t):
        return t.replace("\1", "\1a").replace("\0", "\1b")
    H = "\0" + "\0".join(map(key, hay)) + "\0"
    N = "\0" + "\0".join(map(key, needle)) + "\0"
    out, i = [], H.find(N)
    while i >= 0 and len(out) < limit:
        out.append(H.count("\0", 0, i))
        i = H.find(N, i + 1)
    return out


# Pairs that a splice must not put side by side: the result would lex
# differently.
_PAIRS = _OPS | {"(*", "*)"}


def _number_edge(s, at_end):
    """The run of word characters and `.` at one end of s."""
    i = len(s) if at_end else 0
    if at_end:
        while i > 0 and (s[i - 1] == "." or _is_word(s[i - 1])):
            i -= 1
        return s[i:]
    while i < len(s) and (s[i] == "." or _is_word(s[i])):
        i += 1
    return s[:i]


def _glue(left, right):
    """True when a token would run across the join of left and right: two word
    characters, the halves of a two-character token, or the parts of a float
    literal (`1` + `.5`, `1.` + `5`)."""
    a, b = left[-1], right[0]
    if a.isspace() or b.isspace():
        return False
    if (_is_word(a) and _is_word(b)) or (a + b) in _PAIRS:
        return True
    if "." not in (a, b):
        return False
    x, y = _number_edge(left, True), _number_edge(right, False)
    return _sig(x + y)[0] != _sig(x)[0] + _sig(y)[0]


def apply_block_tokens(text, search, replace):
    """Replace the one token-space occurrence of `search` in `text`.

    Matching is over significant tokens (whitespace and comments are not
    tokens). The matched region runs from the first matched token's start to
    the last one's end, so the target keeps its own layout around the match.
    The block's edges -- whatever `search` holds before its first token and
    after its last (whitespace, comments) -- describe the layout the block
    was written against: where the target has exactly that text there, it
    joins the match and the replacement is used as written, so in its own
    layout a block is byte-exact; elsewhere the replacement's copy of that
    edge (or, failing that, its edge whitespace) is dropped."""
    st, ss, se = _sig(search)
    if not st:
        raise ApplyError("search text has no tokens")
    ht, hs, he = _sig(text)
    hits = _find_all_seq(ht, st)
    if len(hits) != 1:
        many = "more than once" if hits else "nowhere"
        raise ApplyError(f"search text matches {many} in token space (need exactly once)")
    i = hits[0]
    a, b = hs[i], he[i + len(st) - 1]
    lead, trail = search[:ss[0]], search[se[-1]:]
    rep = replace
    if lead:
        if text[max(0, a - len(lead)):a] == lead:
            a -= len(lead)
        elif rep.startswith(lead):
            rep = rep[len(lead):]
        else:
            rep = rep.lstrip()
    if trail:
        if text[b:b + len(trail)] == trail:
            b += len(trail)
        elif rep.endswith(trail):
            rep = rep[:len(rep) - len(trail)]
        else:
            rep = rep.rstrip()
    # The replacement's tokens are its own tokens: where the target has no
    # whitespace at an edge and the splice would fuse two tokens into one
    # (`let`+`x`, `=`+`=`, `(`+`*`), one space keeps them apart.
    pre, post = text[:a], text[b:]
    if rep:
        if pre and _glue(pre, rep):
            rep = " " + rep
        if post and _glue(pre + rep, post):
            rep = rep + " "
    elif pre and post and _glue(pre, post):
        rep = " "
    return pre + rep + post


def apply_block_exact(text, search, replace):
    i = text.find(search) if search else -1
    if i < 0 or text.find(search, i + 1) >= 0:
        many = "more than once" if i >= 0 else "nowhere"
        raise ApplyError(f"search text occurs {many} (need exactly once)")
    return text[:i] + replace + text[i + len(search):]


# ---------------------------------------------------------------------------
# Search/replace generation (sr, srw, srl)
# ---------------------------------------------------------------------------

def _regions(ou, nu):
    """Changed regions as (o_lo, o_hi, n_lo, n_hi) unit indices."""
    sm = difflib.SequenceMatcher(None, ou, nu, autojunk=False)
    return [(i1, i2, j1, j2) for tag, i1, i2, j1, j2 in sm.get_opcodes() if tag != "equal"]


def _block_ok(t, search, replace, tokens):
    """`search` -> `replace` applies to t: exact match once and, for a
    token-matched dialect, a significant token-space match once that gives
    the same text (so an srw block is always an sr block too)."""
    try:
        ex = apply_block_exact(t, search, replace)
        if tokens and apply_block_tokens(t, search, replace) != ex:
            return False
    except ApplyError:
        return False
    return True


def gen_blocks(old, new, granularity="token", match="exact"):
    """Search/replace blocks turning old into new, applied in order.

    Changed regions are taken left to right. Each region's block is the
    region plus the least context -- whole units, grown one significant unit
    at a time on each side -- such that its search text applies (exactly
    once) to the text it meets going forwards, new[:start] + old[start:],
    and its replace text applies to the text the reverse patch meets. A
    patch is reversed last block first, so that is new[:end] + old[end:],
    the later blocks undone. So every patch applies and anti-applies in
    the layout it was generated in. A block whose context would reach into
    the previous block or the next region is merged with it. Pure
    insertions get context like any other region. `match` is the applier
    uniqueness is judged by: 'exact' (sr, srl) or 'tokens' (srw, srwl)."""
    if old == new:
        return []
    tokens = match == "tokens"
    ou, nu = units(old, granularity), units(new, granularity)
    op, np_ = [0], [0]
    for u in ou:
        op.append(op[-1] + len(u))
    for u in nu:
        np_.append(np_[-1] + len(u))
    regs = [list(r) for r in _regions(ou, nu)]
    done = []                                   # (o_lo, o_hi, n_lo, n_hi) unit indices
    i = 0
    while i < len(regs):
        o1, o2, n1, n2 = regs[i]
        lo_o, hi_o, lo_n, hi_n = o1, o2, n1, n2
        while True:
            left = done[-1][1] if done else 0
            if lo_o < left:                     # reaches the previous block: merge
                p = done.pop()
                lo_o, lo_n = p[0], p[2]
                continue
            if i + 1 < len(regs) and hi_o > regs[i + 1][0]:
                i += 1                          # reaches the next region: merge
                hi_o, hi_n = regs[i][1], regs[i][3]
                continue
            so, sn = old[op[lo_o]:op[hi_o]], new[np_[lo_n]:np_[hi_n]]
            fwd = new[:np_[lo_n]] + old[op[lo_o]:]
            rev = new[:np_[hi_n]] + old[op[hi_o]:]
            if _block_ok(fwd, so, sn, tokens) and _block_ok(rev, sn, so, tokens):
                done.append((lo_o, hi_o, lo_n, hi_n))
                break
            if lo_o <= left and hi_o >= len(ou):
                if done:                        # no room: merge the previous block
                    p = done.pop()
                    lo_o, lo_n = p[0], p[2]
                    continue
                done.append((0, len(ou), 0, len(nu)))   # the whole text, always valid
                break
            # grow one significant unit (plus the blanks passed) on each side
            if lo_o > left:
                k = lo_o - 1
                while k > left and not _significant(ou[k]):
                    k -= 1
                lo_n -= lo_o - k
                lo_o = k
            if hi_o < len(ou):
                k = hi_o
                while k < len(ou) - 1 and not _significant(ou[k]):
                    k += 1
                hi_n += k + 1 - hi_o
                hi_o = k + 1
        i += 1
    return [(old[op[a]:op[b]], new[np_[c]:np_[d]]) for a, b, c, d in done]


def _significant(u):
    """A unit that can help make a search text unique: one holding a token."""
    return bool(u.strip()) and bool(_sig(u)[0])


def _near_marker(line):
    """True for a line that reads as a block marker, exact or not: `=` signs
    only (four or more), or three or more `<` or `>` at the start, blanks at
    either end aside. No toke statement line has either form."""
    t = line.strip()
    return t.startswith(("<<<", ">>>")) or (len(t) >= 4 and not t.strip("="))


def render_blocks(path, blocks, framing="block"):
    if framing == "json":
        return "".join(json.dumps({"path": path, "old": s, "new": r}, ensure_ascii=False) + "\n"
                       for s, r in blocks)
    for s, r in blocks:
        for t in (s, r):
            if any(_near_marker(ln) for ln in t.split("\n")):
                raise ValueError("a line of the text reads as a block marker; use the json framing")
    out = [path + "\n"]
    for s, r in blocks:
        out.append(f"{S_MARK}\n{s}\n{D_MARK}\n{r}\n{R_MARK}\n")
    return "".join(out)


def parse_blocks(text, framing="block"):
    if framing == "json":
        out = []
        for line in text.splitlines():
            if line.strip():
                o = json.loads(line)
                out.append((o["old"], o["new"]))
        return out
    # A line is a marker only when it is exactly the marker; a line that
    # merely reads as one (a trailing blank, a CR, a wrong count) or a marker
    # out of place is refused. Skipping it would drop a block or put marker
    # lines into the program and still report success.
    blocks, part, search = [], None, []         # part: None, "search" or "replace"
    want = {None: S_MARK, "search": D_MARK, "replace": R_MARK}
    cur = []
    for no, line in enumerate(text.split("\n"), 1):
        if line == want[part]:
            if part == "search":
                search = cur
            elif part == "replace":
                blocks.append(("\n".join(search), "\n".join(cur)))
            part = {None: "search", "search": "replace", "replace": None}[part]
            cur = []
        elif _near_marker(line):
            raise ApplyError(f"block {len(blocks) + 1}: patch line {no} is {json.dumps(line[:80])} where only "
                             f"{want[part]!r} can be a marker (exact text, no blanks, LF line ends); "
                             "if it is program text, use the json framing")
        elif part:
            cur.append(line)
    if part:
        raise ApplyError(f"block {len(blocks) + 1}: the patch ends without its {want[part]!r} line")
    return blocks


def apply_blocks(text, blocks, match="exact", reverse=False):
    """Apply blocks first to last; reverse undoes them, so it swaps search and
    replace and goes last to first (each block was written against the text
    its predecessors left). Blocks are named by their place in the patch."""
    fn = apply_block_tokens if match == "tokens" else apply_block_exact
    order = list(enumerate(blocks, 1))
    for n, (s, r) in reversed(order) if reverse else order:
        if reverse:
            s, r = r, s
        try:
            text = fn(text, s, r)
        except ApplyError as e:
            raise ApplyError(f"block {n}: {e}") from None
    return text


# ---------------------------------------------------------------------------
# Unified diff (udiff3 / udiff0)
# ---------------------------------------------------------------------------

def _udiff_line(prefix, line):
    if line.endswith("\n"):
        return prefix + line
    return prefix + line + "\n\\ No newline at end of file\n"


def gen_udiff(old, new, path="f.tk", context=3):
    a, b = nl_lines(old), nl_lines(new)
    out = [f"--- a/{path}\n", f"+++ b/{path}\n"]
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    for group in sm.get_grouped_opcodes(context):
        i1, i2, j1, j2 = group[0][1], group[-1][2], group[0][3], group[-1][4]
        ostart = i1 + 1 if i2 > i1 else i1
        nstart = j1 + 1 if j2 > j1 else j1
        out.append(f"@@ -{ostart},{i2 - i1} +{nstart},{j2 - j1} @@\n")
        for tag, x1, x2, y1, y2 in group:
            if tag == "equal":
                out += [_udiff_line(" ", ln) for ln in a[x1:x2]]
                continue
            out += [_udiff_line("-", ln) for ln in a[x1:x2]]
            out += [_udiff_line("+", ln) for ln in b[y1:y2]]
    return "".join(out) if len(out) > 2 else ""


def parse_udiff(patch):
    """Hunks as (old_start, old_lines, new_lines, new_start); lines keep their newline."""
    hunks, cur, last = [], None, ()
    for ln in nl_lines(patch):
        if cur is None and (ln.startswith("--- ") or ln.startswith("+++ ")):
            continue
        if ln.startswith("@@ "):
            ospec, nspec = ln.split()[1], ln.split()[2]   # -s,n +s,n
            cur = (int(ospec[1:].split(",")[0]), [], [], int(nspec[1:].split(",")[0]))
            hunks.append(cur)
            last = ()
            continue
        if cur is None:
            continue
        if ln.startswith("\\"):                        # \ No newline at end of file
            for lst in last:
                lst[-1] = lst[-1][:-1] if lst[-1].endswith("\n") else lst[-1]
            continue
        tag, body = ln[:1], ln[1:]
        last = {" ": (cur[1], cur[2]), "-": (cur[1],), "+": (cur[2],)}.get(tag)
        if last is None:
            raise ApplyError(f"bad diff line {ln!r}")
        for lst in last:
            lst.append(body)
    return hunks


def apply_udiff(text, patch, reverse=False):
    lines = nl_lines(text)
    hunks = parse_udiff(patch)
    offset = 0
    for n, (start, olds, news, nstart) in enumerate(hunks, 1):
        if reverse:
            olds, news, start = news, olds, nstart
        # where the hunk says it is (0-context insertions: after line `start`)
        want = (start - 1 if olds else start) + offset
        at = None
        if 0 <= want <= len(lines) and lines[want:want + len(olds)] == olds:
            at = want
        elif olds:
            # like patch(1) without fuzz: nearest exact occurrence of the old lines
            hits = [i for i in range(len(lines) - len(olds) + 1) if lines[i:i + len(olds)] == olds]
            if hits:
                at = min(hits, key=lambda i: abs(i - want))
        elif 0 <= want <= len(lines):
            at = want
        if at is None:
            raise ApplyError(f"hunk {n} (@@ -{start}) does not match")
        lines[at:at + len(olds)] = news
        offset += len(news) - len(olds)
    return "".join(lines)


# ---------------------------------------------------------------------------
# apply_patch envelope (v4a)
# ---------------------------------------------------------------------------

def _v4a_find(lines, olds, cursor):
    """The reference applier's search: first match at or after `cursor`,
    exact, then ignoring trailing, then all surrounding whitespace."""
    for norm in (lambda x: x, lambda x: x.rstrip(), lambda x: x.strip()):
        want = [norm(x) for x in olds]
        for i in range(cursor, len(lines) - len(olds) + 1):
            if [norm(x) for x in lines[i:i + len(olds)]] == want:
                return i
    return None


def _v4a_anchor(lines, cursor, anchor):
    for norm in (lambda x: x, lambda x: x.strip()):
        for i in range(cursor, len(lines)):
            if norm(lines[i]) == norm(anchor):
                return i + 1
    return None


def gen_v4a(old, new, path="f.tk", context=3):
    """Chunks of 3 context lines. When the first match after the previous
    chunk is not the intended place, the chunk gets an `@@ <line>` anchor:
    the nearest earlier unchanged line that moves the search past every
    wrong match (as the format's own writers do with a def/class line)."""
    a, b = nl_lines(old), nl_lines(new)
    if a == b:
        return ""
    out = ["*** Begin Patch\n", f"*** Update File: {path}\n"]
    cur = old.split("\n")
    cursor, delta = 0, 0
    sm = difflib.SequenceMatcher(None, a, b, autojunk=False)
    for group in sm.get_grouped_opcodes(context):
        body, olds, news = [], [], []
        for tag, x1, x2, y1, y2 in group:
            if tag == "equal":
                for ln in a[x1:x2]:
                    body.append(" " + ln.rstrip("\n") + "\n")
                    olds.append(ln.rstrip("\n"))
                    news.append(ln.rstrip("\n"))
                continue
            for ln in a[x1:x2]:
                body.append("-" + ln.rstrip("\n") + "\n")
                olds.append(ln.rstrip("\n"))
            for ln in b[y1:y2]:
                body.append("+" + ln.rstrip("\n") + "\n")
                news.append(ln.rstrip("\n"))
        want = group[0][1] + delta
        head = "@@\n"
        at = _v4a_find(cur, olds, cursor)
        if at != want:
            for k in range(want - 1, cursor - 1, -1):
                anc = cur[k]
                if not anc.strip():
                    continue
                c2 = _v4a_anchor(cur, cursor, anc)
                if c2 is not None and _v4a_find(cur, olds, c2) == want:
                    head = "@@ " + anc.strip() + "\n"
                    break
        out.append(head)
        out += body
        cur[want:want + len(olds)] = news
        cursor = want + len(news)
        delta += len(news) - len(olds)
    out.append("*** End Patch\n")
    return "".join(out)


def parse_v4a(patch):
    """Chunks as (anchor or None, old_lines, new_lines)."""
    chunks, cur = [], None
    for ln in patch.split("\n"):
        if ln == "" or ln.startswith("*** "):
            continue
        if ln.startswith("@@"):
            anchor = ln[2:].strip() or None
            cur = (anchor, [], [])
            chunks.append(cur)
            continue
        if cur is None:
            continue
        tag, body = ln[:1], ln[1:]
        if tag == " ":
            cur[1].append(body)
            cur[2].append(body)
        elif tag == "-":
            cur[1].append(body)
        elif tag == "+":
            cur[2].append(body)
        else:
            raise ApplyError(f"bad patch line {ln!r}")
    return chunks


def apply_v4a(text, patch, reverse=False):
    lines = text.split("\n")
    cursor = 0
    for n, (anchor, olds, news) in enumerate(parse_v4a(patch), 1):
        if reverse:
            olds, news = news, olds
        if anchor is not None:
            c2 = _v4a_anchor(lines, cursor, anchor)
            if c2 is None:
                raise ApplyError(f"chunk {n} anchor {anchor!r} not found")
            cursor = c2
        at = _v4a_find(lines, olds, cursor)
        if at is None:
            raise ApplyError(f"chunk {n} context not found")
        lines[at:at + len(olds)] = news
        cursor = at + len(news)
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Byte spans (span) -- the tkc --lint fix shape
# ---------------------------------------------------------------------------

def gen_spans(old, new):
    """Token-granular changed regions as forward and reverse span lists
    (character offsets; the JSON rendering converts to UTF-8 bytes)."""
    ou, nu = units(old, "token"), units(new, "token")
    opos, npos = [0], [0]
    for u in ou:
        opos.append(opos[-1] + len(u))
    for u in nu:
        npos.append(npos[-1] + len(u))
    fwd, rev = [], []
    for o1, o2, n1, n2 in _regions(ou, nu):
        fwd.append((opos[o1], opos[o2], new[npos[n1]:npos[n2]]))
        rev.append((npos[n1], npos[n2], old[opos[o1]:opos[o2]]))
    return fwd, rev


def _b2c(s, b):
    return len(s.encode("utf-8")[:b].decode("utf-8", errors="ignore"))


def _c2b(s, c):
    return len(s[:c].encode("utf-8"))


def render_spans(path, text, spans):
    return json.dumps({"path": path, "edits": [
        {"start": _c2b(text, a), "end": _c2b(text, b), "replacement": r} for a, b, r in spans]},
        ensure_ascii=False) + "\n"


def apply_spans(text, spans):
    """spans in character offsets of `text`; applied right to left. No content
    check -- that is the dialect: a span is only as good as the offsets."""
    for a, b, r in sorted(spans, key=lambda x: (x[0], x[1]), reverse=True):
        if not (0 <= a <= b <= len(text)):
            raise ApplyError(f"span {a}..{b} outside the text ({len(text)} chars)")
        text = text[:a] + r + text[b:]
    return text


def spans_from_json(text, patch_json):
    o = json.loads(patch_json)
    return [(_b2c(text, e["start"]), _b2c(text, e["end"]), e["replacement"]) for e in o["edits"]]


# ---------------------------------------------------------------------------
# One interface over every dialect
# ---------------------------------------------------------------------------

class Patch:
    """A generated patch in one dialect: `text` is what a model would emit;
    apply()/anti_apply() run the dialect's own applier."""

    def __init__(self, dialect, old, new, path="f.tk"):
        if dialect not in DIALECTS:
            raise ValueError(f"unknown dialect {dialect}")
        self.dialect, self.path = dialect, path
        self.old, self.new = old, new
        if dialect == "whole":
            self.text = f"{path}\n{new}"
        elif dialect in ("udiff3", "udiff0"):
            self.text = gen_udiff(old, new, path, 3 if dialect == "udiff3" else 0)
        elif dialect == "v4a":
            self.text = gen_v4a(old, new, path)
        elif dialect == "span":
            self.fwd, self.rev = gen_spans(old, new)
            self.text = render_spans(path, old, self.fwd)
        else:
            gran = "line" if dialect in ("srl", "srwl") else "token"
            match = "tokens" if dialect in ("srw", "srwl") else "exact"
            self.blocks = gen_blocks(old, new, gran, match)
            self.json_text = render_blocks(path, self.blocks, "json")
            try:
                self.text = render_blocks(path, self.blocks)
                self.framing = "block"
            except ValueError:
                self.text, self.framing = self.json_text, "json"

    def apply(self, text):
        return self._run(text, reverse=False)

    def anti_apply(self, text):
        return self._run(text, reverse=True)

    def _run(self, text, reverse):
        d = self.dialect
        if d == "whole":
            return self.old if reverse else self.new
        if d in ("udiff3", "udiff0"):
            return apply_udiff(text, self.text, reverse)
        if d == "v4a":
            return apply_v4a(text, self.text, reverse)
        if d == "span":
            return apply_spans(text, self.rev if reverse else self.fwd)
        match = "tokens" if d in ("srw", "srwl") else "exact"
        return apply_blocks(text, parse_blocks(self.text, self.framing), match, reverse)


# ---------------------------------------------------------------------------
# tkc --lint fix objects -> canonical patch (131.57 "map --fix spans")
# ---------------------------------------------------------------------------

def lint_fixes(path, tkc):
    """Fix objects from `tkc --lint` (JSON lines on stdout): list of
    (rule, start_byte, end_byte, replacement)."""
    r = subprocess.run([tkc, "--lint", path], capture_output=True, text=True)
    out = []
    for line in r.stdout.splitlines():
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            d = json.loads(line)
        except json.JSONDecodeError:
            continue
        fx = d.get("fix")
        if isinstance(fx, dict) and "span" in fx:
            out.append((d.get("rule"), fx["span"]["start"], fx["span"]["end"], fx.get("replacement", "")))
    return out


def splice_lint_fixes(src, fixes):
    """What one `tkc --lint --fix` round does with these fixes: right to left
    by start, skipping a fix that overlaps one already applied
    (src/main.c lint_apply_fixes)."""
    b = src.encode("utf-8")
    order = sorted(fixes, key=lambda f: (f[1], f[2]), reverse=True)
    min_start = None
    for _, s, e, rep in order:
        if s < 0 or e > len(b) or s > e:
            continue
        if min_start is not None and e > min_start:
            continue
        b = b[:s] + rep.encode("utf-8") + b[e:]
        min_start = s
    return b.decode("utf-8")


def patch_from_lint(src, fixes, path="f.tk", dialect=CANONICAL):
    """The canonical patch for one lint round: the spans spliced as tkc
    would, then the edit re-expressed as search/replace blocks with unique
    context. A span is only valid against the exact bytes it was computed
    on; the block is valid against any layout of the same tokens."""
    return Patch(dialect, src, splice_lint_fixes(src, fixes), path)


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------

def _read(p):
    with open(p, encoding="utf-8") as f:
        return f.read()


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("diff")
    d.add_argument("old")
    d.add_argument("new")
    d.add_argument("--dialect", default=CANONICAL, choices=DIALECTS)
    d.add_argument("--path", default=None)
    a = sub.add_parser("apply")
    a.add_argument("file")
    a.add_argument("patch")
    a.add_argument("--dialect", default=CANONICAL, choices=("srw", "sr", "srl", "udiff3", "udiff0", "v4a"))
    a.add_argument("--reverse", action="store_true")
    fl = sub.add_parser("from-lint")
    fl.add_argument("file")
    fl.add_argument("--tkc", default=os.environ.get("TKC", "tkc"))
    args = ap.parse_args(argv)
    try:
        if args.cmd == "diff":
            p = Patch(args.dialect, _read(args.old), _read(args.new), args.path or os.path.basename(args.new))
            sys.stdout.write(p.text)
            return 0
        if args.cmd == "apply":
            text, patch = _read(args.file), _read(args.patch)
            if args.dialect in ("srw", "sr", "srl"):
                blocks = parse_blocks(patch)
                if not blocks:
                    raise ApplyError("the patch holds no SEARCH/REPLACE block")
                out = apply_blocks(text, blocks, "tokens" if args.dialect == "srw" else "exact",
                                   args.reverse)
            elif args.dialect == "v4a":
                out = apply_v4a(text, patch, args.reverse)
            else:
                out = apply_udiff(text, patch, args.reverse)
            sys.stdout.write(out)
            return 0
        src = _read(args.file)
        fixes = lint_fixes(args.file, args.tkc)
        p = patch_from_lint(src, fixes, os.path.basename(args.file))
        sys.stdout.write(p.text)
        return 0
    except ApplyError as e:
        print(f"toke_edit: {e}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
