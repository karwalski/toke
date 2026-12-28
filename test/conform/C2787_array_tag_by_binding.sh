#!/usr/bin/env bash
# C2787_array_tag_by_binding.sh — what the emitter knows about a binding belongs
# to that binding, not to its name (127.747).
#
# THE FAULTS.
#   1. The proof that an array holds strs was kept by source name for a whole
#      function, so `let v=ss()` in one block made `let v=ns()` in another read
#      its integers as str addresses (exit 139).  A closure body used the facts
#      of whichever function was compiled last.
#   2. An inner binding with no layout tag answered with the tag of the outer
#      one it shadowed (an array was read as a map: RT traps, or `false` for
#      `true`), and binding it erased the outer one's.
# WHAT IS ASSERTED.  Exact output at -O0, -O1 and -O2 for one name bound to
#   different types in sibling, else, nested and loop blocks, for `mut`
#   accumulators, in a closure, and for the outer binding read again after.
#
# Story: 127.747
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_bindtag_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

# Each section is its own program: a crash in one must not hide the others.
PRE='i=io:std.io;
t=$p{n:i64;s:$str};
t=$q{s:$str;n:i64};
f=ss():@($str){<@("red";"blue")};
f=ns():@(i64){<@(7;8)};
f=fs():@(f64){<@(1.5;2.5)};
f=bs():@(bool){<@(true;false)};
f=ps():@($p){<@($p{n:1;s:"one"};$p{n:2;s:"two"})};'
run() {  # $1 name, $2 want; the rest of the program on stdin
    { printf 'm=%s;\n%s\n' "$1" "${PRE}"; cat; } > "$1.tk"
    for o in -O0 -O1 -O2; do
        if "${TKC}" ${o} --out "$1.x" "$1.tk" > b.log 2>&1; then
            local got rc; got="$(./"$1.x" 2>&1)"; rc=$?
            if [ "${rc}" -eq 0 ] && [ "${got}" = "$2" ]; then ok "$1 ${o}"
            else bad "$1 ${o}: rc=${rc}, output differs:"; diff <(printf '%s\n' "$2") <(printf '%s\n' "${got}") | head -6 | sed 's/^/        /'; fi
        else bad "$1 ${o}: did not build"; grep -v '"warning"' b.log | head -2 | cut -c1-250 | sed 's/^/        /'; fi
    done
}

run sibling 's red
n 7
n 8
s blue
f 2.5
s red' <<'TOKE'
f=a(k:i64):i64{
  if(k>0){let v=ss();let e=v.get(0);io.println("s \(e)")};
  if(k>0){let v=ns();let e=v.get(0);io.println("n \(e)")};
  if(k<0){let v=ss();io.println(v.get(0))}el{let v=ns();io.println("n \(v.get(1))")};
  lp(let j=0;j<2;j=j+1){if(j==0){let v=ss();io.println("s \(v.get(1))")}el{let v=fs();io.println("f \(v.get(1))")}};
  <0
};
f=b(k:i64):i64{if(k<0){let v=ns();<v.get(0)};let v=ss();io.println("s \(v.get(0))");<0};
f=main():i64{<a(1)+b(1)};
TOKE

run accumulator 's b
n 12
p 2 two
q y 4
n 13' <<'TOKE'
f=a(k:i64):i64{
  if(k>0){let v=mut.@();v=v.append("a");v=v.append("b");io.println("s \(v.get(1))")};
  if(k>0){let v=mut.@();v=v.append(11);v=v.append(12);io.println("n \(v.get(1))")};
  if(k>0){let v=mut.@();v=v.append($p{n:1;s:"one"});v=v.append($p{n:2;s:"two"});io.println("p \(v.get(1).n) \(v.get(1).s)")};
  if(k>0){let v=mut.@();v=v.append($q{s:"x";n:3});v=v.append($q{s:"y";n:4});io.println("q \(v.get(1).s) \(v.get(1).n)")};
  if(k>0){let v=mut.ns();v=v.append(13);io.println("n \(v.get(2))")};
  <0
};
f=main():i64{<a(1)};
TOKE

run nested 'n 7
b true
p 1 one
val
5
rec 3
6
arr red' <<'TOKE'
f=a(k:i64):i64{
  let v=@("k":"val");
  if(k>0){let v=ns();io.println("n \(v.get(0))")};
  if(k>0){let v=bs();io.println("b \(v.get(0))")};
  if(k>0){let v=ps();io.println("p \(v.get(0).n) \(v.get(0).s)")};
  io.println(mt v.get("k"){$ok:o o;$err:e "none"});
  <0
};
f=b(k:i64):i64{let v=$p{n:3;s:"rec"};if(k>0){let v=5;io.println("\(v)")};io.println("\(v.s) \(v.n)");<0};
f=c(k:i64):i64{let v=ss();if(k>0){let v=6;io.println("\(v)")};io.println("arr \(v.get(0))");<0};
f=main():i64{<a(1)+b(1)+c(1)};
TOKE

run closure 'in 9
in s2
out s1' <<'TOKE'
f=a(k:i64):i64{
  let g=fn(x:i64):i64{let v=mut.@();v=v.append(x);io.println("in \(v.get(0))");<0};
  let h=fn(x:$str):i64{let w=mut.@();w=w.append(x);io.println("in \(w.get(0))");<0};
  <g(9)+h("s2")+k
};
f=last():i64{let v=mut.@();v=v.append("s1");let w=mut.@();w=w.append(4);io.println("out \(v.get(0))");<w.get(0)-4};
f=main():i64{<a(0)+last()};
TOKE

echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
