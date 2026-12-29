#!/usr/bin/env bash
# C2803_settled_operands_copies_yaml_f64.sh -- an operand declared elsewhere is judged by its
# declaration, a union may be copied any number of times, and yaml.f64 reads
# 0x and 0o of any size.
#
# THE DEFECTS:
#   127.765  `let w=lib.ar().get(0);w+w` passed --check and stopped the build
#            with E9002 (`w*2`: E9003); `m.keys().get(0)+1`, and a str from a
#            match, built and did arithmetic on the address.
#   127.769  `let a1=a0;..`, 33 copies of a `T!E`, was E4031.
#   127.770  yaml.f64 of 0xFFFFFFFFFFFFFFFF was "not an f64".
#
# It writes under build/ (git-ignored) and deletes nothing.
#
# Story: 127.765, 127.769, 127.770
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
WORK="${REPO_ROOT}/build/conform/C2803"
mkdir -p "${WORK}" && cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > lib.tk <<'TOKE'
m=lib;
t=$q{a:$str;n:i64};
f=ar():@($str){<@("a";"b")};
f=rc():$q{<$q{a:"a";n:4}};
f=mp():@($str:i64){<@("k":2)};
f=nu():@(i64){<@(3;4)};
TOKE
HEAD='m=p;i=io:std.io;i=str:std.str;i=env:std.env;i=lib:lib;t=$r{a:$str;n:i64};t=$er{msg:$str};f=bad(n:i64):i64!$er{if(n<0){<$er{msg:"neg"}};<n};'
build() { printf '%s\nf=main():i64{%s;<0};\n' "${HEAD}" "$1" > p.tk; "${TKC}" ${2:-} lib.tk p.tk --out p.bin > p.log 2>&1; }
# one E4031 whose message holds $2, and nothing from codegen
refused() {
    build "$3"
    if [ "$(grep -c '"severity":"error"' p.log)" = 1 ] && grep '"error_code":"E4031"' p.log | grep -F -- "$2" > /dev/null; then ok "$1"
    else bad "$1: got $(cut -c1-400 p.log)"; fi
}
runs() {
    local o got
    for o in -O0 -O2; do
        if build "$3" "${o}"; then got="$(./p.bin 2>&1 | tr '\n' '|')"; else got="build failed: $(head -c 300 p.log)"; fi
        if [ "${got}" = "$2" ]; then ok "$1 ${o}"; else bad "$1 ${o}: want '$2', got '${got}'"; fi
    done
}
both="both sides are 'str'"
refused "an element another module returned"  "${both}" 'let w=lib.ar().get(0);let z=w+w;io.println("\(z)")'
refused "a field of a record held"            "${both}" 'let r=$r{a:"a";n:1};let w=r.a;let z=w+w;io.println("\(z)")'
refused "an element of str.split"             "${both}" 'let w=str.split("a,b";",").get(0);let z=w+w;io.println("\(z)")'
refused "a str out of a match"                "${both}" 'let w=mt env.get("HOME"){$ok:v v;$err:e "x"};let z=w+w;io.println("\(z)")'
refused "a key and a number"                  "'+' requires numeric operands: the left side is 'str'" 'let z=@("k":1).keys().get(0)+1;io.println("\(z)")'
refused "times"                               "'*' requires numeric operands: the left side is 'str'" 'let w=lib.ar().get(0);let z=w*2;io.println("\(z)")'
refused "a bitwise operator"                  "'&' requires integer operands: the left side is 'str'" 'let w=lib.ar().get(0);let z=w&1;io.println("\(z)")'
runs "numbers out of the same places are numbers" '8 5 6 7 12 b,a|' 'let w=lib.rc().n;let r=$r{a:"a";n:2};let q=r.n;let x=lib.nu().get(0);let y=lib.mp().getor("k";0);let k=@(5:"x";7:"y").keys();io.println("\(w+w) \(q+3) \(x*2) \(y+5) \(k.get(0)+k.get(1)) \(@("b":1;"a":2).keys().join(","))")'
runs "arrays still join" '4 a|' 'let a=lib.ar();let b=a+a;io.println("\(b.len) \(b.get(2))")'

chain() { local i s='let a0=bad(0-1);'; for ((i = 1; i < $1; i++)); do s+="let a${i}=a$((i - 1));"; done; printf '%slet q=mt a%d{$ok:v v;$err:e 0-7};io.println("\\(q)")' "${s}" $(($1 - 1)); }
runs "33 copies of a T!E"  '-7|' "$(chain 33)"
runs "120 copies of a T!E" '-7|' "$(chain 120)"

cat > y.tk <<'TOKE'
m=y;i=io:std.io;i=yaml:std.yaml;
f=s(t:$str):$str{<mt yaml.dec("a: \(t)"){$ok:d (mt yaml.f64(d;"a"){$ok:v "\(v)";$err:e "ERR"});$err:e "DEC"}};
f=ex(t:$str;w:f64):bool{<mt yaml.dec("a: \(t)"){$ok:d (mt yaml.f64(d;"a"){$ok:v v==w;$err:e false});$err:e false}};
f=main():i64{io.println("\(s("0xFFFFFFFFFFFFFFFF")) \(s("0xFFFFFFFFFFFFFFFFFFFF")) \(s("0o1777777777777777777777")) \(s("0x10")) \(s("0o17")) \(s("0o18")) \(s("0xZ")) \(s("0x")) \(s("12")) \(s("-9223372036854775808")) \(s("1e999"))");
io.println("\(ex("0x8000000000000400";9223372036854775808.0)) \(ex("0x8000000000000401";9223372036854777856.0)) \(ex("0x80000000000004000000000000001";41538374868278630251616007488536576.0))");<0};
TOKE
if "${TKC}" y.tk --out y.bin > y.log 2>&1; then got="$(./y.bin | tr '\n' '|')"; else got="$(head -c 300 y.log)"; fi
want='1.84467e+19 1.20893e+24 1.84467e+19 16 15 ERR ERR ERR 12 -9.22337e+18 ERR|true true true|'
if [ "${got}" = "${want}" ]; then ok "yaml.f64 of 0x and 0o, rounded once"; else bad "yaml.f64: want '${want}', got '${got}'"; fi
echo "C2803: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
