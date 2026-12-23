#!/usr/bin/env bash
# C2483_sc_join_every_exit.sh — an `sc` block joins and frees its tasks on
# every edge that leaves it (story 127.571, ADR-0017 D2.1; memory-model 3.3).
#
# WHAT THIS CHECKS:
#   1. in the IR, for a fall-through, `<` in the block, `<` in a nested block,
#      `<` in an mt arm, `!` propagation, `br` out of an enclosing `lp` and a
#      nested scope: a path walk over the emitted blocks finds every scope
#      closed exactly once before each `ret`, and never closed twice;
#   2. at run time, each of those exits still runs the block's unread task
#      before control goes on (the task writes a file the parent then reads),
#      and an early `!` keeps the propagated error although the close runs
#      tasks that raise errors of their own;
#   3. a nested sc on one worker and on none completes (helping join);
#   4. 1000 tasks in one scope and 6000 in one process (std.task's limits are
#      256 and 4096).
#
# Negative control: on ebde33c0 every build stops with E9036.  With the
# tk_sc_close calls deleted from the IR, the walk in check 1 reports each ret.
#
# Story: 127.571
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
STDLIB_DIR="${STDLIB_DIR:-${REPO_ROOT}/src/stdlib}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2483_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1

echo "C2483: the join on every exit edge of an sc block (127.571)"
echo "-----------------------------------------------------------"
cat > x.tk <<'TOKE'
m=x;
i=io:std.io;
i=fl:std.file;
t=$e{code:i64};
f=mark(p:str):bool{let r=mt bad(9){$ok:v v;$err:e 0};<mt fl.write(p;"x"){$ok:v true;$err:e false}};
f=bad(x:i64):i64!$e{if(x>4){<$e{code:x}};<x};
f=fall(p:str):i64{sc{sc mark(p)};<1};
f=early(p:str;x:i64):i64{sc{sc mark(p);if(x>0){<2}};<3};
f=nest(p:str;x:i64):i64{sc{sc mark(p);sc{sc mark("\(p)i");if(x>0){<4}}};<5};
f=arm(p:str;x:i64):i64{sc{sc mark(p);let v=mt bad(x){$ok:v v;$err:e <6};let q=v};<7};
f=prop(p:str;x:i64):i64!$e{sc{sc mark(p);let v=bad(x)!$e;let q=v};<8};
f=brk(p:str):i64{let n=mut.0;lp(let i=0;i<5;i=i+1){sc{sc mark("\(p)\(i)");if(i==2){br}};n=n+1};<n};
f=has(p:str):str{<if(fl.exists(p)){"+"}el{"-"}};
f=main():i64{
  io.println("\(fall("f1"))\(has("f1"))");
  io.println("\(early("e1";1))\(has("e1")) \(early("e2";0))\(has("e2"))");
  io.println("\(nest("n1";1))\(has("n1"))\(has("n1i")) \(nest("n2";0))\(has("n2"))\(has("n2i"))");
  io.println("\(arm("a1";7))\(has("a1")) \(arm("a2";1))\(has("a2"))");
  io.println(mt prop("p1";7){$ok:v "ok\(v)";$err:e "err\(e.code)"});io.println(has("p1"));
  io.println(mt prop("p2";1){$ok:v "ok\(v)";$err:e "err\(e.code)"});io.println(has("p2"));
  io.println("\(brk("b"))\(has("b0"))\(has("b1"))\(has("b2"))\(has("b3"))");
  <0
};
TOKE
cat > walk.py <<'PY'
import re, sys
want = {"x_fall", "x_early", "x_nest", "x_arm", "x_prop", "x_brk"}
seen, bad, rets = set(), [], 0
for m in re.finditer(r"^define [^\n]*@(\w+)\([^\n]*\{\n(.*?)^\}", open(sys.argv[1]).read(), re.S | re.M):
    fn, body = m.groups()
    if "@tk_sc_open()" not in body: continue
    seen.add(fn)
    blocks, cur = {}, None
    for ln in body.split("\n"):
        l = re.match(r"([\w.]+):", ln)
        if l: cur = l.group(1); blocks[cur] = []
        elif cur is not None: blocks[cur].append(ln)
    slot = {}
    first = next(iter(blocks))
    work, done = [(first, ())], set()
    while work:
        b, st = work.pop()
        if (b, st) in done: continue
        if len(st) > 4: bad.append("%s/%s: ret with an unbounded nest: a loop opens and never closes" % (fn, b)); continue
        done.add((b, st)); st = list(st)
        for ln in blocks[b]:
            o = re.search(r"%(t\d+) = call i64 @tk_sc_open\(\)", ln)
            if o: st.append(o.group(1))
            if "@tk_sc_close(" in ln:
                c = re.search(r"i64 %(t\d+)\)", ln).group(1)
                if c not in st: bad.append("%s/%s: closes %s, not open here" % (fn, b, c))
                elif st[-1] != c: bad.append("%s/%s: closes %s out of order" % (fn, b, c))
                if c in st: st.remove(c)
            if re.match(r"\s*ret ", ln):
                rets += 1
                if st: bad.append("%s/%s: ret with %s open" % (fn, b, st))
            for t in re.findall(r"label %([\w.]+)", ln): work.append((t, tuple(st)))
if not want <= seen: bad.append("functions without a scope: %s" % sorted(want - seen))
print("\n".join(bad) if bad else "OK %d" % rets)
PY
"${TKC}" x.tk --emit-llvm -o x.ll >ll.out 2>&1
r="$(python3 walk.py x.ll 2>&1)"
grep -v 'call void @tk_sc_close' x.ll > noclose.ll 2>/dev/null
c="$(python3 walk.py noclose.ll 2>&1 | grep -c 'ret with')"
case "${r}" in
  OK*) if [ "${c}" -ge 6 ]; then pass "IR: every ret has closed every scope once (${r#OK } path ends; ${c} reported with the closes removed)"
       else fail "the walk does not see removed closes (${c})"; fi ;;
  *) fail "IR walk: $(echo "${r}" | head -c 500) $(head -c 200 ll.out)" ;;
esac

cat > want <<'T'
1+
2+ 3+
4++ 5++
6+ 7+
err7
+
ok8
+
2+++-
T
"${TKC}" --allow-all x.tk -o x.bin >bld.out 2>&1 || fail "build: $(head -c 300 bld.out)"
for n in "" 0 1; do
  rm -rf run; mkdir run
  (cd run && TK_SC_WORKERS="${n}" ../x.bin >../got 2>&1); rc=$?
  if [ "${rc}" -eq 0 ] && cmp -s want got; then pass "every exit joins its tasks, TK_SC_WORKERS='${n}'"
  else fail "exits, TK_SC_WORKERS='${n}' rc=${rc}: $(diff want got | head -c 400)"; fi
done

cat > n.tk <<'TOKE'
m=n;
i=io:std.io;
f=tree(d:i64):i64{if(d==0){<1};let r=mut.0;sc{let a=sc tree(d-1);let b=sc tree(d-1);r=a()+b()};<r};
f=id(x:i64):i64{<x};
f=main():i64{
  io.println("\(tree(9))");
  let t=mut.0;
  sc{let hs=mut.@(sc():i64);lp(let i=0;i<1000;i=i+1){hs=hs.append(sc id(i))};
     lp(let i=0;i<hs.len;i=i+1){t=t+hs.get(i)()}};
  io.println("\(t)");
  t=0;
  lp(let k=0;k<30;k=k+1){sc{let hs=mut.@(sc():i64);lp(let i=0;i<200;i=i+1){hs=hs.append(sc id(1))};
     lp(let i=0;i<hs.len;i=i+1){t=t+hs.get(i)()}}};
  io.println("\(t)");
  <0
};
TOKE
printf '512\n499500\n6000\n' > want
if "${TKC}" n.tk -o n.bin >bld.out 2>&1; then
  for n in "" 0 1; do
    TK_SC_WORKERS="${n}" perl -e 'alarm 60; exec @ARGV' ./n.bin >got 2>&1; rc=$?
    if [ "${rc}" -eq 0 ] && cmp -s want got; then pass "nested scopes, 1000 per scope, 6000 per process, TK_SC_WORKERS='${n}'"
    else fail "nested/limits, TK_SC_WORKERS='${n}' rc=${rc}: $(head -c 300 got)"; fi
  done
else fail "nested/limits build: $(head -c 300 bld.out)"; fi

echo ""
echo "C2483: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
