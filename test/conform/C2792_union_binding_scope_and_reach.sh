#!/usr/bin/env bash
# C2792_union_binding_scope_and_reach.sh — an error union is read from the binding in
# force, from the arm that yields it, and from the assignment that reaches the
# use (127.753-127.757).
#
# THE FAULTS, all found in the review of the 127.725 batch, all after a clean
# --check unless said:
#   - `let g=5;f=a(n){if(n>99){let g=bad(n);..};<g}`: the first local of a
#     module binding's name kept its spelling, so what was recorded about it
#     answered for the module binding once the block had ended: `<g` read an
#     error slot never written (RT005, exit 133).  `"\(k)"` of a module str
#     shadowed by an array in a block was a false E4032 (127.753).
#   - `<mt f(){$ok:v r;$err:e bad(1)}` with r a bound union: the arm left f()'s
#     channel live, so r's error was lost or replaced by f()'s (127.754).
#   - `let a1=if(c){a0}el{a0};let a2=if(c){a1}el{a1};..`: --check took 2^n
#     steps (127.755).
#   - `r=bad(n);..;r=n;<r` was refused for the union r no longer holds, as was
#     one assigned in a block that had returned (127.756).
#   - `let r=mut.0;r=xs.get(1)` beside a str arm was refused as an i64 (127.757).
#     Since 127.759 the assignment itself is the E4031: `"\(r)"` printed an address.
#
# WHAT IS ASSERTED.  Exact output at -O0 and -O2; --check of a 100-step chain
#   within 10 s of processor time; what must stay refused is.
#
# Story: 127.753, 127.754, 127.755, 127.756, 127.757
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_unionscope_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > scope.tk <<'TOKE'
m=scope;
i=io:std.io;
t=$rec{x:i64;y:i64};
let g=5;
let h=2.5;
let k="mod";
let w=mut.1;
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=a(n:i64):i64!$rec{if(n>99){let g=bad(n);<g};<g};
f=b(n:i64):i64!$rec{if(n>99){let w=bad(n);<w};w=w+n;<w};
f=c(q:bool):i64{if(q){let h=7;let k=@(1;2);io.println("in \(h) \(k.len)")};io.println("out \(h) \(h*2.0) \(k) \(k.len)");let y=k;io.println(y);<g+1};
f=show(r:i64!$rec):$str{<"unused"};
f=main():i64{
  io.println(mt a(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  io.println(mt a(100){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  io.println(mt b(2){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  io.println(mt b(101){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  io.println("\(c(true)) \(c(false))");
  <0
};
TOKE
sed -i.bak '/^f=show/d' scope.tk
cat > scope.want <<'W'
ok 5
err 100
ok 3
err 101
in 7 2
out 2.5 5 mod 3
mod
out 2.5 5 mod 3
mod
6 6
W
cat > arms.tk <<'TOKE'
m=arms;
i=io:std.io;
t=$rec{x:i64;y:i64};
t=$s{$p:i64;$q:i64};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bs(n:i64):i64!$str{if(n>0){<$err("text")};<0};
f=bf(n:i64):f64!$rec{if(n>0){<$rec{x:n;y:1}};<1.5};
f=a(n:i64):i64!$rec{let r=bad(n);<mt bad(0){$ok:v r;$err:e bad(1)}};
f=b(n:i64):i64!$rec{let r=bad(n);<mt bad(1){$ok:v bad(0);$err:e r}};
f=c(n:i64):i64!$rec{let r=bad(n);<mt bs(1){$ok:v bad(0);$err:e r}};
f=d(n:i64):f64!$rec{let r=bf(n);<mt bs(0){$ok:v r;$err:e bf(1)}};
f=e(n:i64):i64!$rec{let r=bad(n);let q=mt bad(1){$ok:v bad(0);$err:e r};<q};
f=g(n:i64):i64!$rec{let r=mut.0;r=bad(n);<mt bad(1){$ok:v bad(0);$err:e r}};
f=h(n:i64):i64!$rec{let r=bad(n);let z=$s{$p:1};<mt z{$p:v r;$q:v bad(1)}};
f=o(n:i64):i64!$rec{let r=mut.0;r=bad(n);<if(n>3){r}el{bad(0)}};
f=sh(l:$str;r:$str):i64{io.println("\(l) \(r)");<0};
f=main():i64{
  let z=sh("a";mt a(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("b";mt b(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("b0";mt b(0){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("c";mt c(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("d";mt d(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("d0";mt d(0){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("e";mt e(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("g";mt g(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("h";mt h(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  z=sh("o";mt o(8){$ok:v "ok \(v)";$err:e "err \(e.x)"});
  <0
};
TOKE
sed -i.bak 's/let z=sh/let z=mut.sh/' arms.tk
cat > arms.want <<'W'
a err 8
b err 8
b0 ok 0
c err 8
d err 8
d0 ok 1.5
e err 8
g err 8
h err 8
o err 8
W
cat > reach.tk <<'TOKE'
m=reach;
i=io:std.io;
t=$rec{x:i64;y:i64};
f=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};
f=bt(n:i64):$str!$str{if(n>0){<$err("e")};<"okk"};
f=a(n:i64):i64!$str{let r=mut.0;if(n>3){r=bad(n);<mt r{$ok:v v;$err:e e.x}};r=n;<r};
f=b(n:i64):i64!$str{let r=mut.0;r=bad(n);let k=mt r{$ok:v v;$err:e e.x+1};r=k;<r};
f=c(n:i64):i64!$str{let r=mut.0;if(n>3){r=bad(n);<mt r{$ok:v v;$err:e e.x}};<r};
f=main():i64{
  io.println("\(mt a(8){$ok:v v;$err:e 0-1}) \(mt a(2){$ok:v v;$err:e 0-1})");
  io.println("\(mt b(8){$ok:v v;$err:e 0-1}) \(mt c(8){$ok:v v;$err:e 0-1}) \(mt c(1){$ok:v v;$err:e 0-1})");
  let xs=@("p";"q");let r=mut."";r=xs.get(1);
  io.println(mt bt(1){$ok:v v;$err:e r});
  <0
};
TOKE
cat > reach.want <<'W'
8 2
9 8 0
q
W
for p in scope arms reach; do for o in -O0 -O2; do
    if "${TKC}" ${o} --out ${p}.x ${p}.tk > b.log 2>&1; then
        ./${p}.x > got 2>&1; rc=$?
        if [ ${rc} -eq 0 ] && diff ${p}.want got > d.log; then ok "${p} ${o}: exact output"
        else bad "${p} ${o}: rc=${rc}"; head -8 d.log | sed 's/^/        /'; fi
    else bad "${p} ${o}: did not build"; grep '"error"' b.log | head -2 | cut -c1-250; fi
done; done
python3 - > chain.tk <<'E'
print('m=chain;i=io:std.io;f=main():i64{let a0=1;' + ''.join(f'let a{i}=if(a0>0){{a{i-1}}}el{{a{i-1}}};' for i in range(1, 101)) + 'let x=mut.a100;x=3;io.println("\\(x)");<0};')
E
printf '%s' 'm=sv;i=io:std.io;f=main():i64{let xs=@("p";"q");let r=mut.0;r=xs.get(1);<0};' > sv.tk
"${TKC}" --check sv.tk > b.log 2>&1
if grep '"error_code":"E4031"' b.log | grep "expected 'i64', got 'str'" > /dev/null; then ok "a str into mut.0 is refused (127.759)"
else bad "a str into mut.0 is refused (127.759)"; fi
if (ulimit -t 10; "${TKC}" --check chain.tk > b.log 2>&1); then ok "a chain of 100 two-branch copies checks in linear time"
else bad "the chain did not check within 10 s of processor time"; fi
# still refused: the union does reach the use
printf 'm=n;\nt=$rec{x:i64;y:i64};\nf=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};\nf=a(n:i64):i64!$str{let r=mut.0;if(n>3){r=bad(n)};<r};\nf=main():i64{<0};\n' > n1.tk
"${TKC}" --check n1.tk > b.log 2>&1
if grep -q '"E4031"' b.log; then ok "a union that reaches a return with another error type is E4031"; else bad "n1.tk was accepted"; fi
printf 'm=n;\nt=$rec{x:i64;y:i64};\nf=bad(n:i64):i64!$rec{if(n>0){<$rec{x:n;y:1}};<0};\nf=a(n:i64):i64!$str{let r=mut.0;lp(let i=0;i<3;i=i+1){if(i>1){r=bad(n);br;<0}};<r};\nf=main():i64{<0};\n' > n2.tk
"${TKC}" --check n2.tk > b.log 2>&1
if grep -q '"E4031"' b.log; then ok "so is one a 'br' carries out of a block that ends in a return"; else bad "n2.tk was accepted"; fi
printf 'm=n;\nt=$rec{x:i64;y:i64};\nf=bt(n:i64):$str!$str{<$err("e")};\nf=main():i64{let r=mut.0;r=r+1;let q=mt bt(1){$ok:v v;$err:e r};<0};\n' > n3.tk
"${TKC}" --check n3.tk > b.log 2>&1
if grep -q '"E4011"' b.log; then ok "a mut that only holds integers is still an i64 beside a str arm (E4011)"; else bad "n3.tk was accepted"; fi
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
