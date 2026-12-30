#!/usr/bin/env bash
# C2795_yaml_accessors_read_structure.sh -- the std.yaml accessors read the document's
# structure, not its lines (story 127.737).
#
# THE DEFECT.  They looked for a line starting with the key at any indentation
# and converted a prefix of its value: `port` could be another mapping's key,
# `12abc` was the i64 12, "42" was 42, `a: |` the text `|`, a nested sequence
# was flattened, and `[1, 2]` had no elements.  All of them silently.
#
# THE FIX.  yaml.dec and the accessors use yaml.tojson's parser.  What it
# refuses they refuse, with the byte offset; a value of another kind is $type.
#
# Negative control: C2795_STDLIB=<tree before 127.737>/src/stdlib.
#
# Story: 127.737
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${C2795_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_yacc_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=p;i=io:std.io;i=yaml:std.yaml;i=str:std.str;
f=why(e:$yamlerr):$str{<mt e {$parse:m "P \(m)";$type:m "T \(m)";$missing:m "M \(m)";$toolarge:m "L \(m)"}};
f=d(t:$str):$yamlval{<mt yaml.dec(t) {$ok:v v;$err:e yaml.empty()}};
f=s(t:$str;k:$str):$str{<mt yaml.str(d(t);k) {$ok:v v;$err:e why(e)}};
f=n(t:$str;k:$str):$str{<mt yaml.i64(d(t);k) {$ok:v "\(v)";$err:e why(e)}};
f=x(t:$str;k:$str):$str{<mt yaml.f64(d(t);k) {$ok:v "\(v)";$err:e why(e)}};
f=b(t:$str;k:$str):$str{<mt yaml.bool(d(t);k) {$ok:v "\(v)";$err:e why(e)}};
f=a(t:$str;k:$str):$str{
  let l=mt yaml.arr(d(t);k) {$ok:v v;$err:e @()};
  let o=mut."\(l.len)";
  lp(let i=0;i<(l.len as i64);i=i+1){o="\(o)[\(l.get(i).raw)]"};
  <str.replace(o;"\n";"~")
};
f=ae(t:$str;k:$str):$str{<mt yaml.arr(d(t);k) {$ok:v "ok \(v.len)";$err:e why(e)}};
f=dec(t:$str):$str{<mt yaml.dec(t) {$ok:v "ok";$err:e why(e)}};
f=main():i64{
  io.println("1 \(s("a:\n  port: 1\nport: 2\n";"port"))");
  io.println("2 \(s("a:\n  port: 1\n";"port"))");
  io.println("3 \(n("a: 12abc";"a")) / \(n("a: 1.9";"a")) / \(n("a: \"42\"";"a")) / \(n("a: 9223372036854775808";"a"))");
  io.println("4 \(n("a: 0x1F";"a")) \(n("a: -9223372036854775808";"a")) \(n("a: 0o17";"a")) \(n("a: +5";"a")) \(n("a: 007";"a"))");
  io.println("5 \(x("a: 2";"a")) \(x("a: 1.5e2";"a")) \(x("a: .5";"a")) / \(x("a: 1.5x";"a")) / \(x("a: 1e999";"a"))");
  io.println("6 \(b("a: yes";"a")) \(b("a: False";"a")) / \(b("a: \"true\"";"a"))");
  io.println("7 \(dec("a: |\n  x\n")) / \(dec("a: &z 1"))");
  io.println("8 \(a("xs:\n  - - 1\n    - 2\n  - 3\n";"xs"))");
  io.println("9 \(a("xs: [1, \"a, b\", {c: 2}]";"xs"))");
  io.println("10 \(a("xs:\n- 1\n- 2\ny: 3\n";"xs"))");
  io.println("11 \(ae("xs: 5";"xs")) / \(ae("xs:";"xs")) / \(ae("xs: []";"xs"))");
  io.println("12 \(n(s("a:\n  b:\n    c: 7\nc: 1\n";"a");"c")) \(n(s(s("a:\n  b:\n    c: 7\nc: 1\n";"a");"b");"c"))");
  let rows=mt yaml.arr(d("u:\n  - id: 1\n    t: [p]\n  - {id: 2}\n");"u") {$ok:v v;$err:e @()};
  io.println("13 \(rows.len) \(n(rows.get(0).raw;"id")) \(a(rows.get(0).raw;"t")) \(n(rows.get(1).raw;"id"))");
  io.println("14 \(s("{a: 1, b: x y}";"b")) \(s("- a: 1";"a")) / \(s("a: 1 # c\nb:\n";"b"))|");
  io.println("15 \(dec("a: 1\na: 2\n")) / \(dec("hello")) / \(dec("# only\n"))");
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" --out "${WORK}/p" > "${WORK}/p.log" 2>&1; then
    echo "BUILD-FAILED"; head -c 900 "${WORK}/p.log"; echo; echo "C2795: 0 passed, 15 failed"; exit 1
fi
"${WORK}/p" > "${WORK}/out" 2>&1
while IFS= read -r want; do
    n="${want%% *}"
    if grep -qxF -- "${want}" "${WORK}/out"; then echo "PASS ${want}"; PASS=$((PASS + 1))
    else echo "FAIL ${n}: want ${want}"; echo "        got  $(grep "^${n} " "${WORK}/out")"; FAIL=$((FAIL + 1)); fi
done <<'EOF'
1 2
2 M yaml.str: missing key: port
3 T yaml.i64: not an i64: a / T yaml.i64: not an i64: a / T yaml.i64: not an i64: a / T yaml.i64: not an i64: a
4 31 -9223372036854775808 15 5 7
5 2 150 0.5 / T yaml.f64: not an f64: a / T yaml.f64: not an f64: a
6 true false / T yaml.bool: not a bool: a
7 P yaml.dec: cannot read this YAML: block scalars are not supported at byte 3 / P yaml.dec: cannot read this YAML: anchors are not supported at byte 3
8 2[    - 1~    - 2~][3]
9 3[1][a, b][{c: 2}]
10 2[1][2]
11 T yaml.arr: not a sequence: xs / T yaml.arr: not a sequence: xs / ok 0
12 M yaml.i64: missing key: c 7
13 2 1 1[p] 2
14 x y M yaml.str: missing key: a / |
15 P yaml.dec: cannot read this YAML: a mapping with two keys of the same name at byte 5 / ok / P yaml.dec: cannot read this YAML: no document at byte 7
EOF
echo "C2795: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
