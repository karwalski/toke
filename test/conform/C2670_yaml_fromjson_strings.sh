#!/usr/bin/env bash
# C2670_yaml_fromjson_strings.sh -- yaml.fromjson writes every JSON string so
# that YAML reads back the same string, and std.yaml's own readers do too
# (story 127.640).
#
# THE DEFECT: json_to_yaml_r copied the bytes between a string's quotes.
#   - a key holding \" ended the key scan: {"a\"b":1,"c":2} came back as
#     `a\: `, with the rest of the document lost;
#   - escapes stayed as escape text in a plain scalar: ["\u00e9"] -> `- \u00e9`;
#   - "true", "42", "", "#x" and "a: b" were written plain, where YAML reads a
#     bool, a number, null, a comment and a syntax error.
# All were $ok: silent wrong answers.
#
# THE FIX: escapes are decoded, and a string whose plain form would not read
# back as itself is written double-quoted, keys included.  yaml.str, yaml.arr
# and yaml.tojson strip quotes and decode the escapes; the accessors find a
# quoted key; yaml.tojson keeps a quoted "42" a string and always writes JSON.
#
# WHAT IS ASSERTED (one toke program):
#   1. exact YAML for the story's inputs and for each quoting rule;
#   2. strings that need no quotes are written plain, as before;
#   3. yaml.str / yaml.i64 / yaml.arr read back what yaml.fromjson wrote;
#   4. yaml.tojson(yaml.fromjson(j)) is j, for a mapping and a sequence of
#      ~2,000 strings (every ASCII character alone, first and last; every
#      reserved word; random mixtures), compared by Python's JSON parser, and
#      for [], {}, [1] and [""] ([] came back as {}), and long keys;
#   5. when Python has PyYAML (an independent YAML 1.1 reader): it reads the
#      same strings back (skipped otherwise).
#
# Negative control: TKC_STDLIB_DIR=<tree at a48914e2>/src/stdlib -> every
# case of groups 1, 3 and 5 fails, and in group 4 all but {}, [1] and [""]
# (29 failures, 5 passed; group 2 passes).
#
# 127.704: yaml.tojson is $str!$yamlerr; the program matches it.
#
# Story: 127.640
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2670_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2670: yaml.fromjson strings read back as the same strings (127.640)"
echo "---------------------------------------------------------------------"

cat > p.tk <<'TOKE'
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=str:std.str;
i=yaml:std.yaml;
f=conv(j:$str):$str{<mt yaml.fromjson(j) {$ok:s s;$err:e "ERR"}};
f=doc(j:$str):$yamlval{<mt yaml.dec(conv(j)) {$ok:v v;$err:e yaml.empty()}};
f=get(j:$str;k:$str):$str{<mt yaml.str(doc(j);k) {$ok:s s;$err:e "MISSING"}};
f=geti(j:$str;k:$str):i64{<mt yaml.i64(doc(j);k) {$ok:n n;$err:e 0-1}};
f=main():i64{
  let mode=os.getenv("C2670_MODE");
  let j=mt file.read(os.getenv("C2670_IN")) {$ok:s s;$err:e ""};
  if(mode=="yaml"){io.print(conv(j))};
  if(mode=="json"){io.print(mt yaml.tojson(conv(j)) {$ok:s s;$err:e "ERR"})};
  if(mode=="read"){
    let d="{\"q\\\"k\":\"x\\ny\",\"a: b\":7,\"42\":\"\\u00e9\",\"plain\":\"it's\",\"\":\"e\",\"xs\":[\"a: b\",\"\\t\",\"z\"]}";
    io.println("1[\(get(d;"q\"k"))]");
    io.println("2[\(geti(d;"a: b"))]");
    io.println("3[\(get(d;"42"))]");
    io.println("4[\(get(d;"plain"))]");
    io.println("5[\(get(d;""))]");
    io.println("6[\(get(d;"a"))]");
    let xs=mt yaml.arr(doc(d);"xs") {$ok:a a;$err:e @()};
    lp(let i=0;i<(xs.len as i64);i=i+1){io.println("7[\(xs.get(i).raw)]")}
  };
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "compile"; head -8 p.log | sed 's/^/        /'
    echo "C2670: ${PASS} passed, ${FAIL} failed"; exit 1
fi

# want <label> <json> <expected yaml>
want() {
    printf '%s' "$2" > in.json
    local got; got="$(C2670_MODE=yaml C2670_IN=in.json tk_run ./p 2>&1)"
    if [ "${got}" = "$3" ]; then pass "$1"
    else fail "$1: $2"; echo "        got:  ${got}"; echo "        want: $3"; fi
}
NL=$'\n'
echo "1. exact YAML"
want "key with an escaped quote; the rest is kept" '{"a\"b":1,"c":2}' "a\"b: 1${NL}c: 2"
want "\\u escape decoded"            '["\u00e9"]'            '- é'
want "surrogate pair decoded"        '["\ud83d\ude00"]'      '- 😀'
want "newline"                       '["line\nbreak"]'       '- "line\nbreak"'
want "a: b"                          '{"k":"a: b"}'          'k: "a: b"'
want "the string true"               '{"t":"true"}'          't: "true"'
want "the string 42"                 '{"k":"42"}'            'k: "42"'
want "the empty string"              '{"e":""}'              'e: ""'
want "#x"                            '{"h":"#x"}'            'h: "#x"'
want "x #y"                          '["x #y"]'              '- "x #y"'
want "words, any case"               '["No","NULL","y","oFF","~"]' "- \"No\"${NL}- \"NULL\"${NL}- \"y\"${NL}- \"oFF\"${NL}- \"~\""
want "numbers and dates"             '["-1",".5","1e3","2024-01-01","12:30"]' "- \"-1\"${NL}- \".5\"${NL}- \"1e3\"${NL}- \"2024-01-01\"${NL}- \"12:30\""
want "leading and trailing space"    '[" a","a "]'           "- \" a\"${NL}- \"a \""
want "trailing colon"                '["a:"]'                '- "a:"'
want "backslash and quote: text in a plain scalar, escaped in a quoted one" '["a\\b","a\"b","a\\b: \"c\""]' "- a\\b${NL}- a\"b${NL}- \"a\\\\b: \\\"c\\\"\""
want "indicators"                    '["- a","? a","[a","{a","&a","*a","!a","|","> a","%a","@a","`a","'"'"'a"]' \
    "- \"- a\"${NL}- \"? a\"${NL}- \"[a\"${NL}- \"{a\"${NL}- \"&a\"${NL}- \"*a\"${NL}- \"!a\"${NL}- \"|\"${NL}- \"> a\"${NL}- \"%a\"${NL}- \"@a\"${NL}- \"\`a\"${NL}- \"'a\""
want "control characters, NEL, LS, BOM" '["\t\r\b\f\u0001\u007f\u0085\u2028\ufeff"]' '- "\t\r\b\f\u0001\u007f\u0085\u2028\ufeff"'
want "U+0000 and a lone surrogate keep their escape" '["\u0000","\ud800x"]' "- \"\\u0000\"${NL}- \"\\ud800x\""
want "keys"                          '{"true":1,"7":2,"":3,"a:b":4,"a b":5}' "\"true\": 1${NL}\"7\": 2${NL}\"\": 3${NL}\"a:b\": 4${NL}a b: 5"
want "a top-level string"            '"\"q\""'               '"\"q\""'
want "nested"                        '{"o":{"x\\y":["on"]}}' "o: ${NL}  x\\y: ${NL}    - \"on\""

echo "2. unchanged plain scalars"
want "plain strings"                 '["Alice","two words","http://x/y","it'"'"'s","a-b","a#b","trueish","$x","été"]' \
    "- Alice${NL}- two words${NL}- http://x/y${NL}- it's${NL}- a-b${NL}- a#b${NL}- trueish${NL}- \$x${NL}- été"
want "non-strings"                   '{"a":[1,true,null,-2.5e3],"b":{},"c":[]}' "a: ${NL}  - 1${NL}  - true${NL}  - null${NL}  - -2.5e3${NL}b: {}${NL}c: []"

echo "3. std.yaml reads back what it wrote"
got="$(C2670_MODE=read C2670_IN=/dev/null tk_run ./p 2>&1)"
wantr="1[x${NL}y]${NL}2[7]${NL}3[é]${NL}4[it's]${NL}5[e]${NL}6[MISSING]${NL}7[a: b]${NL}7[	]${NL}7[z]"
if [ "${got}" = "${wantr}" ]; then pass "yaml.str, yaml.i64 and yaml.arr"
else fail "yaml.str, yaml.i64 and yaml.arr"; printf '%s\n' "${got}" | sed 's/^/        /'; fi

echo "4-5. round trips"
python3 - <<'PY'
import json, random
r = random.Random(127640)
one = [chr(c) for c in range(1, 128)] + list("\x85\xa0\u2028\u2029\ufeff\u00e9\U0001f600")
words = ["true", "False", "NULL", "yes", "No", "on", "OFF", "y", "N", "~", "null ", "<<", "=", "---", "...",
         "1", "-1", "+1", "0x1F", "0o7", "1_000", "1.5", ".5", "5.", "1e5", ".inf", "-.INF", ".nan", "1:30",
         "2001-12-14", "", " ", "- ", "-", "-a", "a: b", "a:b", "a #b", "a#b", "a:", ": a", "{}", "[]", "{a: 1}",
         "\\n", "\\", "\"", "'", "''", "'a'", "\"a\"", "a\\", "C:\\new", "%TAG", "&a", "*a", "!!str x"]
s = list(words) + one + [c + "a" for c in one] + ["a" + c for c in one] + ["a" + c + "b" for c in one]
alpha = one + list("::##  --\"\"''\\\\") * 4 + list("abc123")
while len(s) < 2000:
    s.append("".join(r.choice(alpha) for _ in range(r.randint(1, 9))))
seen, m = set(), {}
for i, x in enumerate(s):
    if x not in seen:
        seen.add(x); m[x] = s[-1 - i]
json.dump(s, open("seq.json", "w")); json.dump(m, open("map.json", "w"), ensure_ascii=False)
json.dump({"a": s[:300], "b": [{"k": v, v: 1} for v in s[300:600]]}, open("nest.json", "w"))
PY
for d in seq map; do
    C2670_MODE=json C2670_IN=$d.json tk_run ./p > $d.back 2> $d.err
    if msg="$(python3 - "$d" <<'PY'
import json, sys
d = sys.argv[1]
want = json.load(open(d + ".json"))
got = json.loads(open(d + ".back", "rb").read().decode("utf-8"))
if got != want:
    w = want.items() if isinstance(want, dict) else enumerate(want)
    for k, v in w:
        g = got.get(k) if isinstance(got, dict) else got[k] if k < len(got) else None
        if g != v: print("%r: got %r, want %r" % (k, g, v)); break
    sys.exit(1)
PY
)"; then pass "yaml.tojson(yaml.fromjson(${d}.json)) is the same document"
    else fail "yaml.tojson(yaml.fromjson(${d}.json))"; printf '%s\n' "${msg}" | tail -2 | cut -c1-300 | sed 's/^/        /'; fi
done
for j in '[]' '{}' '[1]' '[""]'; do
    printf '%s' "$j" > small.json
    got="$(C2670_MODE=json C2670_IN=small.json tk_run ./p 2>&1)"
    if [ "${got}" = "$j" ]; then pass "yaml.tojson(yaml.fromjson(${j})) is ${j}"
    else fail "yaml.tojson(yaml.fromjson(${j})): got ${got}"; fi
done
python3 -c 'print("{\"" + "k" * 1100 + "\":1,\"a: " + "k" * 1100 + "\":\"x\"}", end="")' > long.json
if [ "$(C2670_MODE=json C2670_IN=long.json tk_run ./p 2>&1)" = "$(cat long.json)" ]; then
    pass "std.yaml reads back keys of 1,100 characters (YAML itself allows 1,024: 127.706)"
else fail "std.yaml reads back keys of 1,100 characters"; fi
if python3 -c 'import yaml' 2>/dev/null; then
    for d in seq map nest; do
        C2670_MODE=yaml C2670_IN=$d.json tk_run ./p > $d.yaml 2> $d.err
        if msg="$(python3 - "$d" 2>&1 <<'PY'
import json, sys, yaml
d = sys.argv[1]
want = json.load(open(d + ".json"))
got = yaml.safe_load(open(d + ".yaml", "rb").read().decode("utf-8"))
if got != want: print("differs"); sys.exit(1)
PY
)"; then pass "PyYAML reads ${d}.json's YAML back as the same document"
        else fail "PyYAML on ${d}.json's YAML"; printf '%s\n' "${msg}" | tail -3 | cut -c1-300 | sed 's/^/        /'; fi
    done
else
    echo "  SKIP: PyYAML not installed (the independent YAML 1.1 reader)"
fi
echo "---------------------------------------------------------------------"
echo "C2670: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
