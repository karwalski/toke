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
# `$err:e <e` of a scalar or str error type (ret.tk) had the same defect as
# 127.700: the payload carries no struct tag, so it was returned as the ok value.
#
# Where the ok type and the error type are the same scalar or str
# (`$str!$str`, `i64!i64`), a bound name is an ok value, in a returned match as
# through a `let`: its type does not say which side it is, and only `$err(x)`
# fails.  The first fix of 127.700 compared types alone and returned these as
# errors; same.tk holds that they are ok.
#
# Negative control: the parent (a48914e2) fails the cases marked [neg], and
# 94f32b85 fails the cases marked [same].  ret.tk segfaults at its last line on
# both, which loses all of its output.
#
# narrow_<T>.tk: the same re-raise in a function whose ok type is T.  The
# match's result slot has T's width, and the error arm's box address was stored
# in it, cut to 8, 16 or 32 bits, and dereferenced by the caller (SIGSEGV).  An
# error-valued arm now returns the failure itself and leaves no value in the
# slot.  Red on d33336ae for u8 to i32 (segfault or E9003); 64-bit types were
# right.
#
# Stories: 127.700, 127.701, 127.722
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
f=miss(m:@($str:i64);k:$str):i64!$none{ let v=m.get(k)!$none; <v };
f=remiss(m:@($str:i64);k:$str):i64!$none{ let v=mt miss(m;k){$ok:v v;$err:e <e}; <v };
f=remissx(m:@($str:i64);k:$str):i64!$none{ <mt miss(m;k){$ok:v v;$err:e e} };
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
cat > same.tk <<'EOF2'
m=same;
i=io:std.io;
i=file:std.file;
t=$serr{$bad:$str;$num:i64};
f=ft(n:i64):$str!$str{ if(n>0){<$err("x\(n)")}; <"t\(n)" };
f=fi(n:i64):i64!i64{ if(n>0){<$err(n+70)}; <n };
f=ff(n:i64):f64!f64{ if(n>0){<$err(1.5)}; <2.5 };
f=fb(n:i64):i64!$str{ if(n>0){<$err("b\(n)")}; <n };
f=viamt(s:$serr):$str!$str{ <mt s{$bad:m m;$num:k "n\(k)"} };
f=vialet(s:$serr):$str!$str{ let r=mt s{$bad:m m;$num:k "n\(k)"}; <r };
f=num(s:$serr):i64!i64{ <mt s{$bad:m 1;$num:k k} };
f=rd(p:$str):$str!$str{ <mt file.read(p){$ok:v v;$notfound:m "gone";$permission:m m;$io:m m;$invalid:m m;$isdir:m m;$notregular:m m;$symlink:m m;$toolarge:m m;$nomem:m m;$badarg:m m} };
f=rs(p:$str):$str!$str{ <mt file.read(p){$ok:v "read";$notfound:m m;$permission:m m;$io:m m;$invalid:m m;$isdir:m m;$notregular:m m;$symlink:m m;$toolarge:m m;$nomem:m m;$badarg:m m} };
f=ss(n:i64):$str!$str{ <mt ft(n){$ok:v v;$err:e e} };
f=sl(n:i64):$str!$str{ let r=ft(n); <mt r{$ok:v v;$err:e e} };
f=sx(n:i64):$str!$str{ <mt ft(n){$ok:v v;$err:e $err(e)} };
f=ii(n:i64):i64!i64{ <mt fi(n){$ok:v v;$err:e e} };
f=gg(n:i64):f64!f64{ <mt ff(n){$ok:v v;$err:e e} };
f=bb(n:i64):i64!$str{ <mt fb(n){$ok:v v;$err:e e} };
f=ps(r:$str):i64{ io.println(r); <0 };
f=main():i64{
  ps(mt viamt($serr{$bad:"q"}){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt vialet($serr{$bad:"q"}){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt viamt($serr{$num:5}){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt num($serr{$num:4}){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt rd("no-such"){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt rs("no-such"){$ok:v "ok \(v.len>0)";$err:e "err"});
  ps(mt ss(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt sl(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt ss(0){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt sx(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt ii(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt gg(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  ps(mt bb(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  let c=fn(n:i64):i64!i64{ <mt fi(n){$ok:v v;$err:e e} };
  ps(mt c(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  let d=fn(n:i64):i64!$str{ <mt fb(n){$ok:v v;$err:e e} };
  ps(mt d(3){$ok:v "ok \(v)";$err:e "err \(e)"});
  <0
};
EOF2
cat > want_same.txt <<'EOF2'
[same]ok q
ok q
ok n5
[same]ok 4
ok gone
[same]ok true
[same]ok x3
[same]ok x3
ok t0
err x3
[same]ok 73
[same]ok 1.5
[neg]err b3
[same]ok 73
[neg]err b3
EOF2
cat > ret.tk <<'EOF2'
m=ret;
i=io:std.io;
f=bs(n:i64):i64!$str{ if(n>0){<$err("x\(n)")}; <n };
f=bi(n:i64):i32!i64{ if(n>0){<$err(n)}; <1 as i32 };
f=ba(n:i64):@(i64)!i64{ if(n>0){<$err(n-4)}; <@(1;2) };
f=bb(n:i64):i64!bool{ if(n>0){<$err(true)}; <n };
f=bd(n:i64):$str!f64{ if(n>0){<$err(1.5)}; <"s" };
f=a(n:i64):i64!$str{ let v=mt bs(n){$ok:v v;$err:e <e};<v };
f=al(n:i64):i64!$str{ let r=bs(n); let e="shadow"; let v=mt r{$ok:v v;$err:e <e};<v+e.len };
f=az(n:i64):i64!$str{ let w=mt bs(n){$ok:v "none";$err:e e}; let u=bs(n); if(n>90){<$err(w)}; let v=mt bs(n){$ok:v v;$err:z <z};<v };
f=b(n:i64):i32!i64{ let v=mt bi(n){$ok:v v;$err:e <e};<v };
f=c(n:i64):@(i64)!i64{ let v=mt ba(n){$ok:v v;$err:e <e};<v };
f=d(n:i64):i64!bool{ let v=mt bb(n){$ok:v v;$err:e <e};<v };
f=g(n:i64):$str!f64{ let v=mt bd(n){$ok:v v;$err:e <e};<v };
f=ms(m:@($str:i64);k:$str):i64!$none{ let v=m.get(k)!$none; <v };
f=mr(m:@($str:i64);k:$str):i64!$none{ let v=mt ms(m;k){$ok:v v;$err:e <e}; <v };
f=main():i64{
 io.println(mt a(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt a(0){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt al(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt al(0){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt az(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt b(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt b(0){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt d(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt g(3){$ok:v "ok \(v)";$err:e "err \(e)"});
 io.println(mt g(0){$ok:v "ok \(v)";$err:e "err \(e)"});
 let m=@("a":0);
 io.println(mt mr(m;"zz"){$ok:v "ok \(v)";$err:e "miss"});
 io.println(mt mr(m;"a"){$ok:v "ok \(v)";$err:e "miss"});
 io.println(mt c(4){$ok:v "ok \(v.len)";$err:e "err \(e)"});
 io.println(mt c(5){$ok:v "ok \(v.len)";$err:e "err \(e)"});
 io.println(mt c(0){$ok:v "ok \(v.len)";$err:e "err \(e)"});
 <0};
EOF2
cat > want_ret.txt <<'EOF2'
[neg]err x3
ok 0
[neg]err x3
ok 6
[neg]err x3
[neg]err 3
ok 1
[neg]err true
[neg]err 1.5
ok s
[neg]miss
ok 0
[neg]err 0
[neg]err 1
ok 2
EOF2
check() {   # check <program> <want file> <flags>
    local n=0 want neg rc
    rm -f bin
    if ! "${TKC}" --allow-all $3 "$1.tk" -o bin >build.log 2>&1 || [ ! -x bin ]; then
        echo "FAIL $1 $3: build"; head -c 900 build.log; echo; FAIL=$((FAIL + 1)); return
    fi
    ./bin > got.txt 2>&1; rc=$?
    expect "$1 $3 exit status" "${rc}" "0"
    while IFS= read -r want; do
        n=$((n + 1)); neg=""
        case "${want}" in '['*']'*) neg="${want%%]*}] "; want="${want#*]}";; esac
        expect "${neg}$1 $3 ${n}: ${want}" "$(sed -n "${n}p" got.txt)" "${want}"
    done < "$2"
}
narrow() {   # narrow <T> <an ok value>
    cat > "narrow_$1.tk" <<EOF2
m=a;
i=io:std.io;
t=\$rec{b:u8;n:i64;s:\$str};
t=\$sm{\$a:i64;\$b:\$str};
f=r(x:i64):$1!\$rec{if(x>3){<\$rec{b:200 as u8;n:x;s:"s\\(x)"}};<$2 as $1};
f=q(x:i64):$1!\$sm{if(x>3){<\$sm{\$b:"b\\(x)"}};<$2 as $1};
f=g(x:i64):$1!\$rec{<mt r(x){\$ok:v v;\$err:e e}};
f=gl(x:i64):$1!\$rec{let z=r(x);let w=mt r(77){\$ok:v 0;\$err:e e.n};<mt z{\$ok:v v;\$err:e e}};
f=gn(x:i64):$1!\$rec{<mt r(x){\$ok:v v;\$err:e \$rec{b:7 as u8;n:e.b as i64;s:"\\(e.n)\\(e.s)"}}};
f=gv(x:i64):$1!\$rec{<mt q(x){\$ok:v v;\$a:n \$rec{b:7 as u8;n:n;s:"a"};\$b:t \$rec{b:7 as u8;n:1;s:t}}};
f=gs(x:i64):$1!\$sm{<mt q(x){\$ok:v v;\$err:e e}};
f=h(x:i64):$1!\$str{<mt r(x){\$ok:v v;\$err:e \$err(e.s)}};
f=all(x:i64):$1!\$rec{<mt r(x){\$ok:v \$rec{b:1 as u8;n:x;s:"no"};\$err:e e}};
f=p(x:i64):void{
io.println(mt g(x){\$ok:v "\\(v)";\$err:e "err \\(e.b) \\(e.n) \\(e.s)"});
io.println(mt gl(x){\$ok:v "\\(v)";\$err:e "err \\(e.b) \\(e.n) \\(e.s)"});
io.println(mt gn(x){\$ok:v "\\(v)";\$err:e "err \\(e.b) \\(e.n) \\(e.s)"});
io.println(mt gv(x){\$ok:v "\\(v)";\$err:e "err \\(e.b) \\(e.n) \\(e.s)"});
io.println(mt gs(x){\$ok:v "\\(v)";\$err:e mt e{\$a:n "a";\$b:t "b \\(t)"}});
io.println(mt h(x){\$ok:v "\\(v)";\$err:e "err \\(e)"});
io.println(mt all(x){\$ok:v "\\(v)";\$err:e "err \\(e.b) \\(e.n) \\(e.s)"})};
f=main():i64{p(1);p(9);<0};
EOF2
    { for k in 1 2 3 4 5 6; do echo "$2"; done
      printf '%s\n' 'err 1 1 no' 'err 200 9 s9' 'err 200 9 s9' 'err 7 200 9s9' \
          'err 7 1 b9' 'b b9' 'err s9' 'err 200 9 s9'; } > "want_$1.txt"
}
narrow u8 200; narrow i16 30000; narrow i32 2000000000; narrow u32 4000000000; narrow i64 5000000000
for opt in -O0 -O2; do for ty in u8 i16 i32 u32 i64; do
    check "narrow_${ty}" "want_${ty}.txt" "${opt}"
done; done

for opt in "" -O2; do
    check p want.txt "${opt}"
    check same want_same.txt "${opt}"
    check ret want_ret.txt "${opt}"
done
echo "C2661: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
