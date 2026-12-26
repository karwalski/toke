#!/usr/bin/env bash
# C2783_toml_values_unchanged.sh — what std.toml reads from valid documents
# (story 127.743).
#
# Block A is the behaviour the parser change had to keep, value by value: the
# order of toml.keys (values, arrays, tables), i64 limits and bases, floats to
# the last bit, inf and nan, nested, empty and mixed arrays, dotted and quoted
# keys, inline tables, [[tables]], CRLF, line-ending backslashes, and dates,
# which no accessor reads.  It passes on 613fa47e too (TKC=<that tkc>).
#
# Block B is valid input the previous parser refused or could not read:
# lowercase \u digits, a byte order mark, \n in a quoted key, two date-like
# parts in a dotted key, subnormal floats, toml.f64 of a hex integer, and the TOML
# 1.1 forms.  Negative control: every B case fails on 613fa47e.
#
# Story: 127.743
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_toml_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cat > "${WORK}/a.toml" <<'EOT'
max = 9223372036854775807
min = -9_223_372_036_854_775_808
hex = 0xDEAD_beef
oct = 0o755
bin = 0b1101
f = 3.141592653589793
big = 1.7976931348623157e308
e = -2E-2
i = -inf
n = nan
one = 9007199254740993
nested = [[1, 2], []]
mixed = [1, "a"]
esc = "t\tq\"b\\u\u0041\U0001F600"
lit = 'c:\dir'
ml = """
a \
   b
c"""
when = 1979-05-27T07:32:00Z
empty = []
a.b."c.d" = 1
"" = "none"
inl = {x = 1, y.z = "deep"}
last = true
[[t]]
v = 1
[[t]]
v = 2
[t.sub]
w = 3
EOT
cat > "${WORK}/a.tk" <<'EOT'
m=main;i=io:std.io;i=toml:std.toml;i=s:std.str;
f=join(a:@$str):$str{ let out=mut.""; lp(let i=0;i<a.len;i=i+1){ out=s.concat(out; s.concat(a.get(i); ",")) }; <out };
f=n(c:$tomlval;k:$str):$str{ <mt toml.i64(c;k){$ok:v s.fromint(v);$err:e e.msg} };
f=d(c:$tomlval;k:$str):$str{ <mt toml.f64(c;k){$ok:v s.fromfloat(v);$err:e e.msg} };
f=same(c:$tomlval;k:$str;w:f64):bool{ let v=mt toml.f64(c;k){$ok:v v;$err:e 0.0};<v==w };
f=t(c:$tomlval;k:$str):$str{ <mt toml.str(c;k){$ok:v v;$err:e e.msg} };
f=main():i64{
  let c=mt toml.loadfile("a.toml"){$ok:v v;$err:e <1};
  io.println(join(toml.keys(c)));
  io.println("\(n(c;"max")) \(n(c;"min")) \(n(c;"hex")) \(n(c;"oct")) \(n(c;"bin"))");
  io.println("\(d(c;"f")) \(d(c;"e")) \(d(c;"i")) \(d(c;"n"))");
  let big=mt s.tofloat("1.7976931348623157e308"){$ok:v v;$err:e 0.0};
  if(same(c;"big";big)){io.println("big exact")};
  if(same(c;"one";9007199254740992.0)){io.println("one nearest")};
  if(same(c;"f";3.141592653589793)){io.println("f exact")};
  io.println(n(c;"f"));
  io.println(mt toml.i64arr(c;"nested"){$ok:v "ok";$err:e e.msg});
  io.println(mt toml.i64arr(c;"mixed"){$ok:v "ok";$err:e e.msg});
  io.println(t(c;"esc"));
  io.println(t(c;"lit"));
  io.println(t(c;"ml"));
  io.println(t(c;"when"));
  io.println(mt toml.strarr(c;"empty"){$ok:v "len \(v.len)";$err:e e.msg});
  let a=mt toml.section(c;"a"){$ok:v v;$err:e <2};
  let b=mt toml.section(a;"b"){$ok:v v;$err:e <3};
  io.println(n(b;"c.d"));
  io.println(t(c;""));
  let y=mt toml.section(c;"inl"){$ok:v v;$err:e <4};
  let z=mt toml.section(y;"y"){$ok:v v;$err:e <5};
  io.println(t(z;"z"));
  let ts=mt toml.sectionarr(c;"t"){$ok:v v;$err:e <6};
  let sub=mt toml.section(ts.get(1);"sub"){$ok:v v;$err:e <7};
  io.println("\(n(ts.get(0);"v")) \(n(ts.get(1);"v")) \(n(sub;"w"))");
  io.println(t(ts.get(0);"sub"));
  <0
};
EOT
cat > "${WORK}/a.want" <<'EOT'
max,min,hex,oct,bin,f,big,e,i,n,one,esc,lit,ml,when,,last,nested,mixed,empty,t,a,inl,
9223372036854775807 -9223372036854775808 3735928559 493 13
3.14159 -0.02 -inf nan
big exact
one nearest
f exact
key is not an integer
array element 0 is not an integer
array element 1 is not an integer
t	q"b\uA😀
c:\dir
a b
c
key is not a string
len 0
1
none
deep
1 2 3
key not found
EOT
awk '{printf "%s\r\n", $0}' "${WORK}/a.toml" > "${WORK}/crlf.toml"
for O in 0 2; do
    if ! "${TKC}" "${WORK}/a.tk" -O${O} --out "${WORK}/a${O}" > "${WORK}/log" 2>&1; then
        echo "FAIL A build -O${O}"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1)); continue
    fi
    (cd "${WORK}" && "./a${O}" --allow-read > "a${O}.out" 2>&1)
    expect "A values (-O${O})" "$(diff "${WORK}/a.want" "${WORK}/a${O}.out")" ""
    mkdir -p "${WORK}/c" && cp "${WORK}/crlf.toml" "${WORK}/c/a.toml"
    (cd "${WORK}/c" && "../a${O}" --allow-read 2>&1 | tr -d '\r' > "../c${O}.out")
    expect "A values, CRLF (-O${O})" "$(diff "${WORK}/a.want" "${WORK}/c${O}.out")" ""
done

cat > "${WORK}/b.tk" <<'EOT'
m=main;i=io:std.io;i=toml:std.toml;i=args:std.args;i=s:std.str;
f=main():i64{
  let p=mt args.get(1){$ok:v v;$err:e <2};
  let c=mt toml.loadfile(p){$ok:v v;$err:e <1};
  let ks=toml.keys(c);
  let k=ks.get(0);
  if(toml.has(c;"tiny")){
    let v=mt toml.f64(c;"tiny"){$ok:v v;$err:e 0.0};
    if(v>0.0){io.println("subnormal")}el{io.println("lost")};
    <0
  };
  let f=mt toml.f64(c;k){$ok:v s.fromfloat(v);$err:e "-"};
  let t=mt toml.str(c;k){$ok:v v;$err:e "-"};
  let n=mt toml.section(c;k){$ok:v "\(toml.len(v))";$err:e "-"};
  io.println("\(s.len(k)) \(f) \(t) \(n)");
  <0
};
EOT
for O in 0 2; do
    "${TKC}" "${WORK}/b.tk" -O${O} --out "${WORK}/b${O}" > "${WORK}/log" 2>&1 \
        || { echo "FAIL B build -O${O}"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1)); }
done
D="${WORK}/b.toml"
b() { for O in 0 2; do expect "$1 (-O${O})" "$("${WORK}/b${O}" --allow-read "${D}" 2>&1)" "$2"; done; }
printf 'k="\\u00e9\\U0001f600"\n' > "${D}"; b "B1 lowercase hex in an escape" "1 - é😀 -"
printf '\357\273\277k="x"\n' > "${D}"; b "B2 a byte order mark"          "1 - x -"
printf '"a\\nb"="x"\n' > "${D}"; b "B3 \\n in a quoted key"        "3 - x -"
printf 'a.2001-02-09.2001-02-10=7\n' > "${D}"; b "B4 two date-like key parts"       "1 - - 1"
printf 'tiny=5e-324\n' > "${D}"; b "B5 the least subnormal"        "subnormal"
printf 'k=0x10\n' > "${D}"; b "B6 f64 of a hex integer"       "1 16 - -"
printf 'k={a=1, # c\n b=2,\n}\n' > "${D}"; b "B7 1.1: newlines in an inline table" "1 - - 2"
printf 'k="\\x41\\e"\n' > "${D}"; b "B8 1.1: \\\\xHH and \\\\e"     "1 - $(printf 'A\033') -"
printf 'k=07:32\n' > "${D}"; b "B9 1.1: a time without seconds" "1 - - -"

echo "C2783: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
