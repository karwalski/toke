#!/usr/bin/env bash
# C2661_reraise_bound_error_fails.sh — re-raising a bound error is a failure at
# the caller, in every spelling (stories 127.700 and 127.701).
#
# THE DEFECTS, both a silent success.
#   127.700  `<mt f(n){$ok:v v;$err:e e}`: the test for "this arm yields the
#            function's error" (127.245) ran before the arm bound `e`, found no
#            type for it, and the function returned the error box's ADDRESS as
#            its ok value.
#   127.701  `$err:e <e` for a failure with no payload (a map miss through
#            `!`): the arm binds nil, `<e` stored that 0 in the error slot, and
#            0 is success.  The re-raise now keeps the payload-less flag.
#
# Negative control: the parent (a48914e2) fails the cases marked [neg].
#
# Stories: 127.700, 127.701
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2661_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
cat > p.tk <<'EOF2'
m=p;
i=io:std.io;
t=$rec{code:i64;msg:$str};
t=$s{$a:i64;$b:$str};
f=bad(n:i64):i64!$rec{ if(n>0){<$rec{code:n;msg:"m\(n)"}}; <0-n };
f=sb(n:i64):i64!$s{ if(n>0){<$s{$b:"m\(n)"}}; <0-n };
f=viaexpr(n:i64):i64!$rec{ <mt bad(n){$ok:v v;$err:e e} };
f=viasum(n:i64):i64!$s{ <mt sb(n){$ok:v v;$err:e e} };
f=vialet(n:i64):i64!$rec{ let r=bad(n); let q=mt bad(50){$ok:v v;$err:z z.code}; <mt r{$ok:v v;$err:e e} };
f=viastmt(n:i64):i64!$rec{ let v=mt bad(n){$ok:v v;$err:e <e}; <v };
f=okval(n:i64):$rec!$s{ <mt bad(n){$ok:v $rec{code:v;msg:"v"};$err:e e} };
f=miss(m:@($str:i64);k:$str):i64!$rec{ let v=m.get(k)!$rec; <v };
f=remiss(m:@($str:i64);k:$str):i64!$rec{ let v=mt miss(m;k){$ok:v v;$err:e <e}; <v };
f=remissx(m:@($str:i64);k:$str):i64!$rec{ <mt miss(m;k){$ok:v v;$err:e e} };
f=main():i64{
  io.println(mt viaexpr(8){$ok:v "ok";$err:e "err \(e.code) \(e.msg)"});
  io.println(mt viaexpr(0-8){$ok:v "ok \(v)";$err:e "err"});
  io.println(mt viasum(8){$ok:v "ok";$err:e mt e{$a:n "a \(n)";$b:s "b \(s)"}});
  io.println(mt vialet(9){$ok:v "ok";$err:e "err \(e.code) \(e.msg)"});
  io.println(mt vialet(0-9){$ok:v "ok \(v)";$err:e "err"});
  io.println(mt viastmt(7){$ok:v "ok";$err:e "err \(e.code) \(e.msg)"});
  io.println(mt okval(6){$ok:v "ok \(v.code) \(v.msg)";$err:e "err"});
  let m=@("a":0);
  io.println(mt remiss(m;"zz"){$ok:v "ok \(v)";$err:e "miss"});
  io.println(mt remiss(m;"a"){$ok:v "ok \(v)";$err:e "miss"});
  io.println(mt remissx(m;"zz"){$ok:v "ok \(v)";$err:e "miss"});
  io.println(mt remissx(m;"a"){$ok:v "ok \(v)";$err:e "miss"});
  <0
};
EOF2
cat > want.txt <<'EOF2'
[neg]err 8 m8
ok 8
b m8
[neg]err 9 m9
ok 9
err 7 m7
ok 6 m6
[neg]miss
ok 0
[neg]miss
ok 0
EOF2
if ! "${TKC}" --allow-all p.tk -o p >build.log 2>&1 || [ ! -x p ]; then
    echo "FAIL build"; head -c 900 build.log; echo; FAIL=$((FAIL + 1))
else
    ./p > got.txt 2>&1; rc=$?
    expect "exit status" "${rc}" "0"
    n=0
    while IFS= read -r want; do
        n=$((n + 1)); neg=""
        case "${want}" in '[neg]'*) neg="[neg] "; want="${want#\[neg\]}";; esac
        expect "${neg}${n}: ${want}" "$(sed -n "${n}p" got.txt)" "${want}"
    done < want.txt
fi
echo "C2661: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
