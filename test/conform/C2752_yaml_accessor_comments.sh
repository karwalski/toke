#!/usr/bin/env bash
# C2752_yaml_accessor_comments.sh -- the std.yaml accessors do not read a
# trailing comment as part of the value (story 127.704).
#
# THE DEFECT.  find_yaml_key's "strip optional trailing comment" stripped only
# blanks: yaml.str of `a: x # note` was "x # note", of `b: "x" # note` the text
# with its quotes, yaml.bool of `c: true # on` was $type, `d: # list` before a
# block hid the block, and yaml.arr kept an item's comment.
#
# A '#' starts a comment only after a blank and outside quotes.
#
# Negative control: C2752_STDLIB=<tree at 1617a97a>/src/stdlib -> 1, 2, 3, 5
# and 6 fail; 4 (no comment there) passes.
#
# Story: 127.704
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${C2752_STDLIB:-${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}}"
PASS=0; FAIL=0
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2752_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/p.tk" <<'EOF'
m=p;i=io:std.io;i=yaml:std.yaml;
f=s(y:$yamlval;k:$str):$str{<mt yaml.str(y;k) {$ok:s s;$err:e "ERR"}};
f=main():i64{
  let y=mt yaml.dec("a: x y # note\nb: \"x # y\" # note\nc: true # on\nd: # list\n  - p # first\n  - \"q # r\"\t# second\n  - # none\n  - s#t\ne: x#y\nf: 'it''s # in'\ng: [\"a # b\", c] # flow\nh: http://h/#top\n") {$ok:v v;$err:e yaml.empty()};
  io.println("1 [\(s(y;"a"))]");
  io.println("2 [\(s(y;"b"))]");
  let c=mt yaml.bool(y;"c") {$ok:b b;$err:e false};
  io.println("3 [\(c)]");
  io.println("4 [\(s(y;"e"))][\(s(y;"f"))][\(s(y;"h"))]");
  let d=mt yaml.arr(y;"d") {$ok:a a;$err:e @()};
  io.print("5 ");
  lp(let i=0;i<(d.len as i64);i=i+1){io.print("[\(d.get(i).raw)]")};
  io.println("");
  io.println("6 [\(s(y;"g"))]");
  <0
};
EOF
if ! "${TKC}" --allow-all "${WORK}/p.tk" --out "${WORK}/p" > "${WORK}/p.log" 2>&1; then
    echo "BUILD-FAILED"; head -c 600 "${WORK}/p.log"; echo; echo "C2752: 0 passed, 6 failed"; exit 1
fi
"${WORK}/p" > "${WORK}/out" 2>&1
while IFS= read -r want; do
    n="${want%% *}"
    if grep -qxF -- "${want}" "${WORK}/out"; then echo "PASS ${want}"; PASS=$((PASS + 1))
    else echo "FAIL ${n}: want ${want}"; echo "        got  $(grep "^${n} " "${WORK}/out")"; FAIL=$((FAIL + 1)); fi
done <<'EOF'
1 [x y]
2 [x # y]
3 [true]
4 [x#y][it's # in][http://h/#top]
5 [p][q # r][][s#t]
6 [["a # b", c]]
EOF
echo "C2752: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
