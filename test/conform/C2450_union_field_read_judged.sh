#!/usr/bin/env bash
# C2450_union_field_read_judged.sh — a field read or a subscript of an error
# union `T!E` is E4031 (story 127.602).
#
# THE DEFECT.  127.323 judged a `T!E` value read as its `T` in every value
# position but one: the BASE of a field read or a subscript.  So
#     let y=yaml.fromjson(s); io.println("\(y.len)")
# passed --check and printed `0` when the conversion was refused (127.577's
# 60 KB input), and the same held for a user `T!E` (`let y=g(); y.len`), a
# std call in place (`yaml.fromjson(s).len`), a struct field (`y.x` on a
# `$pt!$e`), the receiver slice (`let d=c.slice(1;3); d.len`), toon.tojson
# (127.546) and a subscript of a std union (`let ks=json.keys(o);
# ks.get(0)`).  A wrong value with no diagnostic is a silent wrong answer.
#
# NOW: E4031 through union_value_use, the 127.323 message, naming the access
# ("the field read '.len'", "the subscript"), `expected` = T and `got` =
# `T!$E`, no `fix` (register 1.1: `mt`, `!` and `getor` are all repairs).
# One root cause, one diagnostic: the access is then typed on T.  A user
# `T!E` subscript already drew E4031 ("cannot index into '@(i64)!$e'"); it
# now says what to do about it.
#
# Not judged here (story 127.610): a MAP LOOKUP as the base
# (`m.get(k).len`, `let v=m.get(k); v.len`) — case 11 pins that it is
# unchanged, so 127.610 must flip it.  Not judged either (spec 5.1): a
# union as the receiver of a method call (`y.upper()`).
#
# Negative control: TKC=<integrate/wave-ee-1223 36fc3cac's toke> -- cases
# 1-9 fail (12 of 17: each checks clean, rc 0, and 5a says only "cannot
# index into"); 10-13 pass (5 of 17).
#
# Story: 127.602
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

# diag FILE: "<rc> <n errors> <code> <expected> <got> <fix?> <access>" of the
# --check run, from the first diagnostic.
diag() {
    "${TKC}" --check "$1" > d.json 2>&1; local rc=$?
    python3 - "$rc" <<'PY'
import json, re, sys
rc = sys.argv[1]
ds = []
for l in open("d.json"):
    try: ds.append(json.loads(l))
    except ValueError: pass
errs = [d for d in ds if d.get("severity") == "error"]
if not errs: print(rc, 0); sys.exit()
d = errs[0]
m = re.search(r"-- (.*?) reads the value", d.get("message", ""))
print(rc, len(errs), d.get("error_code"), d.get("expected"), d.get("got"),
      "fix" if "fix" in d else "nofix", m.group(1) if m else "-")
PY
}

UE='m=p;
i=io:std.io;
t=$e{$x:$str};
t=$pt{x:i64};
f=g():$str!$e{<"abc"};
f=ga():@(i64)!$e{<@(1;2)};
f=gp():$pt!$e{<$pt{x:7}};'

# 1. the reported shape, user T!E (~/tk/tmpwork/Z300/pu.tk)
cat > u1.tk <<EOF
${UE}
f=main():i64{
  let y=g();
  io.println("\(y.len)");
  <0
};
EOF
expect "1 let-bound user T!E .len is E4031, one diagnostic, no fix" \
    "$(diag u1.tk)" "1 1 E4031 str str!\$e nofix the field read '.len'"

# 2. the reported shape, yaml.fromjson (~/tk/tmpwork/Z300/pold.tk)
cat > y1.tk <<'EOF'
m=p;
i=io:std.io;
i=yaml:std.yaml;
f=main():i64{
  let y=yaml.fromjson("[1,2]");
  io.println("out=\(y.len)");
  <0
};
EOF
expect "2 let-bound yaml.fromjson .len is E4031 (got str!\$yamlerr)" \
    "$(diag y1.tk)" "1 1 E4031 str str!\$yamlerr nofix the field read '.len'"

# 3. in place: a user call and a std call as the base
cat > u2.tk <<EOF
${UE}
f=main():i64{
  io.println("\(g().len)");
  <0
};
EOF
expect "3a in-place user call g().len is E4031" \
    "$(diag u2.tk)" "1 1 E4031 str str!\$e nofix the field read '.len'"
cat > y2.tk <<'EOF'
m=p;
i=io:std.io;
i=yaml:std.yaml;
f=main():i64{
  let n=yaml.fromjson("[1]").len;
  io.println("\(n)");
  <0
};
EOF
expect "3b in-place yaml.fromjson(..).len is E4031" \
    "$(diag y2.tk)" "1 1 E4031 str str!\$yamlerr nofix the field read '.len'"

# 4. a struct field of a user T!E
cat > u3.tk <<EOF
${UE}
f=main():i64{
  let p=gp();
  <p.x
};
EOF
expect "4 struct field p.x of \$pt!\$e is E4031" \
    "$(diag u3.tk)" "1 1 E4031 pt pt!\$e nofix the field read '.x'"

# 5. subscripts: a user array union (was 'cannot index into') and a std one
cat > u4.tk <<EOF
${UE}
f=main():i64{
  let a=ga();
  <a.get(0)
};
EOF
expect "5a subscript of @(i64)!\$e is E4031 with the union message" \
    "$(diag u4.tk)" "1 1 E4031 @(i64) @(i64)!\$e nofix the subscript"
cat > j1.tk <<'EOF'
m=p;
i=io:std.io;
i=json:std.json;
f=g():i64!$jsonerr{
  let o=json.dec("{\"a\":1}")!$jsonerr;
  let ks=json.keys(o);
  io.println("\(ks.get(0))");
  <0
};
f=main():i64{<mt g(){$ok:v v;$err:e 1}};
EOF
expect "5b subscript of a let-bound json.keys (@(str)!\$jsonerr) is E4031" \
    "$(diag j1.tk)" "1 1 E4031 @(str) @(str)!\$jsonerr nofix the subscript"

# 6. the receiver slice spelling (127.462 union) read through a let
cat > s1.tk <<'EOF'
m=p;
i=io:std.io;
f=main():i64{
  let c="abcdef";
  let d=c.slice(1;3);
  io.println("\(d.len)");
  <0
};
EOF
expect "6 let d=c.slice(..); d.len is E4031 (str!\$sliceerr)" \
    "$(diag s1.tk)" "1 1 E4031 str str!\$sliceerr nofix the field read '.len'"

# 7. toon.tojson (127.546 named it)
cat > t1.tk <<'EOF'
m=p;
i=io:std.io;
i=toon:std.toon;
f=main():i64{
  let j=toon.tojson("a: 1");
  io.println("\(j.len)");
  <0
};
EOF
expect "7 let-bound toon.tojson .len is E4031 (str!\$toonerr)" \
    "$(diag t1.tk)" "1 1 E4031 str str!\$toonerr nofix the field read '.len'"

# 8. the array .len of a user union, and the build refuses it too
cat > u5.tk <<EOF
${UE}
f=main():i64{
  let a=ga();
  io.println("\(a.len)");
  <0
};
EOF
expect "8a .len of @(i64)!\$e is E4031" \
    "$(diag u5.tk)" "1 1 E4031 @(i64) @(i64)!\$e nofix the field read '.len'"
rm -f b; "${TKC}" --out b u5.tk >/dev/null 2>&1; brc=$?
expect "8b the build refuses it as well (no binary)" \
    "$([ "${brc}" -ne 0 ] && [ ! -e b ] && echo refused || echo "built rc=${brc}")" "refused"

# 9. a union field read nested in a larger expression: one diagnostic
cat > u6.tk <<EOF
${UE}
f=main():i64{
  let y=g();
  let n=y.len+g().len;
  io.println("\(n)");
  <0
};
EOF
"${TKC}" --check u6.tk > d6.json 2>&1
expect "9 two union bases in one expression: two E4031, one per base" \
    "$(grep -c '"error_code":"E4031"' d6.json | tr -d ' ')" "2"

# 10. the repairs check clean and give the right answers at run time
cat > ok.tk <<EOF
${UE}
f=h():i64!\$e{let y=g()!\$e; <y.len as i64};
f=main():i64{
  let y=g();
  let n=mt y {\$ok:v v.len;\$err:e 0 as u64};
  let p=mt gp() {\$ok:v v.x;\$err:e 0-1};
  let a=mt ga() {\$ok:v v.get(1);\$err:e 0-1};
  let k=mt h() {\$ok:v v;\$err:e 0-1};
  io.println("\(n) \(p) \(a) \(k)");
  <0
};
EOF
expect "10a mt / ! repairs check clean" "$(diag ok.tk)" "0 0"
rm -f b; "${TKC}" --out b ok.tk >/dev/null 2>&1
expect "10b and read the values (3 7 2 3)" "$(./b 2>&1)" "3 7 2 3"

# 11. NOT YET JUDGED (story 127.610): a map lookup as the base.  127.610
# flips this case to E4031.
cat > m1.tk <<'EOF'
m=p;
i=io:std.io;
f=main():i64{
  let m=@("a":"bc");
  let v=m.get("a");
  io.println("\(m.get("a").len) \(v.len)");
  <0
};
EOF
expect "11 map-lookup base unchanged (127.610 owns it)" "$(diag m1.tk)" "0 0"

# 12. a method call on a union receiver is not a field read (spec 5.1 lists
# it as not judged): unchanged by this story
cat > r1.tk <<EOF
${UE}
f=main():i64{
  let y=g();
  io.println(y.upper());
  <0
};
EOF
"${TKC}" --check r1.tk > d12.json 2>&1
expect "12 method receiver y.upper() is not judged as a field read" \
    "$(grep -c 'the field read' d12.json | tr -d ' ')" "0"

# 13. a plain T value's field read is untouched
cat > p1.tk <<'EOF'
m=p;
i=io:std.io;
t=$pt{x:i64};
f=main():i64{
  let p=$pt{x:4};
  let s="abc";
  let a=@(1;2;3);
  io.println("\(p.x) \(s.len) \(a.len) \(a.get(2))");
  <0
};
EOF
expect "13 a plain struct / str / array access checks clean" "$(diag p1.tk)" "0 0"

echo "----"
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
