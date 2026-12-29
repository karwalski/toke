#!/usr/bin/env bash
# C2793_emitter_hears_judged_types.sh — the emitter is told the types the checker
# judges by (127.731), and a lookup of a sum is matched as a lookup (127.758).
#
# THE FAULTS, all after a clean --check:
#   - infer() leaves another module's records, and arrays and maps of them,
#     untyped on purpose; judged() knew them, the emitter did not and guessed.
#     `q.mp().get("k")` trapped RT003 or died, `q.arr()+q.arr()` added two
#     addresses, `@("k":q.mk(7)).set(..)` trapped, `let v=mut.0;v=p.mk(7);v.n`
#     stopped the build with E4034.
#   - strs read out of an array of `s.split` results were printed as addresses.
#   - `mt d.get("k"){$ok:v v;$err:e ..}` over a map of a sum that has a variant
#     $ok bound v to that variant's payload: exit 139.
#   - `let r=mut.d.get("k");mt r{$ok:v mine(v)..}` with v another module's
#     record of the same name was accepted and read the wrong field.
#
# WHAT IS ASSERTED.  Exact output at -O0 and -O2, with the record's module
#   imported and with only a module between imported; the refusals.
#
# Story: 127.731, 127.758
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_judged_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT; cd "${WORK}" || exit 1
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
cat > pr.tk <<'TOKE'
m=pr;
t=$res{x:i64;y:f64;n:i64;s:$str};
f=mk(n:i64):$res{<$res{x:n;y:1.5;n:n*100;s:"s"}};
f=arr():@($res){<@(mk(5);mk(6))};
f=mp():@($str:$res){<@("k":mk(9))};
TOKE
cat > mid.tk <<'TOKE'
m=mid;
i=p:pr;
f=mk(n:i64):p.$res{<p.mk(n)};
f=arr():@(p.$res){<@(p.mk(5);p.mk(6))};
f=mp():@($str:p.$res){<@("k":p.mk(9))};
f=take(r:p.$res):i64{<r.n};
f=ts(a:@(p.$res)):i64{<a.len as i64};
TOKE
cat > far.tk <<'TOKE'
m=far;
i=io:std.io;
i=q:mid;
t=$box{z:i64;n:i64};
f=main():i64{
  io.println("\(q.take(q.arr().slice(1;2).get(0)))");
  io.println("\(q.take(q.mp().get("k")))");
  let m=q.mp();io.println("\(m.len) \(q.take(m.get("k")))");
  let a=q.arr()+q.arr();io.println("\(a.len) \(q.ts(a)) \(q.take(a.get(3)))");
  let d=@("k":q.mk(7)).set("j";q.mk(8));io.println("\(d.len) \(q.take(d.get("j")))");
  <0
};
TOKE
cat > far.want <<'W'
600
900
1 900
4 4 600
2 800
W
cat > near.tk <<'TOKE'
m=near;
i=io:std.io;
i=p:pr;
t=$box{z:i64;w:i64;n:i64};
f=main():i64{
  let a=p.arr()+p.arr();io.println("\(a.get(3).n) \(a.get(0).y) \(a.get(0).s)");
  let d=@("k":p.mk(7)).set("j";p.mk(8));
  mt d.get("j"){$ok:v io.println("\(v.n) \(v.y) \(v.s)");$err:e io.println("miss")};
  let r=d.getor("q";p.mk(1));io.println("\(r.n) \(r.y) \(r.s)");
  let v=mut.0;v=p.mk(7);io.println("\(v.n)");
  lp(let u=p.mk(7);u.n>0;u=p.mk(0)){io.println("\(u.n) \(u.s)")};
  let l=mut.@();l=l+p.arr();io.println("\(l.get(1).n)");
  let xs=p.arr();let n=@(xs;xs);io.println("\(n.get(1).get(0).n)");
  <0
};
TOKE
cat > near.want <<'W'
600 1.5 s
800 1.5 s
100 1.5 s
700
700 s
600
500
W
cat > nest.tk <<'TOKE'
m=nest;
i=io:std.io;
i=s:std.str;
f=fst(a:@(@($str))):$str{<a.get(0).get(0)};
f=main():i64{
  let w=s.split("a b c";" ");let t=@(w;s.split("d e";" "));
  io.println("\(t.get(1).get(0)) \(t.get(0).get(2)) \(t.len) \(t.get(0).len) \(fst(t))");
  let z=t.get(0).get(1);io.println("\(z)");
  let q=mut.@();q=q.push(s.split("p q";" "));io.println("\(q.get(0).get(1))");
  let c=t+t;io.println("\(c.get(2).get(2)) \(c.len)");
  lp(let i=0;i<2;i=i+1){let r=t.get(i);io.println("\(r.get(0)) \(r.len)")};
  <0
};
TOKE
cat > nest.want <<'W'
d c 2 3 a
b
q
c 4
a 3
d 2
W
cat > look.tk <<'TOKE'
m=look;
i=io:std.io;
t=$ls{$ok:i64;$no:i64};
f=say(k:$str):i64{
  let d=@("k":$ls{$ok:5};"n":$ls{$no:6});
  let e=mt d.get(k){$ok:v v;$err:e $ls{$no:1}};
  <mt e{$ok:x x;$no:n 0-n}
};
f=main():i64{io.println("\(say("k")) \(say("n")) \(say("z"))");let y=$ls{$ok:4};io.println("\(mt y{$ok:x x;$no:n n})");<0};
TOKE
printf '5 -6 -1\n4\n' > look.want
run() { local p=$1 o=$2; shift 2
    if "${TKC}" ${o} "$@" ${p}.tk --out ${p}.x > b.log 2>&1; then
        ./${p}.x > got 2>&1; rc=$?
        if [ ${rc} -eq 0 ] && diff ${p}.want got > d.log; then ok "${p} ${o}: exact output"
        else bad "${p} ${o}: rc=${rc}"; diff ${p}.want got | head -8 | sed 's/^/        /'; fi
    else bad "${p} ${o}: did not build"; grep '"error"' b.log | head -2 | cut -c1-250; fi; }
for o in -O0 -O2; do
    run far ${o} pr.tk mid.tk; run near ${o} pr.tk; run nest ${o}; run look ${o}
done
n=0
while IFS= read -r body; do n=$((n + 1))
    printf 'm=n;\ni=io:std.io;\ni=p:pr;\nt=$res{n:i64;z:i64};\nf=mine(r:$res):i64{<r.n};\nf=main():i64{let d=@("k":p.mk(4));%s;<0};\n' "${body}" > n${n}.tk
    if "${TKC}" pr.tk n${n}.tk --out n${n}.x > b.log 2>&1; then bad "another module's \$res passed as this one's: ${body}"
    elif grep -q '"E4031"' b.log; then ok "refused (E4031): ${body}"; else bad "not E4031: ${body}"; fi
done <<'E'
let r=mut.d.get("k");io.println("\(mt r{$ok:v mine(v);$err:e 0})")
io.println("\(mt (if(1<2){d.get("k")}el{d.get("j")}){$ok:v mine(v);$err:e 0})")
let r=if(1<2){d.get("k")}el{d.get("j")};io.println("\(mt r{$ok:v mine(v);$err:e 0})")
E
# without the import too the arms are the lookup's (semantics.md 10.1,
# 127.763), in place or through a name: the value found, or the miss
for body in 'mt q.mp().get("%s"){$ok:v io.println("\\(q.take(v))");$err:e io.println("miss")}' \
            'let m=q.mp();mt m.get("%s"){$ok:v io.println("\\(q.take(v))");$err:e io.println("miss")}'; do
    for kw in k=900 z=miss; do
        # shellcheck disable=SC2059  # the body is the format
        { printf 'm=u;\ni=io:std.io;\ni=q:mid;\nf=main():i64{'; printf "${body}" "${kw%%=*}"; printf ';<0};\n'; } > u.tk
        if "${TKC}" pr.tk mid.tk u.tk --out u.x > b.log 2>&1; then got="$(./u.x 2>&1)"; else got="$(head -c 300 b.log)"; fi
        if [ "${got}" = "${kw#*=}" ]; then ok "lookup of an unimported type, ${kw}: ${body}"
        else bad "lookup of an unimported type, want ${kw}, got '${got}': ${body}"; fi
    done
done
# a str of a split stored in a `mut` begun with 0 printed its address when the
# branch ran: refused as it is for an array of this file (127.759, 127.774)
printf 'm=z;\ni=io:std.io;\ni=s:std.str;\nf=main():i64{let w=s.split("a b";" ");let r=mut.0;if(w.len==2){r=w.get(0)};io.println("\\(r)");<0};\n' > z.tk
if "${TKC}" z.tk --out z.x > b.log 2>&1; then bad "a str in a mut begun with 0: accepted, prints $(./z.x)"
elif grep -q '"E4031"' b.log; then ok "a str in a mut begun with 0 is E4031"; else bad "not E4031: $(head -c 300 b.log)"; fi
echo "Results: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
