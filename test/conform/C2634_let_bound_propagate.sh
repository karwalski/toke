#!/usr/bin/env bash
# C2634_let_bound_propagate.sh — `!` on a LET-BOUND fallible local decides on
# the convention 135.16 recorded for the binding (127.665).
#
# THE DEFECT.  135.16 made `let r=f(); mt r` decide on the binding's recorded
# convention (error slot, void!E status word) and on the channel it
# snapshotted at the `let`.  The `!` lowering (llvm.c NODE_PROPAGATE_EXPR)
# classified only a CALL operand, so for an identifier it fell back to the
# value sentinel `value != 0`:
#   - a user `i64!$e` returning ok 0 propagated a payload-less error;
#   - `let r=str.toint("0"); r!$parseerr` propagated an error;
#   - `let r=sse.emitdata(closed;"y"); r!$sseerr` took $ok, and on an open
#     context propagated a payload-less error (RT005 on e.msg);
#   - a failing user call (value 0) did propagate, but payload-less (tag -1),
#     so the caller's `mt e {$bad:m ..}` trapped RT012.
# `!` now takes the binding's recorded classification, reads the channel from
# its snapshot slot (not the live @tk_current_error, which belongs to the
# last call that ran), and on the error exit stores that snapshot back,
# reboxed out of the binding's frame-local copy (127.103).
#
# Cases (each the let-bound spelling; case 1 is the direct spelling it must
# agree with):
#   1  direct `u(n)!$e` failure, payload matched            : bad neg -3
#   2  user T!$e failure, payload passes through             : bad neg -3
#   3  user T!$e ok value 0 continues                        : ok 1
#   4  a fallible call between the `let` and the `!`         : bad neg -3 | ok 1
#      (`q+z` with z still a `T!$e` is E4031 since `q` has a type, 127.632)
#   5  two failing bindings: the first's payload, not the last's : bad neg -1
#   6  re-bound by assignment (`let r=mut.u(5); r=u(n)`)     : bad neg -3 | ok 1
#   7  enclosing fn void!$e: failure stops before "after"    : bad neg -3 | after, ok
#   8  call through a fallible function value               : bad neg -3 | ok 1
#   9  user void!$e callee bound                             : bad vneg | ok 4
#   10 num parse: str.toint "0" ok, "zz" err; tofloat "0.0" ok
#   11 slot wrapper: json.getbool false is ok; missing key propagates
#   12 void!E status word: sse.emitdata closed -> e.msg, open -> ok 9
#   13 void!E into a same-layout record: payload passes through
#   14 the IR reads the binding's slot, not the live channel (11 sites,
#      two reads each)
#
# Negative control: TKC=<1cc77086>/toke TKC_STDLIB_DIR=<1cc77086>/src/stdlib
# -> 1 passed, 13 failed: only case 1 (the direct spelling) passes.  The user
# error cases die RT012 (tag -1), 10 and 11 take $err for an ok zero/false, 12
# is inverted and 13 never runs, and 14 counts 0.
#
# Story: 127.665
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
export TKC_STDLIB_DIR="${TKC_STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT

# One program per group, so a trap in one case does not hide the others.
build_run() {   # name; program on stdin -> prints result lines (events dropped)
    cat > "${WORK}/$1.tk"
    if ! "${TKC}" --allow-all "${WORK}/$1.tk" -o "${WORK}/$1" > "${WORK}/$1.log" 2>&1; then
        echo "BUILD-FAILED"; return
    fi
    (cd "${WORK}" && "./$1") 2>&1 | grep -v -e '^data: ' -e '^$' | tr '\n' '|' | sed 's/|$//'
}

PRE='m=main;i=io:std.io;i=str:std.str;i=sse:std.sse;i=json:std.json;
t=$e{$bad:$str};
t=$other{msg:$str};
f=u(n:i64):i64!$e{ if(n<0){<$e{$bad:"neg \(n)"}}; <0 };
f=chk(n:i64):void!$e{ if(n<0){<$e{$bad:"vneg"}}};'
SH='{$ok:v "ok \(v)";$err:e mt e {$bad:m "bad \(m)"}}'

r="$(build_run c1 <<EOF
${PRE}
f=d(n:i64):i64!\$e{ let q=u(n)!\$e; <q+1 };
f=main():i64{ io.println(mt d(-3) ${SH}); <0 };
EOF
)"; expect "1-direct-spelling" "$r" "bad neg -3"

r="$(build_run c2 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let r=u(n); let q=r!\$e; <q+1 };
f=main():i64{ io.println(mt b(-3) ${SH}); io.println(mt b(3) ${SH}); <0 };
EOF
)"
expect "2-user-failure-payload" "${r%%|*}" "bad neg -3"
expect "3-user-ok-zero"         "${r#*|}"  "ok 1"

r="$(build_run c4 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let r=u(n); let z=u(5); let q=r!\$e; <q+(mt z{\$ok:v v;\$err:e 0})+1 };
f=main():i64{ io.println(mt b(-3) ${SH}); io.println(mt b(3) ${SH}); <0 };
EOF
)"; expect "4-intervening-call" "$r" "bad neg -3|ok 1"

r="$(build_run c5 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let a=u(n); let c=u(n-2); let q=a!\$e; let p=c!\$e; <q+p+1 };
f=main():i64{ io.println(mt b(-1) ${SH}); io.println(mt b(1) ${SH}); <0 };
EOF
)"; expect "5-first-binding-payload" "$r" "bad neg -1|bad neg -1"

r="$(build_run c6 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let r=mut.u(5); r=u(n); let q=r!\$e; <q+1 };
f=main():i64{ io.println(mt b(-3) ${SH}); io.println(mt b(3) ${SH}); <0 };
EOF
)"; expect "6-rebound-by-assignment" "$r" "bad neg -3|ok 1"

r="$(build_run c7 <<EOF
${PRE}
f=b(n:i64):void!\$e{ let r=u(n); r!\$e; io.println("after") };
f=main():i64{
  io.println(mt b(-3) {\$ok:v "ok";\$err:e mt e {\$bad:m "bad \(m)"}});
  io.println(mt b(3) {\$ok:v "ok";\$err:e mt e {\$bad:m "bad \(m)"}});
  <0
};
EOF
)"; expect "7-void-enclosing" "$r" "bad neg -3|after|ok"

r="$(build_run c8 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let g=u; let r=g(n); let q=r!\$e; <q+1 };
f=main():i64{ io.println(mt b(-3) ${SH}); io.println(mt b(3) ${SH}); <0 };
EOF
)"; expect "8-function-value" "$r" "bad neg -3|ok 1"

r="$(build_run c9 <<EOF
${PRE}
f=b(n:i64):i64!\$e{ let r=chk(n); r!\$e; <4 };
f=main():i64{ io.println(mt b(-1) ${SH}); io.println(mt b(1) ${SH}); <0 };
EOF
)"; expect "9-user-void-err" "$r" "bad vneg|ok 4"

r="$(build_run c10 <<'EOF'
m=main;i=io:std.io;i=str:std.str;
f=a(s:$str):i64!$parseerr{ let r=str.toint(s); let q=r!$parseerr; <q+1 };
f=fl(s:$str):f64!$parseerr{ let r=str.tofloat(s); let q=r!$parseerr; <q+1.0 };
f=main():i64{
  io.println(mt a("0") {$ok:v "ok \(v)";$err:e "err"});
  io.println(mt a("zz") {$ok:v "ok \(v)";$err:e "err"});
  io.println(mt fl("0.0") {$ok:v "ok";$err:e "err"});
  <0
};
EOF
)"; expect "10-num-parse" "$r" "ok 1|err|ok"

r="$(build_run c11 <<'EOF'
m=main;i=io:std.io;i=json:std.json;
f=g(o:$jsonval;k:$str):i64!$jsonerr{ let r=json.getbool(o;k); let q=r!$jsonerr; if(q){<1}; <0 };
f=main():i64{
  let o=mt json.dec("{\"off\":false}"){$ok:v v;$err:e 0};
  io.println(mt g(o;"off") {$ok:v "ok \(v)";$err:e "err"});
  io.println(mt g(o;"nope") {$ok:v "ok \(v)";$err:e "err"});
  <0
};
EOF
)"; expect "11-slot-wrapper" "$r" "ok 0|err"

r="$(build_run c12 <<'EOF'
m=main;i=io:std.io;i=sse:std.sse;
t=$other{msg:$str};
f=s(c:$ssectx):i64!$sseerr{ let r=sse.emitdata(c;"y"); r!$sseerr; <9 };
f=x(c:$ssectx):i64!$other{ let r=sse.emitdata(c;"y"); r!$other; <7 };
f=main():i64{
  io.println(mt s($ssectx{id:1;open:false}) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt s($ssectx{id:1;open:true}) {$ok:v "ok \(v)";$err:e e.msg});
  io.println(mt x($ssectx{id:1;open:false}) {$ok:v "ok \(v)";$err:e "other \(e.msg)"});
  <0
};
EOF
)"
expect "12-void-err-status-word" "$(printf '%s' "$r" | cut -d'|' -f1-2)" \
       "sse.emitdata: context is closed|ok 9"
expect "13-same-layout-record"   "$(printf '%s' "$r" | cut -d'|' -f3)" \
       "other sse.emitdata: context is closed"

N=0
for g in c2 c4 c5 c6 c7 c8 c9 c10 c11; do
    if "${TKC}" --allow-all --emit-llvm "${WORK}/${g}.tk" -o "${WORK}/${g}.ll" > /dev/null 2>&1; then
        N=$((N + $(grep -c '127.665 the channel this binding captured' "${WORK}/${g}.ll")))
    fi
done
# Each let-bound `!` on the error channel reads its slot twice (the test and
# the pass-through): c2 1, c4 1, c5 2, c6 1, c7 1, c8 1, c9 1, c10 2, c11 1.
expect "14-reads-binding-slot" "${N}" "22"
echo "C2634: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
