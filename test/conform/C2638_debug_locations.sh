#!/usr/bin/env bash
# C2638_debug_locations.sh -- a `tkc -g` binary carries debug info: every
# instruction of a user function has a source location (story 127.667).
#
# THE DEFECT.  Story 76.1.5 gave each f= define a DISubprogram and gave no
# instruction a location.  LLVM's verifier refuses a call between two
# functions with debug info that has none, so clang printed "inlinable
# function call in a function with debug info must have a !dbg location"
# and "ignoring invalid debug info" and dropped ALL of the module's DWARF:
# any program that called one of its own functions was undebuggable.
#
# NOW: each statement's instructions carry a !DILocation with its line and
# column (src/llvm.c attach_debug_locs).  Lifted closures and adapters have no
# subprogram and so no locations.
#
# Every tkc run is under conform_timing.sh's hang guard: the pass walks the
# module text, and an early draft of it did not terminate.
#
# Negative control: TKC=<integrate/wave-gg-1223 ebde33c0's toke> -- 1, 2, 3,
# 4, 5 and 7 (and 8, where a dwarfdump exists) are red; 6 and 9 are green on both.
#
# Cases 10-12 hold it for the return slots of 127.236 and the let-bound `!` of
# 127.665, which reached the tree beside it (integrate/wave-ii-1224); all three
# are red on integrate/wave-hh-1223 (cc97a61a).
#
# Story: 127.667

set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/toke}"
. "${REPO_ROOT}/test/conform_timing.sh"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d)"; trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

# build <src> [flags...] -- "build=<rc> dbg=<ok|dropped> out=<stdout> rc=<rc>"
build() {
    local src="$1" out rc brc d=ok; shift
    rm -rf b b.dSYM
    tk_build "${TKC}" --allow-all -g "$@" --out b "${src}" >b.log 2>&1; brc=$?
    grep -qE 'invalid debug info|must have a !dbg' b.log && d=dropped
    out="$(tk_run ./b 2>/dev/null | tr '\n' '|'; exit "${PIPESTATUS[0]}")"; rc=$?
    echo "build=${brc} dbg=${d} out=${out} rc=${rc}"
}

cat > a.tk <<'EOT'
m=a;
f=sq(a:i64):i64{<a*a};
f=main():i64{
  let s=mut.0;
  lp(let i=0;i<3;i=i+1){
    s=s+sq(i)
  };
  if(s==5){
    <s+sq(1)
  }el{
    <sq(3)
  }
};
EOT
expect "1 user calls: clang keeps the debug info at -O0" "$(build a.tk -O0)" "build=0 dbg=ok out= rc=6"
expect "2 ... and at -O2" "$(build a.tk -O2)" "build=0 dbg=ok out= rc=6"

# locs <ll> -- "bare=<n> lines=<line of each user call, in order>", where bare
# counts the non-alloca instructions of functions with a subprogram that have
# no location.
cat > locs.py <<'EOP'
import re, sys
t = open(sys.argv[1]).read()
loc = {m[0]: m[1] for m in re.findall(r'^!(\d+) = !DILocation\(line: (\d+)', t, re.M)}
bare, lines, on = 0, [], False
for l in t.split('\n'):
    if l.startswith('define '): on = ' !dbg !' in l
    elif l.startswith('}'): on = False
    elif on and l.startswith('  ') and not l.lstrip().startswith(';'):
        m = re.search(r', !dbg !(\d+)', l)
        if not m: bare += ' = alloca ' not in l
        if '@a_sq(' in l: lines.append(loc.get(m[1], '?') if m else '-')
print('bare=%d lines=%s' % (bare, ','.join(lines)))
EOP
rm -f a.ll; tk_build "${TKC}" -g --emit-llvm --out a.ll a.tk >/dev/null 2>&1
expect "3 every instruction is located, each call at its own line" \
    "$(python3 locs.py a.ll 2>&1)" "bare=0 lines=6,9,11"
expect "4 the loop's back edge is at the lp line, not the body's last" \
    "$(python3 - <<'EOP'
import re
t = open('a.ll').read()
loc = dict(re.findall(r'^!(\d+) = !DILocation\(line: (\d+)', t, re.M))
n = re.findall(r'^  br label %loop_hdr\d+(?:, !dbg !(\d+))?', t, re.M)
print(' '.join(loc.get(x, '-') for x in n))
EOP
)" "5 5"

cat > c.tk <<'EOT'
m=c;
i=io:std.io;
i=str:std.str;
t=$bad{code:i64};
f=half(n:i64):i64!$bad{if(n%2==1){<$bad{code:n}};<n/2};
f=twice(g:(i64):i64;x:i64):i64{<g(g(x))};
f=tag(n:i64):str{<mt half(n){$ok:v "ok \(v)";$err:e "bad \(e.code)"}};
f=main():i64{
  let k=3;
  io.println(tag(8));
  io.println(tag(7));
  io.println("t \(twice(fn(x:i64):i64{<x+k};1))");
  lp(let i=0;i<4;i=i+1){if(i==2){br};io.println(tag(i))};
  <0
};
EOT
expect "5 closures, unions, matches, interpolation and loops" "$(build c.tk)" \
    "build=0 dbg=ok out=ok 4|bad 7|t 7|ok 0|bad 1| rc=0"

strip_dbg() { sed -E 's/,? !dbg ![0-9]+//' "$1" | grep -vE '^(!|;|$)'; }
rm -f c0.ll c1.ll
tk_build "${TKC}" --emit-llvm --out c0.ll c.tk >/dev/null 2>&1
tk_build "${TKC}" -g --emit-llvm --out c1.ll c.tk >/dev/null 2>&1
expect "6 -g changes no instruction, and a build without it has no location" \
    "$( [ -s c0.ll ] && [ "$(strip_dbg c0.ll)" = "$(strip_dbg c1.ll)" ] && echo same) $(grep -cE '!dbg|DILocation|tk\.dbg' c0.ll) $(grep -c 'tk\.dbg' c1.ll)" \
    "same 0 0"

# DILocation's column is 16 bits; a one-line program is longer than that.
python3 - > w.tk <<'EOP'
print('m=w;f=sq(a:i64):i64{<a*a};f=main():i64{let s=mut.0;' + 's=s+1;' * 12000 + '<sq(s-11997)};')
EOP
expect "7 a one-line program with columns past 65535 builds" "$(build w.tk)" "build=0 dbg=ok out= rc=9"

DD=""
# 127.742: libdwarf installs another program named dwarfdump
for d in "$(xcrun -f dwarfdump 2>/dev/null)" dwarfdump llvm-dwarfdump llvm-dwarfdump-{21,20,19,18,17,16,15,14}; do
    if [ -z "${DD}" ] && [ -n "$d" ] && command -v "$d" >/dev/null 2>&1 \
        && "$d" --version 2>/dev/null | grep -i llvm >/dev/null; then DD="$d"; fi
done
if [ -n "${DD}" ]; then
    build a.tk -O0 >/dev/null
    obj=b; [ -d b.dSYM ] && obj=b.dSYM
    "${DD}" --debug-info "${obj}" > dw.txt 2>&1
    expect "8 the binary's DWARF names the user functions" \
        "$(grep -cE 'DW_AT_name.*"(a_sq|tk_main)"' dw.txt)" "2"
else
    echo "NOTE case 8 not run: no LLVM dwarfdump on this host"
fi

printf 'm=e;\nf=main():i64{<4};\n' > e.tk
expect "9 control: a program with no user call" "$(build e.tk)" "build=0 dbg=ok out= rc=4"

# 127.236's return slots (@f.rs, the forwarding call, the slot alloca) and
# 127.665's let-bound `!` emit instructions of their own; all are located, and
# the null-slot wrapper @f, which has no subprogram, is left alone.
cat > d.tk <<'EOT'
m=d;
i=io:std.io;
t=$pt{x:i64;y:i64};
t=$sh{$sq:i64;$ci:i64};
t=$bad{code:i64};
f=mk(a:i64):$pt{<$pt{x:a;y:a+1}};
f=fwd(a:i64):$pt{<mk(a*2)};
f=down(n:i64;a:i64):$pt{if(n==0){<$pt{x:a;y:0}};<down(n-1;a+n)};
f=shape(n:i64):$sh{if(n%2==0){<$sh{$sq:n}};<$sh{$ci:n}};
f=area(s:$sh):i64{<mt s{$sq:v v*v;$ci:v v*3}};
f=half(n:i64):i64!$bad{if(n%2==1){<$bad{code:n}};<n/2};
f=pt2(n:i64):$pt!$bad{if(n<0){<$bad{code:n}};<$pt{x:n;y:n+5}};
f=sum(n:i64):i64!$bad{
  let r=half(n);
  let o=half(8);
  let p=fwd(3);
  let q=pt2(n-10);
  let v=r!$bad;
  let w=q!$bad;
  <v+p.x+mk(4).y+w.y+(o!$bad)
};
f=keep(n:i64):$pt!$bad{let q=pt2(n);let w=q!$bad;<w};
f=show(n:i64):str{<mt sum(n){$ok:v "ok \(v)";$err:e "bad \(e.code)"}};
f=main():i64{
  io.println(show(0));
  io.println(show(3));
  io.println(show(10));
  io.println("s \(area(shape(4))) \(area(shape(5))) \(down(4;1).x)");
  let k=mut.mk(1);
  lp(let i=0;i<5;i=i+1){k=fwd(k.x)};
  io.println("k \(k.x) \(k.y)");
  io.println(mt keep(7){$ok:p "p \(p.x) \(p.y)";$err:e "e \(e.code)"});
  <0
};
EOT
DWANT="build=0 dbg=ok out=bad -10|bad 3|ok 25|s 16 15 11|k 32 33|p 7 12| rc=0"
expect "10 return slots and let-bound '!': clang keeps the debug info at -O0" "$(build d.tk -O0)" "${DWANT}"
expect "11 ... and at -O2" "$(build d.tk -O2)" "${DWANT}"
rm -f d.ll
tk_build "${TKC}" -g --emit-llvm --out d.ll d.tk >/dev/null 2>&1
expect "12 ... every instruction is located, in @f.rs and at a slot's call site" \
    "$(python3 - d.ll <<'EOP'
import re, sys
scoped = rs = slots = bound = missing = 0
for l in open(sys.argv[1]):
    if l.startswith('define '):
        scoped = '!dbg !' in l
        rs += scoped and '.rs(' in l
    elif l.startswith('}'):
        scoped = 0
    elif re.match(r'  (%|[a-z])', l):
        slots += '127.236 return slot' in l
        bound += '127.665' in l
        if scoped and ' alloca ' not in l and '!dbg !' not in l:
            missing += 1
print('rs=%d slots=%s bound=%s missing=%d' % (rs, slots > 0, bound > 0, missing))
EOP
)" "rs=4 slots=True bound=True missing=0"

echo "C2638: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
