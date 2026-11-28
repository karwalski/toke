#!/usr/bin/env bash
# C2360_yaml_fromjson_output_bound.sh -- yaml.fromjson refuses an amplified or
# over-deep document with $yamlerr.$toolarge and still converts real ones
# (story 127.577).
#
# THE DEFECT: json_to_yaml_r indents every block element two columns per level,
# so an element d arrays deep costs 2d + 1 bytes of YAML besides its own text.
# YAML_MAX_INDENT (127.542) capped the depth at 256 but not the output: a
# 60,511-byte array nested 256 deep around 30,000 elements `1` made 15,485,534
# bytes of YAML (255.9x, 35 MB max RSS), linear in the input, so a 4 MiB
# request body would make about 1 GB.  And a document nested past the cap came
# back with its deeper levels silently dropped (400 deep: 66,562 bytes, the
# innermost 144 levels missing) -- a silent wrong answer.
#
# THE FIX (owner policy of 127.546, applied here): yaml.fromjson is now
# $str!$yamlerr.  When the YAML would exceed 1 MiB + 64 bytes per input byte
# (and never more than 256 MiB), or a value is nested more than 256 levels
# deep, it returns $yamlerr.$toolarge and no document -- never a truncated
# one.  The length is measured before any output is allocated.
#
# WHAT THIS DRIVES (a toke program, each run under tk_run's hang guard):
#   1. the 60,511-byte amplification input (also
#      test/fuzz/corpus-adversarial/yaml_fromjson_indent_amplification_127577.json):
#      the $toolarge arm binds the documented message, and max RSS (when
#      /usr/bin/time can report it) stays under 16 MiB (35 MB before);
#   2. the depth limit: 257 nested arrays, 257 nested objects and the
#      400-deep fuzz input are $toolarge with the depth message; exactly 256
#      nested arrays (and 256 objects) convert, to the expected text;
#   3. real documents convert exactly as before: the documented example, the
#      C1652 example, and a 1.4 MB minified document of records (past the
#      1 MiB floor) whose expected YAML an independent Python model of the
#      converter computes;
#   4. the ratio part of the bound: 200,000 one-byte elements nested 60 deep
#      (24.4 MB of YAML, ratio ~61) convert to the model's text; nested 80
#      deep (ratio ~81) they are refused.
# The exact boundary (output == bound converts, bound + 1 is refused) and the
# 256 MiB ceiling are C2361.
#
# Negative control: TKC=<a pre-127.577 tkc> does not compile the program
# (yaml.fromjson returned $str there: the 4-arm $yamlerr match is rejected);
# with the mt removed, the old tree makes 15.5 MB of YAML at 35 MB RSS on
# case 1 and returns the truncated 66,562 bytes for the 400-deep input.
#
# Story: 127.577
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
TKC="${TKC:-${REPO_ROOT}/tkc}"
ART="${REPO_ROOT}/test/fuzz/corpus-adversarial/yaml_fromjson_indent_amplification_127577.json"
DEEP="${REPO_ROOT}/test/fuzz/corpus-adversarial/yaml_deep_seq_past_cap_127542.json"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
for f in "${ART}" "${DEEP}"; do
    [ -f "${f}" ] || { echo "FAIL: adversarial input missing: ${f}"; exit 1; }
done
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2360_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2360: yaml.fromjson output bound and depth limit (127.577)"
echo "------------------------------------------------------------"

MSG='yaml.fromjson: the YAML would exceed the output bound (1 MiB + 64 bytes per input byte, at most 256 MiB)'
DMSG='yaml.fromjson: the JSON nests more than 256 levels deep'

# Prints the YAML, or the variant and its message.
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=yaml:std.yaml;
f=main():i64{
  let c=mt file.read(os.getenv("C2360_IN")){$ok:s s;$err:e ""};
  let y=mt yaml.fromjson(c){$ok:s s;$err:e mt e {$parse:m "PARSE:\(m)";$type:m "TYPE:\(m)";$missing:m "MISSING:\(m)";$toolarge:m "TOOLARGE:\(m)"}};
  io.print("\(y)\n");
  <0
};
TOKE
if ! "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "toke: compile"; head -8 p.log | sed 's/^/        /'
    echo "C2360: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# $1 input file, $2 label, $3 file holding the expected stdout
run() {
    C2360_IN="$1" tk_run ./p > got.out 2> got.err; rc=$?
    if [ "${rc}" -ne 0 ]; then
        fail "$2: exit $(tk_rc "${rc}")"; head -c 300 got.err | sed 's/^/        /'
    elif ! cmp -s got.out "$3"; then
        fail "$2: output differs ($(wc -c < got.out | tr -d ' ') bytes, want $(wc -c < "$3" | tr -d ' '))"
        head -c 200 got.out | sed 's/^/        /'; echo
    else
        pass "$2"
    fi
}

# ── 1. the amplification input ────────────────────────────────────────────
printf 'TOOLARGE:%s\n' "${MSG}" > want_big
run "${ART}" "60,511-byte array nested 256 deep: \$toolarge with the documented message" want_big
rss=""
if /usr/bin/time -l true > /dev/null 2>&1; then
    C2360_IN="${ART}" /usr/bin/time -l ./p > /dev/null 2> rss.txt
    rss=$(awk '/maximum resident set size/ {print int($1/1024)}' rss.txt)
elif /usr/bin/time -v true > /dev/null 2>&1; then
    C2360_IN="${ART}" /usr/bin/time -v ./p > /dev/null 2> rss.txt
    rss=$(awk -F: '/Maximum resident set size/ {gsub(/ /,"",$2); print $2}' rss.txt)
fi
if [ -z "${rss}" ]; then
    echo "  NOTE: /usr/bin/time cannot report max RSS here; RSS not checked (C2361 checks it in C)"
elif [ "${rss}" -lt 16384 ]; then
    pass "60,511-byte input: max RSS ${rss} KiB (< 16 MiB; 35 MB before 127.577)"
else
    fail "60,511-byte input: max RSS ${rss} KiB (>= 16 MiB)"
fi

# ── 2-4. generated inputs, and their expected YAML from a Python model ─────
python3 - <<'PY'
import json
# An independent model of json_to_yaml_r for well-formed JSON whose strings
# need no escapes (the converter copies a string's text between its quotes).
def emit(v, ind, out):
    if isinstance(v, dict):
        if not v: out.append("{}"); return
        for k, x in v.items():
            out.append("\n" + " " * ind + k + ": "); emit(x, ind + 2, out)
    elif isinstance(v, list):
        if not v: out.append("[]"); return
        for x in v:
            out.append("\n" + " " * ind + "- "); emit(x, ind + 2, out)
    elif isinstance(v, str): out.append(v)
    else: out.append(json.dumps(v))
def yaml_of(v):
    out = []; emit(v, 0, out); s = "".join(out)
    return s[1:] if s.startswith("\n") else s
def write(name, v):
    open(name + ".json", "w").write(json.dumps(v, separators=(",", ":")))
    open("want_" + name, "w").write(yaml_of(v) + "\n")
def nest_arr(d, inner):
    for _ in range(d): inner = [inner]
    return inner
def nest_obj(d, inner):
    for _ in range(d): inner = {"k": inner}
    return inner
# depth: 256 levels convert; 257 do not
open("a257.json", "w").write("[" * 257 + "1" + "]" * 257)
open("o257.json", "w").write('{"k":' * 257 + "1" + "}" * 257)
write("a256", nest_arr(256, 1))
write("o256", nest_obj(256, 1))
# documented example, and C1652's
write("doc", {"name": "Alice", "age": 30})
write("c1652", {"a": 1, "b": "two"})
# 1.4 MB of minified records (YAML ~2.6 MB: past the 1 MiB floor)
recs = [{"id": i, "user": {"name": "user%05d" % i, "tags": ["a", "b%d" % (i % 7)],
         "active": i % 3 == 0, "score": round(i * 0.25, 2), "note": None}}
        for i in range(14000)]
write("recs", {"items": recs, "count": len(recs), "empty": [], "none": {}})
# the ratio part of the bound: 200,000 one-byte elements, 60 and 80 deep
for d in (60, 80):
    v = nest_arr(d - 1, [1] * 200000)
    open("r%d.json" % d, "w").write(json.dumps(v, separators=(",", ":")))
    open("want_r%d" % d, "w").write(yaml_of(v) + "\n")
PY
printf 'TOOLARGE:%s\n' "${DMSG}" > want_deep
run a257.json "257 nested arrays: \$toolarge with the depth message" want_deep
run o257.json "257 nested objects: \$toolarge with the depth message" want_deep
run "${DEEP}" "400-deep fuzz input (was truncated to 66,562 bytes): \$toolarge" want_deep
run a256.json "256 nested arrays: converts" want_a256
run o256.json "256 nested objects: converts" want_o256
run doc.json "documented example" want_doc
run c1652.json "C1652 example" want_c1652
run recs.json "$(wc -c < recs.json | tr -d ' ')-byte minified records: identical to the model" want_recs
run r60.json "200,000 elements 60 deep ($(wc -c < r60.json | tr -d ' ') bytes): converts to the model's $(wc -c < want_r60 | tr -d ' ') bytes" want_r60
run r80.json "200,000 elements 80 deep: \$toolarge" want_big

echo "------------------------------------------------------------"
echo "C2360: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
