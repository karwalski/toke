#!/usr/bin/env bash
# C2674_yaml_enc_round_trip.sh -- yaml.enc writes a string that YAML, and
# std.yaml's own readers, read back as the same string (stories 127.703 and
# 127.640).
#
# THE DEFECT: yaml.enc put quotes round a value holding ':' '#' ',' and the
# like, but escaped nothing inside them.  Once yaml.str decoded a quoted
# scalar's escapes (127.640), the value C:\new\table came back from
# yaml.str(yaml.dec("k: " + yaml.enc(v)); "k") with a line break and a tab in
# it, as $ok.  It also wrote a "b": c as "a "b": c", which is not YAML, and
# true, 42, "- x" and " x " plain, where YAML reads a bool, a number, a
# sequence and a trimmed string.
#
# THE FIX: yaml.enc and yaml.fromjson share one writer and one test for what
# may stand plain, so the escapes written are the escapes read.
#
# WHAT IS ASSERTED (one toke program):
#   1. exact text for each rule;
#   2. text that was already right is unchanged, "a#b" quoted included;
#   3. ~2,000 strings, one per file line: v == yaml.str(yaml.dec("k: " +
#      yaml.enc(v)); "k"), the same through yaml.arr, and as a key;
#   4. PyYAML reads each "k: " + yaml.enc(v) back as v (skipped without it).
#
# Negative controls (TKC_STDLIB_DIR): 6 passed (group 2), 12 failed with
# a48914e2's src/stdlib (136 of 2,000 strings do not come back from yaml.str)
# and with 724d3af5's, where yaml.str decodes and yaml.enc does not escape
# (347 of 2,000).
#
# Story: 127.703, 127.640
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2674_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2674: yaml.enc strings read back as the same strings (127.703, 127.640)"
echo "---------------------------------------------------------------------"

# In "trip" mode the input is a JSON object {"0":v0,"1":v1,...}; std.json
# decodes each value, so no escape in a value depends on std.yaml.
cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=str:std.str;
i=json:std.json;
i=yaml:std.yaml;
f=doc(s:$str):$yamlval{<mt yaml.dec(s) {$ok:v v;$err:e yaml.empty()}};
f=trip(j:$jsonval):i64{
  let n=mt json.i64(j;"n") {$ok:v v;$err:e 0};
  lp(let i=0;i<n;i=i+1){
    let v=mt json.str(j;"\(i)") {$ok:s s;$err:e "NO SUCH VALUE"};
    let q=yaml.enc(v);
    let a=mt yaml.str(doc(str.concat("k: ";q));"k") {$ok:s s;$err:e "MISSING"};
    if(!(a==v)){io.println("str \(i)")};
    let xs=mt yaml.arr(doc(str.concat("k:\n  - ";q));"k") {$ok:x x;$err:e @()};
    if(!((xs.len as i64)==1)){io.println("arr \(i)")}el{
      if(!(xs.get(0).raw==v)){io.println("arr \(i)")}
    };
    let c=mt yaml.i64(doc(str.concat(q;": 7"));v) {$ok:x x;$err:e 0};
    if(!(c==7)){io.println("key \(i)")};
    io.println("@\(i) \(q)")
  };
  io.println("done \(n)");
  <0
};
f=main():i64{
  let mode=os.getenv("C2674_MODE");
  let t=mt file.read(os.getenv("C2674_IN")) {$ok:s s;$err:e ""};
  if(mode=="enc"){io.print(yaml.enc(t))};
  if(mode=="trip"){mt json.dec(t) {$ok:j trip(j);$err:e 1}};
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "compile"; head -12 p.log | sed 's/^/        /'
    echo "C2674: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# want <label> <value> <expected yaml>
want() {
    printf '%s' "$2" > in.txt
    local got; got="$(C2674_MODE=enc C2674_IN=in.txt tk_run ./p 2>&1)"
    if [ "${got}" = "$3" ]; then pass "$1"
    else fail "$1"; echo "        got:  ${got}"; echo "        want: $3"; fi
}
echo "1. exact text"
want "a Windows path"        'C:\new\table'      '"C:\\new\\table"'
want "a quote"               'a "b": c'          '"a \"b\": c"'
want "a line break and tab"  $'a\n\tb: c'        '"a\n\tb: c"'
want "true"                  'true'              '"true"'
want "42"                    '42'                '"42"'
want "- x"                   '- x'               '"- x"'
want "outer spaces"          ' x '               '" x "'
want "a control character"   $'a\x01'            '"a\u0001"'
echo "2. unchanged"
want "plain text"            'two words'         'two words'
want "a backslash in plain text" 'a\b'           'a\b'
want "a#b stays quoted"      'a#b'               '"a#b"'
want "a, b stays quoted"     'a, b'              '"a, b"'
want "it's stays quoted"     "it's"              "\"it's\""
want "UTF-8"                 'été 😀'            'été 😀'

echo "3-4. round trips"
python3 - <<'PY'
import json, random
r = random.Random(127703)
one = [chr(c) for c in range(1, 128)] + list("\x85\xa0\u2028\u2029\ufeff\u00e9\U0001f600")
s = ["C:\\new\\table", "a, b\\tc", "re: \\x41\\.txt", "#\\u0041", "", "\\", "\\\\: ", "true", "No", "~", "42",
     "1:30", "2001-12-14", "- ", "-", "---", "a: b", "a:", "[]", "{a: 1}", "'a'", "\"a\"", "''", "null", "<<", "="]
s += one + [c + "a" for c in one] + ["a" + c for c in one] + ["a" + c + "b" for c in one]
alpha = one + list("::##,,  \"\"''\\\\\\\\\\\\") * 4 + list("abnrtuxU0123")
while len(s) < 2000:
    s.append("".join(r.choice(alpha) for _ in range(r.randint(1, 12))))
d = {str(i): x for i, x in enumerate(s)}
d["n"] = len(s)
json.dump(d, open("vals.json", "w"), ensure_ascii=True)
PY
C2674_MODE=trip C2674_IN=vals.json tk_run ./p > trip.out 2> trip.err
if ! grep -aq '^done 2000$' trip.out; then
    fail "the round-trip program did not finish"; head -3 trip.err | sed 's/^/        /'
fi
for k in "str:yaml.str of the value" "arr:yaml.arr of the item" "key:yaml.i64 by the encoded key"; do
    bad="$(grep -ac "^${k%%:*} [0-9]*$" trip.out)"
    if [ "${bad}" -eq 0 ] && grep -aq '^done 2000$' trip.out; then pass "${k#*:} is the string encoded, 2,000 strings"
    else fail "${k#*:}: ${bad} of 2,000 differ"; fi
done
if python3 -c 'import yaml' 2>/dev/null; then
    if msg="$(python3 - 2>&1 <<'PY'
import json, yaml
d = json.load(open("vals.json"))
text = open("trip.out", "rb").read().decode("utf-8")
bad = []
for i in range(d["n"]):
    a = text.find("@%d " % i) + len("@%d " % i)
    b = min(x for x in (text.find("\n@%d " % (i + 1), a), text.find("\nstr %d\n" % (i + 1), a),
                        text.find("\narr %d\n" % (i + 1), a), text.find("\nkey %d\n" % (i + 1), a),
                        text.find("\ndone ", a)) if x >= 0)
    try: got = yaml.safe_load("k: " + text[a:b])["k"]
    except Exception as e: got = e.__class__
    if got != d[str(i)] or type(got) is not str: bad.append((d[str(i)], text[a:b], got))
if bad: print("%d of %d differ, first %r" % (len(bad), d["n"], bad[0])); raise SystemExit(1)
PY
)"; then pass "PyYAML reads every encoded value back as the string"
    else fail "PyYAML"; printf '%s\n' "${msg}" | tail -1 | cut -c1-300 | sed 's/^/        /'; fi
else
    echo "  SKIP: PyYAML not installed (the independent YAML 1.1 reader)"
fi
echo "---------------------------------------------------------------------"
echo "C2674: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
