#!/usr/bin/env bash
# C2351_std_err_sum_match_coverage.sh -- a match on the error SUM of a
# fallible call must cover every variant, exactly as a match on a user sum
# must: E4010, no `fix` (story 127.581).
#
# THE DEFECT.  A user `t=` sum missing a variant was E4010, but
#   mt file.read(p){$ok:v "ok";$err:e mt e {$notfound:m "NF"}}
#   mt toon.dec(""){$ok:v "ok";$err:e mt e {$parse:m m;$type:m m}}
# checked clean: the `$err:e` binding was untyped, so the coverage judgement
# never saw the sum's variants.  At run time an unlisted variant took the
# match's LAST arm (llvm.c's tag chain made it the default), so adding a
# variant to any std error sum silently misrouted every old match.  The same
# hole held for a local `T!$e` function's error sum, the flat form
# (`{$ok:v ..;$parse:m ..}`, 127.231) and a parameter annotated with a std sum
# (`e:$fileerr`).  design.md: `mt` is exhaustive pattern matching on sum
# types and error results.
#
# NOW: each of those is judged over the sum's variants -- E4010 "non-exhaustive
# match: missing variant(s) ...", no `fix` (errors.md: absent; what each arm
# should do is not decidable).  A user sum's E4010 dropped its prose `fix`
# ("add the missing match arm(s)") to agree.  The grammar has no wildcard /
# catch-all arm (grammar.ebnf MatchArm = TypeExpr ':' IDENT Expr): the
# whole-error-side catch-all is an `$err:e` arm that does not match on `e`,
# which stays valid.
#
# The complete-match cases build their arm list from the .tki itself, so a
# variant added later keeps them complete.
#
# Negative control: TKC=<main 0c36c323's toke> -- cases 1-6 red (rc=0, no
# diagnostic), 7 red (fix=1); 7b and 8-12 green on both.
#
# Story: 127.581

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"   # 127.559: hang guards, not load limits
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT

# arms <module> <sum> <body> -- every variant of std <module>'s <sum>, as
# `$v:m <body>` arms joined by ';', read from stdlib/<module>.tki.
arms() {
    python3 - "${REPO_ROOT}/stdlib/$1.tki" "$2" "$3" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
for e in d["exports"]:
    if e.get("kind") == "type" and e.get("name") == sys.argv[2]:
        print(";".join("%s:m %s" % (f["name"], sys.argv[3]) for f in e["fields"]))
        break
PY
}

# chk <src> -- "rc=<rc> <line>:<code>... fix=<0|1>"
chk() {
    printf '%s\n' "$1" > "${WORK}/c.tk"
    local out rc
    out="$("${TKC}" --check "${WORK}/c.tk" 2>&1)"; rc=$?
    printf '%s\n' "$out" > "${WORK}/c.out"
    local cs; cs="$(printf '%s\n' "$out" | grep -o '"error_code":"[A-Z0-9]*".*"line":[0-9]*' \
      | sed -E 's/"error_code":"([A-Z0-9]*)".*"line":([0-9]*)/\2:\1/' | tr '\n' ' ')"
    local fx=0; printf '%s' "$out" | grep -q '"fix"' && fx=1
    echo "rc=${rc} ${cs}fix=${fx}"
}
# the last chk's diagnostics name variant $1 as missing (1) or not (0)
names_missing() { grep -c "missing variant(s).*'$1'" "${WORK}/c.out"; }
# the last chk's first diagnostic is schema JSON with the E4010 fields, no fix
schema_ok() {
    python3 - "${WORK}/c.out" <<'PY'
import json, sys
line = open(sys.argv[1]).readline()
try:
    j = json.loads(line)
except Exception:
    print("not-json"); sys.exit()
ok = (j.get("schema_version") == "1.0" and j.get("error_code") == "E4010"
      and j.get("severity") == "error" and j.get("stage") == "type_check"
      and "fix" not in j and isinstance(j.get("pos"), dict))
print("schema-ok" if ok else "schema-bad")
PY
}

expect "1 file.read: \$err:e mt e with one of fileerr's arms is E4010, no fix" \
  "$(chk 'm=a;i=file:std.file;
f=g(p:str):str{<mt file.read(p){$ok:v "ok";$err:e mt e {$notfound:m "NF"}}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"
expect "1b the diagnostic is schema JSON with no fix field" "$(schema_ok)" "schema-ok"
expect "1c it names the missing variants" "$(names_missing permission)" "1"

expect "2 toon.dec: \$parse/\$type only is E4010 naming \$missing" \
  "$(chk 'm=a;i=toon:std.toon;
f=g():str{<mt toon.dec(""){$ok:v "ok";$err:e mt e {$parse:m m;$type:m m}}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"
expect "2b names 'missing'" "$(names_missing missing)" "1"

expect "3 a local T!\$e function's error sum is judged" \
  "$(chk 'm=a;t=$myerr{$a:str;$b:str;$c:str};
f=h(x:i64):i64!$myerr{if(x>0){<x};<$myerr{$a:"x"}};
f=g():str{<mt h(1){$ok:v "ok";$err:e mt e {$a:m m;$b:m m}}};
f=main():i64{<0};')" "rc=1 3:E4010 fix=0"

expect "4 the flat form (\$ok beside the error's variants) is judged" \
  "$(chk 'm=a;i=json:std.json;
f=g(s:str):i64{<mt json.dec(s){$ok:v 0;$parse:m 1;$type:m 2}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"

expect "5 a parameter annotated with a std sum is judged" \
  "$(chk 'm=a;i=file:std.file;
f=h(e:$fileerr):str{<mt e {$notfound:m m;$io:m m}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"

expect "6 a let-bound result's \$err binding is judged" \
  "$(chk 'm=a;i=toon:std.toon;
f=k():str{let r=toon.dec("");<mt r {$ok:v "ok";$err:e mt e {$parse:m m}}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"

expect "7 a user sum missing a variant: E4010 as before, now with no fix" \
  "$(chk 'm=a;t=$sh{$ci:i64;$sq:i64;$tr:i64};
f=g(s:$sh):i64{<mt s {$ci:v v;$sq:v v}};
f=main():i64{<0};')" "rc=1 2:E4010 fix=0"
expect "7b names 'tr'" "$(names_missing tr)" "1"

FA="$(arms file fileerr '"x"')"
expect "8 control: a complete fileerr match checks clean" \
  "$(chk "m=a;i=file:std.file;
f=g(p:str):str{<mt file.read(p){\$ok:v \"ok\";\$err:e mt e {${FA}}}};
f=main():i64{<0};")" "rc=0 fix=0"

TA="$(arms toon toonerr 'm')"
expect "9 control: a complete toonerr match checks clean" \
  "$(chk "m=a;i=toon:std.toon;
f=g():str{<mt toon.dec(\"\"){\$ok:v \"ok\";\$err:e mt e {${TA}}}};
f=main():i64{<0};")" "rc=0 fix=0"

expect "10 control: an \$err arm that does not match on e covers the error side" \
  "$(chk 'm=a;i=file:std.file;i=toon:std.toon;
f=g(p:str):str{<mt file.read(p){$ok:v v;$err:e "failed"}};
f=k():str{<mt toon.dec(""){$ok:v "ok";$err:e "bad"}};
f=main():i64{<0};')" "rc=0 fix=0"

expect "11 control: a complete user sum match checks clean" \
  "$(chk 'm=a;t=$sh{$ci:i64;$sq:i64;$tr:i64};
f=g(s:$sh):i64{<mt s {$ci:v v;$sq:v v;$tr:v v}};
f=main():i64{<0};')" "rc=0 fix=0"

# 12: the complete match runs and takes the right arm.
FB="$(python3 - "${REPO_ROOT}/stdlib/file.tki" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
for e in d["exports"]:
    if e.get("kind") == "type" and e.get("name") == "fileerr":
        print(";".join('%s:m "%s"' % (f["name"], f["name"][1:]) for f in e["fields"]))
PY
)"
printf '%s\n' "m=a;i=io:std.io;i=file:std.file;
f=main():i64{io.println(mt file.read(\"/nonexistent-c2351/x\"){\$ok:v \"ok\";\$err:e mt e {${FB}}});<0};" > "${WORK}/r.tk"
if tk_build "${TKC}" --allow-all "${WORK}/r.tk" -o "${WORK}/r" >/dev/null 2>&1; then
    expect "12 a complete fileerr match takes the \$notfound arm" "$(tk_run "${WORK}/r" 2>&1 | tr '\n' ' ')" "notfound "
else
    expect "12 a complete fileerr match builds" "build-failed" "built"
fi

echo "C2351: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
