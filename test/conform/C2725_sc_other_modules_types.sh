#!/usr/bin/env bash
# C2725_sc_other_modules_types.sh -- a task of another module's function yields
# that module's type, also where this module declares one of the same name
# (stories 127.571, 127.714, 127.702).
#
# WHY.  A handle's type is read from the callee's interface (127.571) and types
# are a module plus a name (127.714).  If the first ignored the second, `h()`
# of pr's $res would be read by the local $res's layout: a silent wrong value.
#
# WHAT THIS CHECKS, with a $res in main and another in pr:
#   1. at -O0 and -O2: fields of `h()`, in place, bound, from an array of
#      handles and from an annotated `sc():p.$res`; an array of records; ok and
#      error of fallible tasks, narrow included; `h()!p.$er`; `h()(5)` and
#      `sc p.fnv(4)(6)` of a function that yields a function;
#   2. refused at --check: one module's record, handle or array for the
#      other's (E4031); another error type's union, assigned or returned
#      (E4031); the error's value as an ok value (E4011); a task of a value or
#      a result that is no function (E4031); a wrong argument count (E4026).
#
# Negative control: bfe748cc (127.571-572 before the merge) fails part 1 and
# accepts all of part 2 but the task of a value.
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2725_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2725: tasks of another module's functions (127.571, 127.714)"
echo "-------------------------------------------------------------"
cat > pr.tk <<'TOKE'
m=pr;
t=$res{code:i64;text:str};
t=$er{c:i64;w:str};
f=mk(n:i64):$res{<$res{code:n;text:"p\(n)"}};
f=mf(n:i64):$res!$er{if(n>5){<$er{c:n;w:"w\(n)"}};<$res{code:n;text:"p\(n)"}};
f=arr():@($res){<@($res{code:1;text:"a"};$res{code:2;text:"b"})};
f=n8(n:i64):u8!$er{if(n>5){<$er{c:n;w:"w\(n)"}};<250 as u8};
f=fnv(n:i64):(i64):i64{<fn(x:i64):i64{<x*n}};
f=rd(r:$res):i64{<r.code};
TOKE
cat > main.tk <<'TOKE'
m=main;
i=p:pr;
i=io:std.io;
t=$res{a:i64;b:i64;code:i64};
f=lm(n:i64):$res{<$res{a:7;b:8;code:n}};
f=w(n:i64):i64!p.$er{sc{let h=sc p.mf(n);let r=h()!p.$er;<r.code};<0};
f=main():i64{
 sc{let h=sc p.mk(4);io.println("\(h().code) \(h().text)");let k=sc lm(5);io.println("\(k().code) \(k().a)");
    let z:p.$res=h();io.println("\(z.code) \(p.rd(h()))");
    let hs=@(sc p.mk(1);sc p.mk(2));io.println("\(hs.get(1)().text)");
    let g:sc():p.$res=sc p.mk(9);io.println("\(g().text)")};
 sc{let h=sc p.arr();io.println("\(h().get(1).text)");lp(let i=0;i<h().len;i=i+1){let e=h().get(i);io.println("\(e.code)")}};
 sc{let h=sc p.mf(3);mt h(){$ok:v io.println("ok \(v.text)");$err:e io.println("E \(e.w)")};
    let k=sc p.mf(8);mt k(){$ok:v io.println("ok \(v.text)");$err:e io.println("E \(e.w)")}};
 sc{let h=sc p.n8(3);mt h(){$ok:v io.println("ok \(v) \(v+10)");$err:e io.println("E \(e.w)")}};
 sc{let h=sc p.fnv(3);io.println("\(h()(5))");let k=sc p.fnv(4)(6);io.println("\(k())")};
 mt w(2){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.w)")};
 mt w(12){$ok:v io.println("ok \(v)");$err:e io.println("E \(e.w)")};
 let v=p.fnv(3)(5);io.println("\(v)");
 <0};
TOKE
cat > want <<'T'
4 p4
5 7
4 4
p2
p9
b
1
2
ok p3
E w8
ok 250 4
15
24
ok 2
E w12
15
T
for o in -O0 -O2; do
  rm -f prog
  if ! "${TKC}" --allow-all "${o}" pr.tk main.tk --out prog >bld.out 2>&1; then
    fail "both modules' types ${o}: build: $(grep -v '"warning"' bld.out | head -c 400)"; continue; fi
  ./prog >got 2>&1; rc=$?
  if [ "${rc}" -eq 0 ] && cmp -s want got; then pass "both modules' types ${o}"
  else fail "both modules' types ${o}: rc=${rc}: $(diff want got | head -c 400)"; fi
done

"${TKC}" --check --emit-interface pr.tk >/dev/null 2>&1
# refused <label> <code:expected:got> <body>
refused() {
  printf '%s\n' 'm=neg;i=p:pr;t=$res{a:i64;b:i64;code:i64};t=$e{c:i64};t=$g{z:str};
f=lm(n:i64):$res{<$res{a:7;b:8;code:n}};f=rl(r:$res):i64{<r.code};
f=ff(n:i64):i64!$e{<n};f=gg(n:i64):i64!$g{<n};' "$3" > neg.tk
  "${TKC}" --check neg.tk >neg.out 2>&1
  local got
  got="$(python3 -c '
import json, sys
o = []
for l in sys.stdin:
    try: d = json.loads(l)
    except ValueError: continue
    if d.get("severity") == "error":
        o.append("%s:%s:%s" % (d["error_code"], d.get("expected"), d.get("got")) + (":fix" if "fix" in d else ""))
print(" ".join(o) or "accepted")' < neg.out)"
  if [ "${got}" = "$2" ]; then pass "$1: ${got}"; else fail "$1: ${got}, want $2"; fi
}
M='f=main():i64{sc{'
Z='};<0};'
refused "pr's record where the local is read" 'E4031:res:p.res' "${M}let h=sc p.mk(4);let r=rl(h())${Z}"
refused "the local record where pr's is read" 'E4031:p.res:res' "${M}let h=sc lm(4);let r=p.rd(h())${Z}"
refused "a handle annotated with the other" 'E4031:sc():res:sc():p.res' "${M}let h:sc():\$res=sc p.mk(4);let r=h()${Z}"
refused "handles of both in one array" 'E4031:sc():p.res:sc():res' "${M}let h=@(sc p.mk(4);sc lm(4))${Z}"
refused "an array of pr's records" 'E4031:@(res):@(p.res)' "${M}let h=sc p.arr();let l=mut.@(lm(1));l=h()${Z}"
refused "the error's value as an ok value" 'E4011:i64:e' "${M}let h=sc ff(4);let r=mt h(){\$ok:v v;\$err:e e}${Z}"
refused "another error type, assigned" 'E4031:i64!$g:i64!$e' "${M}let h=sc ff(4);let r=mut.gg(1);r=h()${Z}"
refused "another error type, returned" 'E4031:i64!$g:i64!$e' 'f=x():i64!$g{sc{let h=sc ff(4);<h()};<0};f=main():i64{<0};'
refused "a task of a value" 'E4031:a function value:i64' "${M}let x=3;let h=sc x(2);let r=h()${Z}"
refused "calling a record a task yielded" 'E4031:a function value:res' "${M}let h=sc lm(2);let r=h()(3)${Z}"
refused "one argument too many" 'E4026:1:2' "${M}let h=sc p.fnv(2);let r=h()(1;2)${Z}"

echo ""
echo "C2725: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
