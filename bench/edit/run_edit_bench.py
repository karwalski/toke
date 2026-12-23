#!/usr/bin/env python3
"""
run_edit_bench.py -- the 131.57 edit-format benchmark (deterministic part).

Question: which diff/patch dialect should be toke's canonical edit format?
Every number here is computed, not sampled: the edits come from the toke
repository's own programs, the patches from scripts/edit/toke_edit.py's
generators, and the verdicts from its appliers and from `tkc --min`. No model
is run (the model-side benchmark -- can a model *write* each dialect -- needs
an inference budget and is an owner question, see docs/spec/edit-format-v0.4.md).

Edit pairs (old -> new), all from git-tracked files of this repository:
  pattern  each non-canonical form of a patterns/ catalogue entry rewritten
           to its canonical form (real refactors, whole-program fixtures)
  lint     a file before and after `tkc --lint --fix` (to the fixpoint)
  migrate  test/migrate/*.legacy.tk before and after `tkc --migrate`
           (layout "raw" only: legacy source has no --fmt/--min)
  lit/ins/del/ren  deterministic mutations of every tracked .tk program that
           `tkc --fmt` parses (test/fuzz excluded: adversarial inputs):
           bump one integer literal; insert `let zq=0;` after one `{`;
           delete one `let` statement; rename one let-bound name everywhere.
           The position is chosen by sha256 of the path, so a re-run picks
           the same edit. A mutated program must still parse (`tkc --fmt`).

Layouts: raw (as written), fmt (`tkc --fmt`), min (`tkc --min`).

For each pair, layout A and dialect D, the patch p = D(A(old) -> A(new)):
  apply       p applied to A(old) gives A(new) byte for byte
  anti-apply  p reversed and applied to A(new) gives A(old)
  survive     for each other layout B: p applied to B(old) gives a text whose
              `tkc --min` equals min(new). Outcomes: ok, refused (the applier
              reports a failure), wrong (it applies and the program is not the
              intended one -- the dangerous case).
  size        bytes, cl100k_base and o200k_base tokens of the patch text (the
              published tiktoken encodings, local cache only; informational).

Usage: python3 bench/edit/run_edit_bench.py [--tkc ./tkc] [--out FILE] [--jobs 6]
       [--limit N]   (first N source files only: a quick run)
Writes a JSON result (default: stdout summary only, --out to keep the file).
"""
import argparse
import concurrent.futures as cf
import datetime
import difflib
import hashlib
import json
import os
import statistics
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "scripts", "edit"))
import toke_edit as te  # noqa: E402

LAYOUTS = ("raw", "fmt", "min")
SR_FAMILY = ("srl", "sr", "srw", "srwl")
EXCLUDE_PREFIXES = ("test/fuzz/",)


# ---------------------------------------------------------------------------
# tkc
# ---------------------------------------------------------------------------

class Tkc:
    def __init__(self, path, tmp):
        self.path, self.tmp, self._n = path, tmp, 0
        self.min_not_idempotent = 0

    def _file(self, text, suffix=".tk"):
        self._n += 1
        p = os.path.join(self.tmp, f"t{os.getpid()}_{self._n}{suffix}")
        with open(p, "w", encoding="utf-8") as f:
            f.write(text)
        return p

    def run(self, flag, text):
        """(rc, stdout) of `tkc FLAG file` on `text`."""
        p = self._file(text)
        try:
            r = subprocess.run([self.path, flag, p], capture_output=True, text=True, timeout=60)
            return r.returncode, r.stdout
        except subprocess.TimeoutExpired:
            return 124, ""
        finally:
            os.unlink(p)

    def layouts(self, text):
        """{raw, fmt, min} or None when tkc --fmt does not parse it. The fmt
        layout is left out (and "fmt_lossy" set) when `tkc --min` of the
        `tkc --fmt` text is not `tkc --min` of the text: --fmt then changed
        the program's tokens, and a layout that is a different program
        cannot test a dialect (story 131.158)."""
        rc, fmt = self.run("--fmt", text)
        if rc != 0:
            return None
        rc, mn = self.run("--min", text)
        if rc != 0:
            return None
        rc, mmn = self.run("--min", mn)
        if rc != 0 or mmn != mn:
            # --min is not idempotent here: its output is another program
            # (`@( *T)` minified to `@(*T)` opens a comment, story 131.157),
            # so no layout can be compared through it.
            self.min_not_idempotent += 1
            return None
        rc, fmn = self.run("--min", fmt)
        if rc != 0 or fmn != mn:
            return {"raw": text, "min": mn, "fmt_lossy": _lossy_kind(mn, fmn if rc == 0 else "")}
        return {"raw": text, "fmt": fmt, "min": mn}

    def lint_fix(self, text):
        p = self._file(text)
        try:
            subprocess.run([self.path, "--lint", "--fix", p], capture_output=True, text=True, timeout=60)
            with open(p, encoding="utf-8") as f:
                return f.read()
        finally:
            os.unlink(p)

    def lint_json(self, text):
        p = self._file(text)
        try:
            return te.lint_fixes(p, self.path)
        finally:
            os.unlink(p)

    def migrate(self, path):
        r = subprocess.run([self.path, "--migrate", path], capture_output=True, text=True, timeout=60)
        return r.returncode, r.stdout


def _lossy_kind(mn, fmn):
    """'separator' when `tkc --fmt` only dropped or added `;` separators
    (the program is the same; the two canonical forms disagree on spelling),
    else 'tokens' (it changed the program)."""
    sm = difflib.SequenceMatcher(None, mn, fmn, autojunk=False)
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag != "equal" and set(mn[i1:i2] + fmn[j1:j2]) - {";"}:
            return "tokens"
    return "separator"


# ---------------------------------------------------------------------------
# Mutations
# ---------------------------------------------------------------------------

def _pick(path, op, n):
    h = hashlib.sha256(f"{path}\0{op}".encode()).digest()
    return int.from_bytes(h[:8], "big") % n


def _sig_index(toks):
    return [i for i, t in enumerate(toks) if t[0] not in ("ws", "comment")]


def mutate(path, text, op):
    toks = te.scan(text)
    sig = _sig_index(toks)
    T = lambda i: text[toks[i][1]:toks[i][2]]           # noqa: E731
    if op == "lit":
        cand = [i for i in sig if toks[i][0] == "word" and T(i).isdigit() and len(T(i)) < 15]
        if not cand:
            return None
        i = cand[_pick(path, op, len(cand))]
        a, b = toks[i][1], toks[i][2]
        return text[:a] + str(int(T(i)) + 1) + text[b:]
    if op == "ins":
        cand = []
        for k, i in enumerate(sig):
            if T(i) == "{" and k > 0 and (toks[sig[k - 1]][0] == "word" or T(sig[k - 1]) == ")") \
                    and k + 1 < len(sig) and T(sig[k + 1]) != "}":
                cand.append(i)
        if not cand:
            return None
        i = cand[_pick(path, op, len(cand))]
        b = toks[i][2]
        return text[:b] + "let zq=0;" + text[b:]
    if op == "del":
        cand = []
        for k, i in enumerate(sig):
            if T(i) == "let" and k > 0 and T(sig[k - 1]) in ("{", ";"):
                depth = 0
                for j in sig[k + 1:]:
                    t = T(j)
                    if t in "({":
                        depth += 1
                    elif t in ")}":
                        depth -= 1
                        if depth < 0:
                            break
                    elif t == ";" and depth == 0:
                        cand.append((i, j))
                        break
        if not cand:
            return None
        i, j = cand[_pick(path, op, len(cand))]
        a, b = toks[i][1], toks[j][2]
        # take the rest of the line too when the statement stood on its own line
        line_start = text.rfind("\n", 0, a) + 1
        nl = text.find("\n", b)
        if text[line_start:a].strip() == "" and nl >= 0 and text[b:nl].strip() == "":
            a, b = line_start, nl + 1
        return text[:a] + text[b:]
    if op == "ren":
        names = []
        for k, i in enumerate(sig[:-2]):
            if T(i) == "let" and toks[sig[k + 1]][0] == "word" and T(sig[k + 2]) == "=":
                n = T(sig[k + 1])
                if n not in names and n != "mut":
                    names.append(n)
        if not names:
            return None
        name = names[_pick(path, op, len(names))]
        out, last = [], 0
        for i in sig:
            if toks[i][0] == "word" and T(i) == name:
                out += [text[last:toks[i][1]], name + "q"]
                last = toks[i][2]
        out.append(text[last:])
        return "".join(out)
    raise ValueError(op)


MUTATIONS = ("lit", "ins", "del", "ren")


# ---------------------------------------------------------------------------
# Building the pairs
# ---------------------------------------------------------------------------

def tracked_tk():
    r = subprocess.run(["git", "ls-files", "*.tk"], cwd=ROOT, capture_output=True, text=True, check=True)
    out = []
    for p in r.stdout.split():
        if p.startswith(EXCLUDE_PREFIXES) or p.endswith(".legacy.tk") or p.endswith(".blocked.tk"):
            continue
        out.append(p)
    return sorted(out)


def _read(rel):
    with open(os.path.join(ROOT, rel), encoding="utf-8", errors="strict") as f:
        return f.read()


def build_source(args):
    """Worker: one tracked file -> its pairs (mutations + lint) and the lint
    span-mapping check."""
    rel, tkc_path, tmp = args
    tk = Tkc(tkc_path, tmp)
    try:
        text = _read(rel)
    except (UnicodeDecodeError, OSError):
        return {"file": rel, "skip": "unreadable"}
    old = tk.layouts(text)
    if old is None:
        return {"file": rel, "skip": "tkc --min is not idempotent" if tk.min_not_idempotent
                else "does not parse (tkc --fmt)"}
    pairs = []
    for op in MUTATIONS:
        nt = mutate(rel, text, op)
        if nt is None or nt == text:
            continue
        new = tk.layouts(nt)
        if new is None or new["min"] == old["min"]:
            continue
        pairs.append({"src": op, "file": rel, "old": old, "new": new})
    # lint: the fixpoint pair, and the round-0 span -> patch mapping check
    lint = None
    fixes = tk.lint_json(text)
    if fixes:
        spliced = te.splice_lint_fixes(text, fixes)
        p = te.patch_from_lint(text, fixes, os.path.basename(rel))
        lint = {"file": rel, "fixes": len(fixes),
                "apply_ok": p.apply(text) == spliced,
                "anti_ok": p.anti_apply(spliced) == text}
        try:
            r = te.apply_blocks(old["min"], te.parse_blocks(p.text), "tokens")
            rc, rmin = tk.run("--min", r)
            _, smin = tk.run("--min", spliced)
            lint["min_ok"] = rc == 0 and rmin == smin
        except te.ApplyError:
            lint["min_ok"] = False
        fixed = tk.lint_fix(text)
        if fixed != text:
            new = tk.layouts(fixed)
            if new is not None:
                pairs.append({"src": "lint", "file": rel, "old": old, "new": new})
    return {"file": rel, "pairs": pairs, "lint": lint, "fmt_lossy": old.get("fmt_lossy")}


def pattern_pairs(tk):
    with open(os.path.join(ROOT, "patterns", "catalogue.json"), encoding="utf-8") as f:
        cat = json.load(f)
    pairs = []
    for e in cat["entries"]:
        canon = e["verdict"]["canonical"]
        fx = {c["form"]: c["fixture"] for c in e["candidates"]}
        if canon not in fx or fx[canon].endswith(".blocked.tk"):
            continue
        new = tk.layouts(_read(fx[canon]))
        if new is None:
            continue
        for form, path in sorted(fx.items()):
            if form == canon or path.endswith(".blocked.tk"):
                continue
            old = tk.layouts(_read(path))
            if old is not None and old["min"] != new["min"]:
                pairs.append({"src": "pattern", "file": f"{e['id']}:{form}->{canon}", "old": old, "new": new})
    return pairs


def migrate_pairs(tk):
    d = os.path.join(ROOT, "test", "migrate")
    pairs = []
    for name in sorted(os.listdir(d)):
        if not name.endswith(".legacy.tk"):
            continue
        p = os.path.join(d, name)
        rc, out = tk.migrate(p)
        old = _read(os.path.relpath(p, ROOT))
        if rc == 0 and out and out != old:
            pairs.append({"src": "migrate", "file": f"test/migrate/{name}",
                          "old": {"raw": old}, "new": {"raw": out}})
    return pairs


# ---------------------------------------------------------------------------
# Measuring
# ---------------------------------------------------------------------------

_ENC = {}


def tokens(text):
    if not _ENC:
        import tiktoken
        _ENC["cl100k"] = tiktoken.get_encoding("cl100k_base")
        _ENC["o200k"] = tiktoken.get_encoding("o200k_base")
    return {k: len(e.encode(text, disallowed_special=())) for k, e in _ENC.items()}


def measure_pair(args):
    """Worker: every dialect x layout for one pair. Returns rows plus the
    texts whose survival needs `tkc --min` (checked by the caller in bulk)."""
    pair, tkc_path, tmp = args
    tk = Tkc(tkc_path, tmp)
    rows = []
    min_cache = {}

    def tmin(text):
        k = hashlib.sha256(text.encode()).hexdigest()
        if k not in min_cache:
            rc, out = tk.run("--min", text)
            min_cache[k] = out if rc == 0 else None
        return min_cache[k]

    old, new = pair["old"], pair["new"]
    for A in LAYOUTS:
        if A not in old or A not in new:
            continue
        o, n = old[A], new[A]
        for d in te.DIALECTS:
            p = te.Patch(d, o, n, "f.tk")
            row = {"src": pair["src"], "file": pair["file"], "dialect": d, "layout": A,
                   "bytes": len(p.text.encode()), **{f"tok_{k}": v for k, v in tokens(p.text).items()}}
            if d in SR_FAMILY:
                row["json_bytes"] = len(p.json_text.encode())
                row.update({f"json_tok_{k}": v for k, v in tokens(p.json_text).items()})
                row["blocks"] = len(p.blocks)
            try:
                row["apply"] = p.apply(o) == n
            except te.ApplyError:
                row["apply"] = False
            try:
                row["anti"] = p.anti_apply(n) == o
            except te.ApplyError:
                row["anti"] = False
            surv = {}
            for B in LAYOUTS:
                if B == A or B not in old or B not in new:
                    continue
                try:
                    r = p.apply(old[B])
                except te.ApplyError:
                    surv[B] = "refused"
                    continue
                if r == new[B]:
                    surv[B] = "ok"
                    continue
                m = tmin(r)
                surv[B] = "ok" if m is not None and m == new["min"] else "wrong"
            row["survive"] = surv
            rows.append(row)
    return rows


def summarise(rows, lint_checks, meta):
    by = {}
    for r in rows:
        by.setdefault((r["dialect"], r["layout"]), []).append(r)
    table = []
    for (d, A), rs in sorted(by.items(), key=lambda x: (te.DIALECTS.index(x[0][0]), LAYOUTS.index(x[0][1]))):
        ent = {"dialect": d, "layout": A, "n": len(rs),
               "apply": sum(r["apply"] for r in rs), "anti": sum(r["anti"] for r in rs),
               "bytes_total": sum(r["bytes"] for r in rs),
               "bytes_median": statistics.median(r["bytes"] for r in rs),
               "tok_cl100k_total": sum(r["tok_cl100k"] for r in rs),
               "tok_o200k_total": sum(r["tok_o200k"] for r in rs)}
        if d in SR_FAMILY:
            ent["json_tok_cl100k_total"] = sum(r["json_tok_cl100k"] for r in rs)
            ent["json_tok_o200k_total"] = sum(r["json_tok_o200k"] for r in rs)
        for B in LAYOUTS:
            outs = [r["survive"][B] for r in rs if B in r["survive"]]
            if outs:
                ent[f"to_{B}"] = {k: outs.count(k) for k in ("ok", "refused", "wrong")}
        table.append(ent)
    srcs = {}
    for r in rows:
        if r["dialect"] == "whole" and r["layout"] == "raw":
            srcs[r["src"]] = srcs.get(r["src"], 0) + 1
    lint = {"files": len(lint_checks), "fixes": sum(c["fixes"] for c in lint_checks),
            "apply_ok": sum(c["apply_ok"] for c in lint_checks),
            "anti_ok": sum(c["anti_ok"] for c in lint_checks),
            "min_ok": sum(c.get("min_ok", False) for c in lint_checks)}
    return {**meta, "pairs_by_source": srcs, "lint_mapping": lint, "table": table}


def _sha(path):
    with open(path, "rb") as f:
        return hashlib.sha256(f.read()).hexdigest()


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--tkc", default=os.path.join(ROOT, "tkc"))
    ap.add_argument("--out")
    ap.add_argument("--rows", help="also write every per-pair row (JSON lines)")
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--limit", type=int, default=0)
    a = ap.parse_args(argv)
    tkc = os.path.abspath(a.tkc)
    ver = subprocess.run([tkc, "--version"], capture_output=True, text=True).stdout.strip()
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=ROOT, capture_output=True, text=True).stdout.strip()
    files = tracked_tk()
    if a.limit:
        files = files[:a.limit]
    with tempfile.TemporaryDirectory(prefix="tkedit") as tmp:
        tk = Tkc(tkc, tmp)
        with cf.ProcessPoolExecutor(a.jobs) as ex:
            built = list(ex.map(build_source, [(f, tkc, tmp) for f in files], chunksize=4))
        pairs = [p for b in built for p in b.get("pairs", [])]
        pairs += pattern_pairs(tk) + migrate_pairs(tk)
        lint_checks = [b["lint"] for b in built if b.get("lint")]
        skipped = {}
        for b in built:
            if "skip" in b:
                skipped[b["skip"]] = skipped.get(b["skip"], 0) + 1
        with cf.ProcessPoolExecutor(a.jobs) as ex:
            rows = [r for rs in ex.map(measure_pair, [(p, tkc, tmp) for p in pairs], chunksize=2) for r in rs]
    meta = {"story": "131.57", "date": datetime.date.today().isoformat(), "tkc": ver, "toke_head": head,
            "source_files": len(files), "skipped": skipped, "pairs": len(pairs),
            "pairs_without_fmt": sum(1 for p in pairs if "min" in p["old"]
                                     and ("fmt" not in p["old"] or "fmt" not in p["new"])),
            "files_fmt_lossy": {k: sorted(b["file"] for b in built if b.get("fmt_lossy") == k)
                                for k in ("separator", "tokens")},
            "tokenizers": "tiktoken cl100k_base, o200k_base (informational)",
            "toke_edit_sha256": _sha(os.path.join(ROOT, "scripts", "edit", "toke_edit.py")),
            "bench_sha256": _sha(os.path.abspath(__file__))}
    res = summarise(rows, lint_checks, meta)
    if a.out:
        with open(a.out, "w", encoding="utf-8") as f:
            json.dump(res, f, indent=1)
            f.write("\n")
    if a.rows:
        with open(a.rows, "w", encoding="utf-8") as f:
            for r in rows:
                f.write(json.dumps(r) + "\n")
    print(render_table(res))
    return 0


def render_table(res):
    out = [f"131.57 edit-format bench: {res['pairs']} pairs from {res['source_files']} files "
           f"({res['pairs_by_source']}); tkc {res['tkc']}",
           f"lint span mapping: {res['lint_mapping']}",
           f"{'dialect':7} {'lay':4} {'n':>5} {'apply':>5} {'anti':>5} {'->raw ok/ref/wrong':>20} "
           f"{'->fmt ok/ref/wrong':>20} {'->min ok/ref/wrong':>20} {'cl100k':>8} {'o200k':>8}"]
    for e in res["table"]:
        def s(B):
            v = e.get(f"to_{B}")
            return f"{v['ok']}/{v['refused']}/{v['wrong']}" if v else "-"
        out.append(f"{e['dialect']:7} {e['layout']:4} {e['n']:>5} {e['apply']:>5} {e['anti']:>5} "
                   f"{s('raw'):>20} {s('fmt'):>20} {s('min'):>20} {e['tok_cl100k_total']:>8} {e['tok_o200k_total']:>8}")
    return "\n".join(out)


if __name__ == "__main__":
    sys.exit(main())
