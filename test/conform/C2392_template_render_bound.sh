#!/usr/bin/env bash
# C2392_template_render_bound.sh — tpl.render refuses an amplified render with
# $tmplerr kind "toolarge", parses each {{#each}} list once, and renders real
# templates exactly as before (story 127.579).
#
# THE DEFECT: an {{#each}} writes its body once per item, so the output grows
# with (body + values) x items while the input grows with body + items:
# {{#each xs}}{{big}}{{/each}} with a 32 KiB `big` and a 32 KiB list of 10,922
# empty strings rendered 357,892,096 bytes (718 MB max RSS).  And an inner
# {{#each}} re-parsed its JSON list for every outer item: a nest over a
# 5,000-item list that writes nothing took 1.5 s of CPU.
#
# THE FIX (the 127.546 policy, owner decision 2026-11-28): the output may be
# at most 1 MiB + 64 bytes per byte of input (template, partials, every var's
# key and value) and never more than 256 MiB, and the render's steps (nodes
# rendered + each items visited) are held to the same number; past either,
# tpl.render / tpl.renderfile return $tmplerr kind "toolarge" (a new field of
# $tmplerr: kind is "compile", "file" or "toolarge") and no output, never a
# truncated page.  Each {{#each}} list is parsed once per render.
#
# WHAT THIS DRIVES (a toke program; each run under tk_run's hang guard):
#   1. the 358 MB render: "toolarge" with the documented message, max RSS
#      under 64 MB; the 5,000-item zero-output nest: "toolarge" (its 25 M
#      steps pass the bound) in well under a second;
#   2. a 1,000-item nest that writes nothing (1,002,001 steps, under the
#      bound) renders "" -- once per list now, so quickly;
#   3. real renders exactly as before: a 300-row escaped table (python
#      computes the expected HTML), a 120 x 120 nest of {{.}} with {{@index}}
#      (python computes it), and tpl.renderfile of a page with a 200 KB body;
#   4. the other kinds: tpl.compile of 65 nested {{#if}} is "compile", and
#      tpl.renderfile of a missing file is "file".
# The exact output and step boundaries, the 256 MiB ceiling and partials are
# C2393.
#
# Negative control: TKC=<main 09fa1acf's tkc> does not compile the program
# (`e.kind` on a $tmplerr: E4025, the field did not exist).
#
# Story: 127.579
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2392_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2392: tpl.render output bound (127.579)"
echo "-----------------------------------------"

MSG='the output would exceed the render bound (1 MiB + 64 bytes per input byte, at most 256 MiB)'

# C2392_MODE "render": compile $SRC, render with xs=$XS big=$BIG; "file":
# tpl.renderfile($SRC) with body=$BIG.  Prints the output, or
# "ERR kind|msg".
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=s:std.str;
i=os:std.os;
i=file:std.file;
i=tpl:std.template;
f=rd(n:str):str{
  <mt file.read(os.getenv(n)){$ok:x x;$err:e ""}
};
f=er(e:$tmplerr):str{
  <s.concat(s.concat(s.concat("ERR ";e.kind);"|");e.msg)
};
f=main():i64{
  let xs=rd("C2392_XS");
  let big=rd("C2392_BIG");
  let out=mut."";
  if(os.getenv("C2392_MODE")=="file"){
    out=mt tpl.renderfile(os.getenv("C2392_SRC");tpl.vars(@("body":big;"title":"T & <t>"))){$ok:o o;$err:e er(e)}
  }el{
    let t=mt tpl.compile(rd("C2392_SRC")){$ok:t t;$err:e $tmpl{id:0;src:"COMPILE"}};
    if(t.src=="COMPILE"){
      out=mt tpl.compile(rd("C2392_SRC")){$ok:t "";$err:e er(e)}
    }el{
      out=mt tpl.render(t;tpl.vars(@("xs":xs;"big":big))){$ok:o o;$err:e er(e)}
    }
  };
  io.print(out);
  io.print("\n");
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "toke: compile"; head -8 p.log | sed 's/^/        /'
    echo "C2392: ${PASS} passed, ${FAIL} failed"; exit 1
fi
: > empty

# $1 mode, $2 src, $3 xs, $4 big, $5 label, $6 expected-stdout file
run() {
    C2392_MODE="$1" C2392_SRC="$2" C2392_XS="$3" C2392_BIG="$4" tk_run ./p > got.out 2> got.err; rc=$?
    if [ "${rc}" -ne 0 ]; then
        fail "$5: exit $(tk_rc "${rc}")"; head -c 300 got.err | sed 's/^/        /'
    elif ! cmp -s got.out "$6"; then
        fail "$5: output differs ($(wc -c < got.out | tr -d ' ') bytes, want $(wc -c < "$6" | tr -d ' '))"
        head -c 200 got.out | sed 's/^/        /'; echo
    else
        pass "$5"
    fi
}
# user CPU seconds and max RSS KiB of one render ("" when /usr/bin/time cannot say)
measure() {
    if /usr/bin/time -l true > /dev/null 2>&1; then
        C2392_MODE=render C2392_SRC="$1" C2392_XS="$2" C2392_BIG="$3" /usr/bin/time -l ./p > /dev/null 2> m.txt
        CPU=$(awk '/ user / {print $3}' m.txt); RSS=$(awk '/maximum resident set size/ {print int($1/1024)}' m.txt)
    elif /usr/bin/time -v true > /dev/null 2>&1; then
        C2392_MODE=render C2392_SRC="$1" C2392_XS="$2" C2392_BIG="$3" /usr/bin/time -v ./p > /dev/null 2> m.txt
        CPU=$(awk -F: '/User time/ {gsub(/ /,"",$2); print $2}' m.txt); RSS=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' m.txt)
    else
        CPU=""; RSS=""
    fi
}

python3 - <<'PY'
import json
def esc(v):
    return (v.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")
             .replace('"', "&quot;").replace("'", "&#39;"))
open("amp.tkt", "w").write("{{#each xs}}{{big}}{{/each}}")
open("big32k", "w").write("a" * 32768)
open("xs_empty", "w").write("[" + ",".join(['""'] * ((32768 - 2) // 3)) + "]")
open("nest.tkt", "w").write("{{#each xs}}{{#each xs}}{{/each}}{{/each}}")
open("xs5000", "w").write(json.dumps(["a"] * 5000, separators=(",", ":")))
open("xs1000", "w").write(json.dumps(["a"] * 1000, separators=(",", ":")))
open("want_empty", "w").write("\n")
# a 300-row table, values needing escapes
items = ["row %d <b>&'\"%d\"</b>" % (i, i * 7) for i in range(300)]
open("table.tkt", "w").write("<table>{{#each xs}}<tr><td>{{@index}}</td><td>{{.}}</td></tr>{{/each}}</table>")
open("xs_table", "w").write(json.dumps(items))
open("want_table", "w").write("<table>" + "".join(
    "<tr><td>%d</td><td>%s</td></tr>" % (i, esc(v)) for i, v in enumerate(items)) + "</table>\n")
# a 120 x 120 nest
n = ["n%d" % i for i in range(120)]
open("grid.tkt", "w").write("{{#each xs}}[{{@index}}:{{#each xs}}{{.}}{{@index}},{{/each}}]{{/each}}")
open("xs_grid", "w").write(json.dumps(n))
open("want_grid", "w").write("".join(
    "[%d:%s]" % (i, "".join("%s%d," % (v, j) for j, v in enumerate(n))) for i in range(120)) + "\n")
# tpl.renderfile: a page with a 200 KB body
body = "".join("<p>paragraph %d with text & more</p>\n" % i for i in range(5500))
open("body200k", "w").write(body)
open("page.tkt", "w").write("<html><head><title>{{title}}</title></head><body>{{body|raw}}</body></html>")
open("want_page", "w").write("<html><head><title>T &amp; &lt;t&gt;</title></head><body>" + body + "</body></html>\n")
open("deep.tkt", "w").write("{{#if a}}" * 65 + "x" + "{{/if}}" * 65)
PY

# ── 1. the amplification inputs ───────────────────────────────────────────
printf 'ERR toolarge|tpl.render: %s\n' "${MSG}" > want_toolarge
run render amp.tkt xs_empty big32k "32 KiB value x 10,922 items (358 MB before): toolarge, documented message" want_toolarge
measure amp.tkt xs_empty big32k
if [ -z "${RSS}" ]; then echo "  NOTE: /usr/bin/time cannot report max RSS here; not checked"
elif [ "${RSS}" -lt 65536 ]; then pass "358 MB render: max RSS ${RSS} KiB (< 64 MiB; 718 MB before 127.579)"
else fail "358 MB render: max RSS ${RSS} KiB (>= 64 MiB)"; fi
run render nest.tkt xs5000 empty "5,000-item nest that writes nothing (25 M steps): toolarge" want_toolarge
measure nest.tkt xs5000 empty
if [ -z "${CPU}" ]; then echo "  NOTE: /usr/bin/time cannot report CPU here; not checked"
elif awk -v c="${CPU}" 'BEGIN{exit !(c < 1.0)}'; then pass "5,000-item nest: ${CPU} s user CPU (< 1 s; 1.5 s rendering it before 127.579)"
else fail "5,000-item nest: ${CPU} s user CPU (>= 1 s)"; fi

# ── 2. a nest under the bound renders, parsing its list once ──────────────
run render nest.tkt xs1000 empty "1,000-item nest that writes nothing (1,002,001 steps): renders \"\"" want_empty
measure nest.tkt xs1000 empty
if [ -n "${CPU}" ]; then
    if awk -v c="${CPU}" 'BEGIN{exit !(c < 0.5)}'; then pass "1,000-item nest: ${CPU} s user CPU (< 0.5 s; one parse of the list)"
    else fail "1,000-item nest: ${CPU} s user CPU (>= 0.5 s)"; fi
fi

# ── 3. real renders exactly as before ─────────────────────────────────────
run render table.tkt xs_table empty "300-row escaped table: identical to the expected HTML" want_table
run render grid.tkt xs_grid empty "120 x 120 nest of {{.}} and {{@index}}: identical" want_grid
run file page.tkt empty body200k "tpl.renderfile, 200 KB body: identical" want_page

# ── 4. the other kinds ────────────────────────────────────────────────────
printf 'ERR compile|tpl.compile: the template could not be compiled\n' > want_compile
run render deep.tkt empty empty "tpl.compile of 65 nested {{#if}}: kind compile" want_compile
printf 'ERR file|tpl.renderfile: the template file could not be read or rendered\n' > want_file
run file no-such.tkt empty empty "tpl.renderfile of a missing file: kind file" want_file

echo "-----------------------------------------"
echo "C2392: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
