#!/usr/bin/env bash
# C2750_yaml_tojson_nested_or_error.sh -- yaml.tojson converts nested YAML to
# the JSON it means, and returns $yamlerr for YAML it does not read
# (story 127.704).
#
# THE DEFECT.  yaml_to_json skipped indentation and read every line as
# `key: text`, and its result was a plain $str:
#   a:\n  b: 1\nc: []\n  ->  {"a":"","b":1,"c":"[]"}
#   a: 1 # note          ->  {"a":"1 # note"}
#   a: *x, a: |, a second document  ->  text, or merged into the first
#
# THE RULE NOW.  $str!$yamlerr.  Block collections of any shape, flow
# collections and scalars on one line, comments and `? key` entries are read as
# YAML 1.2.2 defines them, plain scalars by its core schema; anything else is
# $parse with the byte offset, and more than 256 levels $toolarge.
#
# WHAT IS ASSERTED (one toke program per group of inputs):
#   1. exact JSON for the story's inputs and each form that is read;
#   2. exact JSON for the core schema's scalars;
#   3. exact message for each form that is refused, never a document;
#   4. yaml.tojson(yaml.fromjson(j)) is j for 300 random nested documents;
#   5. 256 levels convert, 257 are $toolarge;
#   6. optional, with PyYAML: over 6,000 random texts, whatever yaml.tojson
#      accepts, PyYAML (with the core schema) reads as the same value;
#   7. two keys of one mapping with the same name are refused (also in 3), and
#      yaml.fromjson refuses two members of the same name: a reader would keep
#      one of the two values.  20,000 distinct keys convert, and one more that
#      repeats the first is refused at its own byte.
#
# Negative control: against the base (1617a97a) the program does not compile
# (yaml.tojson was no error union).  C2750_OLD=1 calls it as a plain $str
# there: each group fails (every refused text yields a document); 2 cases of
# 1 and the two conversions of 20,000 keys in 7 pass.  Before keys were compared (69579db1) the
# six texts of 3 with a repeated key, six cases of 7 and (with PyYAML) 6 fail.
#
# Story: 127.704
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${C2750_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2750_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2750: yaml.tojson: the JSON the YAML means, or an error (127.704)"
echo "------------------------------------------------------------------"

# The input file holds texts separated by U+0001 lines; one result line each.
CALL='mt yaml.tojson(y) {$ok:j "ok \(j)";$err:e mt e {$parse:m "parse \(m)";$type:m "type \(m)";$missing:m "missing \(m)";$toolarge:m "toolarge \(m)"}}'
[ -n "${C2750_OLD:-}" ] && CALL='"ok \(yaml.tojson(y))"'
cat > p.tk <<TOKE
m=p;
i=io:std.io;
i=os:std.os;
i=file:std.file;
i=str:std.str;
i=yaml:std.yaml;
f=back(y:\$str):\$str{<${CALL}};
f=main():i64{
  let s=mt file.read(os.getenv("C2750_IN")) {\$ok:s s;\$err:e ""};
  let from=os.getenv("C2750_MODE")=="json";
  let xs=str.split(s;"\x01");
  lp(let i=0;i<(xs.len as i64);i=i+1){
    let x=xs.get(i);
    if(from){
      io.println(mt yaml.fromjson(x) {\$ok:y back(y);\$err:e mt e {\$parse:m "from \(m)";\$type:m m;\$missing:m m;\$toolarge:m m}})
    }el{io.println(back(x))}
  };
  <0
};
TOKE
if ! tk_build "${TKC}" --allow-all --out p p.tk > p.log 2>&1; then
    fail "compile"; head -8 p.log | cut -c1-300 | sed 's/^/        /'
    echo "C2750: ${PASS} passed, ${FAIL} failed"; exit 1
fi

cat > cases.py <<'PY'
import sys
P = "parse yaml.tojson: cannot read this YAML: "
TWO = "a mapping with two keys of the same name at byte "
ok = lambda y, j: (y, "ok " + j)
no = lambda y, m: (y, P + m)
G = {
 "1 read": [
  ok("a:\n  b: 1\nc: []\n", '{"a":{"b":1},"c":[]}'),
  ok("a: 1 # note\nb: \"x\" # note\nc: 'y'\t# note\n", '{"a":1,"b":"x","c":"y"}'),
  ok("# top\n\na: x#y\n  # between\nb: http://h/p\n", '{"a":"x#y","b":"http://h/p"}'),
  ok("a:\n- 1\n- 2\nb: 3\n", '{"a":[1,2],"b":3}'),
  ok("- a: 1\n  b:\n    - x\n- - 1\n  - 2\n-\n  c: 3\n", '[{"a":1,"b":["x"]},[1,2],{"c":3}]'),
  ok("a: [1, \"x, y\", {b: c, \"d\":e}, []] # f\nz: {}\n", '{"a":[1,"x, y",{"b":"c","d":"e"},[]],"z":{}}'),
  ok("{a: , b: [1, ]}", '{"a":null,"b":[1]}'),
  ok("a:\nb: ~\nc: null\n-d: \"\"\n", '{"a":null,"b":null,"c":null,"-d":""}'),
  ok("a:\n  text of a\nb: two words\n", '{"a":"text of a","b":"two words"}'),
  ok("? a\n: 1\n? \"b c\" # n\n:\n  - 2\n", '{"a":1,"b c":[2]}'),
  ok("---\na: 1\n...\n# end\n", '{"a":1}'),
  ok("\ufeffa: 1\r\nb:\r\n  - 2\r\n", '{"a":1,"b":[2]}'),
  ok("just text", '"just text"'),
  ok("\"q\\x41\\u00e9\\n\\0\\ud83d\\ude00\"", '"qA\u00e9\\n\\u0000\U0001f600"'),
  ok("'it''s'", '"it\'s"'),
  ok("1: a\ntrue: b\na b : c\n", '{"1":"a","true":"b","a b":"c"}'),
  ok("a:b", '"a:b"'),
  ok("a: {a: 1}\nb: {a: 2}\nA: 3\n", '{"a":{"a":1},"b":{"a":2},"A":3}'),
 ],
 "2 core schema": [
  ok("[True, FALSE, Null, yes, tRUE, nULL]", '[true,false,null,"yes","tRUE","nULL"]'),
  ok("[+1, 007, -0, 0x1F, 0o17, 0b1, 1_000]", '[1,7,-0,31,15,"0b1","1_000"]'),
  ok("[.5, 1., -.5e3, 01.50, 1e5, 1e, ., -.]", '[0.5,1.0,-0.5e3,1.50,1e5,"1e",".","-."]'),
  ok("[1.2.3, 2001-12-14, 1:30, .Nan, -.nan]", '["1.2.3","2001-12-14","1:30",".Nan","-.nan"]'),
  ok("123456789012345678901234567890", "123456789012345678901234567890"),
 ],
 "3 refused": [
  no("", "no document at byte 0"),
  no("# only a comment\n", "no document at byte 17"),
  no("a: &x 1", "anchors are not supported at byte 3"),
  no("a: *x", "aliases are not supported at byte 3"),
  no("a: !!str 1", "tags are not supported at byte 3"),
  no("a: |\n  t\n", "block scalars are not supported at byte 3"),
  no("a: >-\n  t\n", "block scalars are not supported at byte 3"),
  no("<<: {a: 1}", "merge keys are not supported at byte 0"),
  no("%YAML 1.2\n---\na: 1\n", "directives are not supported at byte 0"),
  no("a: 1\n---\nb: 2\n", "more than one document at byte 5"),
  no("a: 1\n...\nb: 2\n", "text after the end of the document at byte 9"),
  no("--- a\n", "text on the line of a document marker at byte 0"),
  no("a: b: c", "a block collection on the line of its key at byte 3"),
  no("a: - b", "a block collection on the line of its key at byte 3"),
  no("a: one\n  two\n", "unexpected indentation at byte 9"),
  no("a:\n    b: 1\n  c: 2\n", "unexpected indentation at byte 14"),
  no("a: 1\nb\n", "expected 'key: value' at byte 5"),
  no("a\nb\n", "text after the document's value at byte 2"),
  no("- a\nb: 1\n", "text after the document's value at byte 4"),
  no("a:\n\t- b\n", "a tab in the indentation at byte 3"),
  no("a: \"x\ny\"", "a quoted scalar that does not end on its line at byte 3"),
  no("a: \"x\" y", "text after a value at byte 6"),
  no("a: \"\\q\"", "invalid escape at byte 4"),
  no("a: [1,\n  2]", "a flow collection that does not end on its line at byte 3"),
  no("[a: 1]", "expected ',' or ']' on the line of a flow sequence at byte 2"),
  no("{a:1}", "expected ': ' after a key in {...} at byte 4"),
  no("[1, , 2]", "a value cannot start with this character at byte 4"),
  no("[a]: 1", "text after a value at byte 3"),
  no("? [a]\n: 1\n", "a key must be a scalar on the line of its '?' at byte 2"),
  no("? a\nb: 1\n", "expected ': ' on the line after a '? ' key at byte 4"),
  no("a: @x", "a value cannot start with this character at byte 3"),
  no("a: .inf", "JSON has no infinity or NaN at byte 3"),
  no("a: .NaN", "JSON has no infinity or NaN at byte 3"),
  no("a: 0x1ffffffffffffffff", "an integer of more than 64 bits at byte 3"),
  no("a: \x02", "a control character at byte 3"),
  no("a: 1\na: 2\n", TWO + "5"),
  no("1: a\n\"1\": b\n", TWO + "5"),
  no("'a': 1\nb: 2\n? \"\\x61\"\n: 3\na: 4\n", TWO + "14"),
  no("[{b: 1, a: 2, b: 3}]", TWO + "14"),
  no("x:\n  - c: {}\n    d: 1\n    c:\n", TWO + "26"),
  no('"\\0": 1\n"\\0": 2\n', TWO + "8"),
 ],
}
g = [k for k in G if k[0] == sys.argv[1]][0]
if sys.argv[2] == "in":
    open("in.txt", "w", newline="", encoding="utf-8").write("\x01".join(y for y, _ in G[g]))
else:
    got = open("out.txt", newline="", encoding="utf-8").read().split("\n")
    for i, (y, w) in enumerate(G[g]):
        o = got[i] if i < len(got) else "(nothing)"
        print("PASS|%s|" % ascii(y) if o == w else "FAIL|%s|got %s, want %s" % (ascii(y), ascii(o), ascii(w)))
PY
for g in 1 2 3; do
    python3 cases.py $g in
    C2750_IN=in.txt tk_run ./p > out.txt 2> err.txt
    while IFS='|' read -r r y m; do
        if [ "$r" = PASS ]; then pass "$g $y"; else fail "$g $y: $m"; fi
    done < <(python3 cases.py $g check)
done

python3 - <<'PY'
import json, random
r = random.Random(127704)
def s(): return "".join(r.choice(list("ab :#-?[]{},\"'\\\n\t\u00e9~019.")) for _ in range(r.randint(0, 6)))
def g(d):
    k = r.random()
    if d == 0 or k < .3: return r.choice([None, True, False, 1, -2.5, s(), s(), s()])
    return [g(d-1) for _ in range(r.randint(0, 4))] if k < .65 else {s(): g(d-1) for _ in range(r.randint(0, 4))}
open("rt.txt", "w").write("\x01".join(json.dumps(g(5)) for _ in range(300)))
PY
C2750_MODE=json C2750_IN=rt.txt tk_run ./p > rt.out 2> err.txt
if msg="$(python3 - 2>&1 <<'PY'
import json, sys
a = open("rt.txt").read().split("\x01"); b = open("rt.out", encoding="utf-8").read().split("\n")
for x, y in zip(a, b):
    if y[:3] != "ok " or json.loads(y[3:]) != json.loads(x): sys.exit("%s -> %s" % (x[:200], y[:200]))
if len(b) < 300: sys.exit("%d results" % len(b))
PY
)"; then pass "4 300 nested documents round-trip"; else fail "4 round trip: ${msg}"; fi

python3 -c 'open("deep.txt","w").write("- "*255+"[]\x01"+"- "*256+"[]")'
got="$(C2750_IN=deep.txt tk_run ./p 2>&1)"
want="$(python3 -c 'print("ok "+"["*256+"]"*256)')
toolarge yaml.tojson: the YAML nests more than 256 levels deep"
if [ "${got}" = "${want}" ]; then pass "5 256 levels convert, 257 are \$toolarge"
else fail "5 depth limit: $(printf '%s' "${got}" | cut -c1-120)"; fi

# 7: the same name twice in one mapping
python3 - <<'PY'
ks = ["k%d" % (i * 7919 % 20000) for i in range(20000)]
y = "".join(k + ": 1\n" for k in ks)
open("dup.txt", "w").write("\x01".join([y, y + ks[0] + ": 2\n"]))
j = "{" + ",".join('"%s":1' % k for k in ks)
open("dupj.txt", "w").write("\x01".join([
    '{"a":1,"a":2}', '[{"b":{"a":1},"a":2,"\\u0061":3}]', '{"a/b":1,"a\\/b":2}',
    '{"\\ud83d\\ude00":1,"\U0001f600":2}', '{"a":{"a":1},"A":[{"a":1},{"a":2}]}', j + "}", j + ',"%s":2}' % ks[0]]))
PY
C2750_IN=dup.txt tk_run ./p > dup.out 2> err.txt
C2750_MODE=json C2750_IN=dupj.txt tk_run ./p > dupj.out 2>> err.txt
while IFS='|' read -r r m; do
    if [ "$r" = PASS ]; then pass "7 $m"; else fail "7 $m"; fi
done < <(python3 - <<'PY'
import json
def check(name, got, want): print(("PASS|%s" % name) if got == want else "FAIL|%s: got %s, want %s" % (name, ascii(got[:120]), ascii(want[:120])))
o = open("dup.out").read().split("\n"); y = open("dup.txt").read().split("\x01")
F = "from yaml.fromjson: YAML cannot hold an object with two members of the same name at byte "
j = open("dupj.txt", encoding="utf-8").read().split("\x01"); b = open("dupj.out").read().split("\n") + [""] * 7
check("20,000 distinct keys convert", str(o[0][:3] == "ok " and len(json.loads(o[0][3:]))), "20000")
check("a repeat after 20,000 keys", o[1] if len(o) > 1 else "", "parse yaml.tojson: cannot read this YAML: a mapping with two keys of the same name at byte %d" % len(y[0]))
for i, at in enumerate([7, 20, 9]): check("fromjson " + ascii(j[i]), b[i], F + str(at))
check("fromjson " + ascii(j[3]), b[3], F + "18")
check("fromjson: one name in several objects", b[4], "ok " + j[4])
check("fromjson: 20,000 distinct names", b[5], "ok " + j[5])
check("fromjson: a repeat after 20,000 names", b[6], F + str(len(j[5])))
PY
)

if python3 -c 'import yaml' 2>/dev/null; then
    cat > fz.py <<'PY'
import json, random, re, sys, yaml
r = random.Random(1277042)
class L(yaml.SafeLoader): pass
L.yaml_implicit_resolvers = {}
for t, rx in [("bool", r"^(?:true|True|TRUE|false|False|FALSE)$"), ("null", r"^(?:~|null|Null|NULL|)$"),
              ("int", r"^(?:[-+]?[0-9]+|0o[0-7]+|0x[0-9a-fA-F]+)$"),
              ("float", r"^[-+]?(\.[0-9]+|[0-9]+(\.[0-9]*)?)([eE][-+]?[0-9]+)?$")]:
    L.add_implicit_resolver("x:" + t, re.compile(rx), None)
sc = lambda f: lambda l, n: f(l.construct_scalar(n))
L.add_constructor("x:int", sc(lambda s: int(s, 0) if s[:2] in ("0x", "0o") else int(s)))
L.add_constructor("x:float", sc(float)); L.add_constructor("x:null", sc(lambda s: None))
L.add_constructor("x:bool", sc(lambda s: s.lower() == "true"))
def mp(l, n):
    if not all(isinstance(k, yaml.ScalarNode) for k, _ in n.value): raise yaml.YAMLError("key")
    if len({k.value for k, _ in n.value}) < len(n.value): raise yaml.YAMLError("two keys of the same name")
    return {k.value: l.construct_object(v, deep=True) for k, v in n.value}
L.add_constructor("tag:yaml.org,2002:map", mp)
at = ["a", "x y", "1", "007", "0x1F", ".5", "1.", "True", "~", "yes", "a:b", "a#b", "'q'", "'it''s'", '"d\\n # x"', "''", "[]",
      "{}", "[a, 1]", "[a, [b, {c: d}]]", '{a: 1, "b":2}', "{a: , b: 2}", "[1, ]", "{a:1}", "[a: 1]", "|", "-", "- a", "-a",
      "?a", ": a", "a: b", '"x" y', '"x"#c', "[a] b", "[a", "it's", "a, b", "a]", "- - a", "- a: 1", "['a,b', \"c]\"]",
      "[-]", "[-1]", "[#x]", "? a", ": b", '"k":v', "'k' : v", "{a: 1}: b", "...", "---"]
ks = ["a", "b", '"k"', "'k'", "x y"]
def line():
    s = " " * r.choice([0, 0, 0, 1, 2, 2, 2, 4]) + "- " * r.choice([0, 0, 0, 1, 1, 2]) + r.choice(["", "", "", "", "? ", ": "])
    m = r.random()
    s += r.choice(ks) + ":" if m < .25 else r.choice(ks) + ": " + r.choice(at) if m < .65 else r.choice(["", "# n"]) if m < .7 else r.choice(at)
    return s + (r.choice([" # c", "  ", " #", "#x"]) if r.random() < .15 else "")
if sys.argv[1] == "in":
    docs = ["\n".join(line() for _ in range(r.choice([1, 2, 2, 3, 4, 5]))) + r.choice(["", "\n"]) for _ in range(6000)]
    open("fz.txt", "w").write("\x01".join(docs)); sys.exit()
n = 0
for d, o in zip(open("fz.txt").read().split("\x01"), open("fz.out").read().split("\n")):
    if o[:3] != "ok ": continue
    n += 1
    try: want = yaml.load(d, L)
    except yaml.YAMLError as e: sys.exit("%r -> %s, which PyYAML refuses" % (d, o))
    if repr(json.loads(o[3:])) != repr(want): sys.exit("%r -> %s, PyYAML: %r" % (d, o, want))
if n < 500: sys.exit("only %d texts accepted" % n)
print(n)
PY
    python3 fz.py in; C2750_IN=fz.txt tk_run ./p > fz.out 2> err.txt
    if msg="$(python3 fz.py check 2>&1)"; then pass "6 PyYAML agrees on the ${msg} of 6,000 random texts that convert"
    else fail "6 ${msg}"; fi
else
    echo "  SKIP: 6 PyYAML not installed (the independent reader)"
fi
echo "------------------------------------------------------------------"
echo "C2750: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
