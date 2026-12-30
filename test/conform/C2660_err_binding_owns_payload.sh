#!/usr/bin/env bash
# C2660_err_binding_owns_payload.sh — an `$err:e` binding keeps the error it
# was bound to, and an error literal reads its fields before it takes the
# thread's error box (stories 127.683 and 127.630).
#
# THE DEFECT, one root cause.  Every raise on a thread reuses ONE error box
# (127.109), and an `$err:e` arm bound `e` as that box's address.
#   127.630  `$err:e <$serr{$bad:e.msg}` took (and zeroed) the box for the new
#            error BEFORE it read `e.msg` out of the old one: "" at the caller.
#            A field value that calls a raising function wrote over the
#            half-built error the same way (code 103 for 3).
#   127.683  any later raise rewrote an `e` the program still held: three
#            errors appended to an array read 3 3 3, a closure over `e`
#            answered for a later error, and a callee given `e` read its own.
# A std error's message had a longer fuse: it lives in an 8-slot ring
# (tk_err_msg), so a kept `e.msg` read another error's text 8 raises later.
#
# THE FIX.  An error literal computes its fields, then takes the box.  The arm
# gives `e` what its body needs (llvm.c, emit_err_bind): a frame copy when it
# is read after a possible raise, a heap copy when it leaves the arm, its own
# copy of a ring message when a str is read out of it -- and nothing when it
# does none of these.
#
# ALSO ASSERTED: an arm that ignores `e`, reads its scalars, reads it after
# another raise, or re-raises it (`<e`) allocates nothing per error (C019's
# property), measured with TK_MEM_STATS (Darwin).
#
# Negative control: the parent (a48914e2) fails every case marked [neg]; TKC=
# its tkc shows it.  Unmarked cases pin what already worked.
#
# Stories: 127.683, 127.630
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
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2660_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

cat > p.tk <<'EOF2'
m=p;
i=io:std.io;
i=toml:std.toml;
i=file:std.file;
t=$serr{$bad:$str;$num:i64;$frac:f64};
t=$rec{code:i64;msg:$str};
t=$out{$inner:$rec;$other:i64};
t=$wide{a:i64;b:$str;c:f64;d:i64;e:i64;f:i64;g:i64;h:i64;i:i64;j:$str};
t=$holder{why:$rec;n:i64};
f=bad(n:i64):i64!$rec{ if(n>0){<$rec{code:n;msg:"m\(n)"}}; <0-n };
f=wd(n:i64):i64!$wide{ if(n>0){<$wide{a:n;b:"b\(n)";c:1.5;d:1;e:2;f:3;g:4;h:5;i:6;j:"j\(n)"}}; <0 };
f=sumf(n:i64):i64!$serr{ if(n==1){<$serr{$bad:"s\(n)"}}; if(n==2){<$serr{$frac:2.25}}; if(n>2){<$serr{$num:n}}; <0 };
f=scal(n:i64):i64!i64{ if(n>0){<$err(n)}; <0 };
f=text(n:i64):i64!$str{ if(n>0){<$err("t\(n)")}; <0 };
f=noise():i64{ <mt bad(99){$ok:v v;$err:z z.code} };
f=ld(x:$str):i64!$serr{ let v=mt toml.load(x){$ok:d 1;$err:e <$serr{$bad:e.msg}}; <v };
f=ldi(x:$str):i64!$serr{ let v=mt toml.load(x){$ok:d 1;$err:e <$serr{$bad:"\(e.msg)"}}; <v };
f=lds(x:$str):i64!$serr{ mt toml.load(x){$ok:d <1;$err:e <$serr{$bad:e.msg}}; <0 };
f=conv(n:i64):i64!$serr{ let v=mt bad(n){$ok:d 1;$err:e <$serr{$num:e.code}}; <v };
f=lit(n:i64):i64!$rec{ if(n>0){<$rec{code:n;msg:mt bad(n+100){$ok:v "ok";$err:e e.msg}}}; <0 };
f=nest(n:i64):i64!$out{ let v=mt bad(n){$ok:d d;$err:e <$out{$inner:e}}; <v };
f=again(n:i64):i64!$rec{ let v=mt bad(n){$ok:d d;$err:e <mt bad(77){$ok:a e;$err:z e}}; <v };
f=hold(n:i64):$holder{ <mt bad(n){$ok:v $holder{why:$rec{code:0;msg:""};n:0};$err:e $holder{why:e;n:noise()}} };
f=show(e:$serr):$str{ let q=noise(); let z=mt sumf(9){$ok:v 0;$err:x 1}; <mt e{$bad:m "bad[\(m)]";$num:k "num[\(k)]";$frac:g "frac[\(g)]"} };
f=after(e:$rec):i64{ let q=noise(); <e.code };
f=main():i64{
  io.println(mt ld("x = = 1"){$ok:v "ok";$err:e show(e)});
  io.println(mt ldi("x = = 1"){$ok:v "ok";$err:e show(e)});
  io.println(mt lds("x = = 1"){$ok:v "ok";$err:e show(e)});
  io.println(mt conv(42){$ok:v "ok";$err:e show(e)});
  io.println(mt sumf(2){$ok:v "ok";$err:e show(e)});
  io.println(mt lit(3){$ok:v "ok";$err:e "lit \(e.code) \(e.msg)"});
  let es=mut.@();
  lp(let i=1;i<4;i=i+1){ es=es.append(mt bad(i){$ok:v $rec{code:0;msg:""};$err:e e}) };
  io.println("array \(es.get(0).code) \(es.get(1).code) \(es.get(2).code) \(es.get(0).msg)");
  let g=mt bad(5){$ok:v fn():i64{<0};$err:e fn():i64{<e.code}};
  let later=bad(9);
  io.println("closure \(g())");
  io.println(mt nest(6){$ok:v "ok";$err:e mt e{$inner:r "inner \(r.code) \(r.msg)";$other:k "other"}});
  io.println(mt again(7){$ok:v "ok";$err:e "again \(e.code) \(e.msg)"});
  let h1=hold(11); let h2=hold(12);
  io.println("record \(h1.why.code) \(h1.why.msg) \(h2.why.code)");
  io.println("callee \(mt bad(4){$ok:v 0;$err:e after(e)})");
  io.println("order \(mt bad(12){$ok:v 0;$err:e mt bad(13){$ok:v v;$err:z z.code+e.code*100}})");
  let r=wd(3); let q=wd(4);
  io.println("bound \(mt r{$ok:v 0;$err:e mt q{$ok:v 0;$err:z z.a+e.a*10}})");
  let ws=mut.@();
  ws=ws.append(mt r{$ok:v $wide{a:0;b:"";c:0.0;d:0;e:0;f:0;g:0;h:0;i:0;j:""};$err:e e});
  ws=ws.append(mt q{$ok:v $wide{a:0;b:"";c:0.0;d:0;e:0;f:0;g:0;h:0;i:0;j:""};$err:e e});
  io.println("wide \(ws.get(0).a) \(ws.get(0).c) \(ws.get(0).i) \(ws.get(0).j) \(ws.get(1).j)");
  io.println(mt scal(6){$ok:v "ok";$err:e "scalar \(noise()) \(e)"});
  io.println(mt text(6){$ok:v "ok";$err:e "str \(noise()) \(e)"});
  let first=mt toml.load("x = = 1"){$ok:v "";$err:e e.msg};
  let flat=mt file.read("/nonexistent/c2660"){$ok:v v;$notfound:m m;$permission:m m;$io:m m;$invalid:m m;$isdir:m m;$notregular:m m;$symlink:m m;$toolarge:m m;$nomem:m m;$badarg:m m};
  let kept=toml.load("x = = 1");
  lp(let i=0;i<20;i=i+1){ let n=mt toml.load("[[["){$ok:v 0;$err:e 1} };
  io.println("ring \(first)");
  io.println("ringflat \(flat)");
  io.println(mt kept{$ok:v "ok";$err:e "ringlet \(e.msg)"});
  <0
};
EOF2
cat > want.txt <<'EOF2'
[neg]bad[line 1: missing value]
[neg]bad[line 1: missing value]
[neg]bad[line 1: missing value]
[neg]num[42]
[neg]frac[2.25]
[neg]lit 3 m103
[neg]array 1 2 3 m1
[neg]closure 5
[neg]inner 6 m6
[neg]again 7 m7
[neg]record 11 m11 12
[neg]callee 4
[neg]order 1213
[neg]bound 34
[neg]wide 3 1.5 6 j3 j4
scalar 99 6
str 99 t6
[neg]ring line 1: missing value
[neg]ringflat file.read: file not found: /nonexistent/c2660
[neg]ringlet line 1: missing value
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

# ── What the arm does NOT need costs nothing.  IR: no copy at all for an arm
#    that ignores `e` or reads a scalar first; a frame copy, not a heap one,
#    for a read after a raise. ──
cat > q.tk <<'EOF2'
m=q;
i=io:std.io;
i=env:std.env;
t=$rec{code:i64;n:i64};
f=bad(n:i64):i64!$rec{ if(n>=0){<$rec{code:n;n:1}}; <n };
f=ign(n:i64):i64{ <mt bad(n){$ok:v v;$err:e 1} };
f=fld(n:i64):i64{ <mt bad(n){$ok:v v;$err:e e.code} };
f=seq(n:i64):i64{ <mt bad(n){$ok:v v;$err:e ign(n)+e.code} };
f=rer(n:i64):i64!$rec{ let v=mt bad(n){$ok:v v;$err:e <e}; <v };
f=ret(n:i64):i64!$rec{ let v=mt bad(n){$ok:v v;$err:e <mt bad(3){$ok:a e;$err:z e}}; <v };
f=main():i64{
  let k=env.getint("PAT_N";10);
  let acc=mut.0;
  lp(let i=0;i<k;i=i+1){ acc=acc+ign(i)+fld(i)+seq(i)+(mt rer(i){$ok:v 0;$err:e e.code}) };
  io.println("\(acc) \(mt ret(5){$ok:v 0;$err:e e.code})");
  <0
};
EOF2
if ! "${TKC}" --allow-all q.tk -o q >build.log 2>&1 || ! "${TKC}" --allow-all --emit-llvm q.tk >q.ll 2>/dev/null; then
    echo "FAIL build q"; head -c 900 build.log; echo; FAIL=$((FAIL + 1))
else
    body() { sed -n "/^define .*@q_$1(/,/^}/p" q.ll; }
    count() { body "$1" | grep -c "call .*@tk_err_$2("; }
    expect "ignored binding: no copy"   "$(count ign '[cko][a-z]*')" "0"
    expect "scalar field read: no copy" "$(count fld '[cko][a-z]*')" "0"
    expect "[neg] read after a raise: a frame copy" "$(count seq keep) $(count seq copy)" "1 0"
    expect "[neg] a binding that leaves its arm: a heap copy" "$(count ret copy)" "1"
    # per i: 1 + i + (1+i) + i, summed over 0..9 = 20 + 3*45
    expect "[neg] values at N=10" "$(PAT_N=10 ./q)" "155 5"
    m1="$(TK_MEM_STATS=1 PAT_N=10 ./q 2>&1 >/dev/null | sed -n 's/.*malloc_calls=\([0-9a-z]*\).*/\1/p')"
    m2="$(TK_MEM_STATS=1 PAT_N=100000 ./q 2>&1 >/dev/null | sed -n 's/.*malloc_calls=\([0-9a-z]*\).*/\1/p')"
    if [ "${m1}" = "na" ]; then echo "SKIP allocation count (TK_MEM_STATS reports na here)"
    else expect "allocations constant in the number of errors (${m1:-none})" "${m2:-none}" "${m1:-missing}"; fi
fi

echo "C2660: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
