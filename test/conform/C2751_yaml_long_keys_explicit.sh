#!/usr/bin/env bash
# C2751_yaml_long_keys_explicit.sh -- yaml.fromjson writes a mapping key of
# more than 1,024 characters as an explicit key, and std.yaml reads that form
# (story 127.706).
#
# THE DEFECT.  YAML limits the key of `key: value` to 1,024 characters, its
# quotes and escapes included; yaml.fromjson wrote longer ones that way and
# returned $ok, and a YAML parser refused the document.
#
# WHAT IS ASSERTED:
#   1. the text: 1,024 characters written -> `key: `, 1,025 -> `? key`, then
#      `: ` on the next line, for a plain key, a quoted one, one that grows past
#      the limit by its escapes, and one of 2-byte characters (characters are
#      counted, not bytes);
#   2. yaml.tojson of it is the input, nested in a mapping and in a sequence
#      too, with scalar, mapping, sequence and empty values;
#   3. yaml.str, yaml.i64 and yaml.arr find the key;
#   4. optional, with PyYAML: it reads the same document.
#
# Negative control: C2751_STDLIB=<tree at 1617a97a>/src/stdlib with
# C2751_OLD=1 (yaml.tojson was a plain $str there): the four 1,025 cases of
# 1, 2 and 4 fail.
#
# Story: 127.706
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${C2751_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2751_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2751: yaml.fromjson keys over 1,024 characters are explicit keys (127.706)"
echo "------------------------------------------------------------------"
BACK='mt yaml.tojson(y) {$ok:j j;$err:e "ERR"}'
[ -n "${C2751_OLD:-}" ] && BACK='yaml.tojson(y)'
cat > p.tk <<TOKE
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=yaml:std.yaml;
f=main():i64{
  let j=mt file.read(os.getenv("C2751_IN")) {\$ok:s s;\$err:e ""};
  let k=mt file.read("key.txt") {\$ok:s s;\$err:e ""};
  let mode=os.getenv("C2751_MODE");
  let y=mt yaml.fromjson(j) {\$ok:s s;\$err:e "ERR"};
  let d=mt yaml.dec(y) {\$ok:d d;\$err:e yaml.empty()};
  if(mode=="yaml"){io.print(y)};
  if(mode=="json"){io.print(${BACK})};
  if(mode=="str"){io.print(mt yaml.str(d;k) {\$ok:s s;\$err:e "MISSING"})};
  if(mode=="i64"){let n=mt yaml.i64(d;k) {\$ok:n n;\$err:e 0-1};io.print("\(n)")};
  if(mode=="arr"){let a=mt yaml.arr(d;k) {\$ok:a a;\$err:e @()};io.print("\(a.len) \(a.get(1).raw)")};
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "compile"; head -8 p.log | cut -c1-300 | sed 's/^/        /'
    echo "C2751: ${PASS} passed, ${FAIL} failed"; exit 1
fi
: > key.txt
run() { C2751_MODE="$1" C2751_IN="$2" tk_run ./p 2>&1; }

# <name> <the key, a Python expression> <its text in YAML, likewise>
while IFS='|' read -r name key text; do
    python3 - "$key" "$text" <<'PY'
import json, sys
k, t = eval(sys.argv[1]), eval(sys.argv[2])
json.dump({k: "v", "z": 1}, open("in.json", "w"))
open("want.yaml", "w", encoding="utf-8").write(("? %s\n: v" if len(t) > 1024 else "%s: v") % t + "\nz: 1")
open("chars", "w").write(str(len(t)))
PY
    run yaml in.json > got.yaml
    if cmp -s got.yaml want.yaml; then pass "1 ${name}, $(cat chars) characters"
    else fail "1 ${name}, $(cat chars) characters: $(cut -c1-30 got.yaml | head -2 | tr '\n' '|')"; fi
done <<'EOF'
plain|"k"*1024|"k"*1024
plain|"k"*1025|"k"*1025
quoted|":"+"k"*1021|'":'+"k"*1021+'"'
quoted|":"+"k"*1022|'":'+"k"*1022+'"'
escapes|"\n"*511|'"'+"\\n"*511+'"'
escapes|"\n"*512|'"'+"\\n"*512+'"'
2-byte|"\u00e9"*1024|"\u00e9"*1024
2-byte|"\u00e9"*1025|"\u00e9"*1025
EOF

python3 - <<'PY'
import json
a, b, c = "k" * 1100, "a: " + "\t" * 600, "\u00e9" * 1025
json.dump({a: 1, "n": {b: {c: [1, {a: "x"}]}, "m": 2}, b: [], c: {}, "s": [{a: {"q": None}, b: "- z"}, {a: [[c]]}]},
          open("nest.json", "w"))
json.dump({"z": 0, a: "two words"}, open("s.json", "w")); json.dump({a: 42, "z": 0}, open("i.json", "w"))
json.dump({b: ["x", "y: z"], "z": 0}, open("a.json", "w"))
open("ka", "w").write(a); open("kb", "w").write(b)
PY
run json nest.json > nest.back
if python3 -c 'import json,sys; sys.exit(json.load(open("nest.json")) != json.load(open("nest.back")))' 2>/dev/null
then pass "2 yaml.tojson reads nested long keys back"; else fail "2 yaml.tojson: $(cut -c1-80 nest.back)"; fi
cp ka key.txt
got="$(run str s.json)|$(run i64 i.json)"; cp kb key.txt; got="${got}|$(run arr a.json)"
if [ "${got}" = "two words|42|2 y: z" ]; then pass "3 yaml.str, yaml.i64 and yaml.arr find a long key"
else fail "3 accessors: ${got}"; fi
if python3 -c 'import yaml' 2>/dev/null; then
    run yaml nest.json > nest.yaml
    if msg="$(python3 -c 'import json,sys,yaml; sys.exit(json.load(open("nest.json")) != yaml.safe_load(open("nest.yaml",encoding="utf-8")))' 2>&1)"
    then pass "4 PyYAML reads the same document"; else fail "4 PyYAML: $(printf '%s' "${msg}" | tail -3 | cut -c1-200)"; fi
else
    echo "  SKIP: 4 PyYAML not installed (the independent reader)"
fi
echo "------------------------------------------------------------------"
echo "C2751: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
