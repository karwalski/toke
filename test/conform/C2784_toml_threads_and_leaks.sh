#!/usr/bin/env bash
# C2784_toml_threads_and_leaks.sh — std.toml under concurrent use, and its
# allocations (story 127.743).
#
# The vendored parser checks UTF-8 only when a process-wide, unsynchronised
# option says so.  src/stdlib/toml.c sets it once under a lock every load
# takes.  A document is now one result with its own string pool, and a handle
# is an address inside its tree.
#
#   1  ThreadSanitizer: 8 threads whose FIRST load is invalid UTF-8 (refused in
#      all 8: the option is set before any of them parses), then load, read
#      through every accessor and free their own documents, and read one
#      shared document; all 8 then free the shared one: exactly one succeeds,
#      and a section of it is refused afterwards
#   2  the same under AddressSanitizer and UndefinedBehaviorSanitizer
#   3  allocations: 1000 rounds of load + every accessor + free, and of each
#      kind of failed load, leave nothing allocated beyond the document
#      registry
#   4  a table of 16000 keys that hold a U+0000 costs a sort, not a comparison
#      of every pair
#   5  8 threads that load, read and free their OWN documents, with no
#      sanitizer to slow them down: each keeps its live handle, and of two
#      threads that free one document at the same moment exactly one succeeds.
#      toml.free used to free the memory before it dropped the handle; malloc
#      gave the address to another thread's new document, and the late drop
#      took that document's handle.  Without the lock around the lookup and
#      the drop, the loser of a pair could free that document outright.  No
#      access is unsynchronised, so part 1 cannot see either
#   6  the same from a toke program, with std.task, at -O0 and -O2
#
# Negative control: with the drop after toml_free_root in tk_toml_free_w parts
# 5 and 6 count wrong rounds; without g_toml_free_lock part 5 crashes; with the lock and unlock removed from
# toml_options_once part 1 reports a data race; without the free(doc) in
# toml_free_root part 3 counts it; comparing every pair of keys, part 4 counts
# 256 million comparisons.
#
# Story: 127.743
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
TKC="${TKC:-${REPO_ROOT}/tkc}"
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
PASS=0; FAIL=0
expect() {
    if [ "$2" = "$3" ]; then echo "PASS $1"; PASS=$((PASS + 1))
    else echo "FAIL $1"; echo "        expected: $3"; echo "        got:      $2"; FAIL=$((FAIL + 1)); fi
}
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_toml_XXXXXX")"; trap 'rm -rf "${WORK}"' EXIT
S="${C2784_STDLIB:-${REPO_ROOT}/src/stdlib}"
V="${S}/../../stdlib/vendor/tomlc17/tomlc17.c"
CC="${CC:-cc}"

cat > "${WORK}/t.c" <<'EOT'
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "tk_runtime.h"
typedef int64_t I;
I tk_toml_load_w(I); I tk_toml_section_w(I,I); I tk_toml_str_w(I,I); I tk_toml_i64_w(I,I); I tk_toml_f64_w(I,I);
I tk_toml_strarr_w(I,I); I tk_toml_sectionarr_w(I,I); I tk_toml_keys_w(I); I tk_toml_len_w(I); I tk_toml_free_w(I);
#define S(x) ((I)(intptr_t)(x))
#define NT 8
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int waiting, gen, bad, freed;
static I shared;
static const char DOC[] = "s=\"x\"\nn=1.5\na=[\"p\",\"q\"]\n[t]\nk=7\n[[r]]\nz=1\n[[r]]\nz=2\n";
static void meet(void)
{
    pthread_mutex_lock(&mu);
    int g = gen;
    if (++waiting == NT) { waiting = 0; gen++; pthread_cond_broadcast(&cv); }
    else while (g == gen) pthread_cond_wait(&cv, &mu);
    pthread_mutex_unlock(&mu);
}
static int reads_ok(I d)
{
    I t = tk_toml_section_w(d, S("t")), r = tk_toml_sectionarr_w(d, S("r"));
    if (!t || !r || !tk_toml_strarr_w(d, S("a"))) return 0;
    return tk_toml_i64_w(t, S("k")) == 7 && tk_toml_i64_w(((I *)(intptr_t)r)[1], S("z")) == 2 &&
           strcmp((const char *)(intptr_t)tk_toml_str_w(d, S("s")), "x") == 0 &&
           tk_toml_f64_w(d, S("n")) != 0 && tk_toml_keys_w(d) != 0 && tk_toml_len_w(d) == 5;
}
static void *run(void *arg)
{
    int n = 0, f;
    (void)arg;
    meet();
    if (tk_toml_load_w(S("a=\"\351\"\n")) != 0) n++;
    for (int i = 0; i < 200; i++) {
        I d = tk_toml_load_w(S(DOC));
        if (!d || !reads_ok(d)) n++;
        if (tk_toml_load_w(S("a=[1,\n")) != 0) n++;
        if (tk_toml_free_w(d) != 1 || tk_toml_free_w(d) != 0) n++;
        if (i == 0) { meet(); pthread_mutex_lock(&mu); if (!shared) shared = tk_toml_load_w(S(DOC)); pthread_mutex_unlock(&mu); }
        if (!reads_ok(shared)) n++;
    }
    I sec = tk_toml_section_w(shared, S("t"));
    meet();
    f = (int)tk_toml_free_w(shared);
    meet();
    if (tk_toml_i64_w(sec, S("k")) != 0 || !tk_current_error) n++;
    pthread_mutex_lock(&mu); bad += n; freed += f; pthread_mutex_unlock(&mu);
    return NULL;
}
int main(void)
{
    pthread_t th[NT];
    for (int i = 0; i < NT; i++) if (pthread_create(&th[i], NULL, run, NULL)) return 2;
    for (int i = 0; i < NT; i++) pthread_join(th[i], NULL);
    printf("bad=%d freed=%d\n", bad, freed);
    return 0;
}
EOT
link() {   # link FLAG...: LINK = std.toml's set, built with these compile flags
    local set
    set="$("${REPO_ROOT}/scripts/stdlib_link_set.sh" --tkc "${TKC}" --stdlib "${S}" --cc "${CC}" \
        --objects toml -- "$@" 2>"${WORK}/ls.err")" || { echo "FAIL: stdlib link set"; cat "${WORK}/ls.err"; exit 1; }
    LINK=(); while IFS= read -r l; do LINK+=("$l"); done <<< "${set}"
}
san() {   # san NAME FLAG
    printf 'int main(void){return 0;}\n' > "${WORK}/e.c"
    if ! { "${CC}" "$2" "${WORK}/e.c" -o "${WORK}/e" && "${WORK}/e"; } > /dev/null 2>&1; then
        echo "SKIP $1: this host cannot run $2"; return
    fi
    local cf=(-std=c99 -D_GNU_SOURCE -g -O1 -w "$2" -iquote "${S}")
    link "${cf[@]}"
    if ! "${CC}" "${cf[@]}" "${WORK}/t.c" "${LINK[@]}" \
            -o "${WORK}/t" -lpthread -lm > "${WORK}/log" 2>&1; then
        echo "FAIL $1 build"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1)); return
    fi
    # detect_leaks=0: strings and error boxes live as long as the program; 3 counts the parser's own.
    ASAN_OPTIONS=detect_leaks=0 "${WORK}/t" > "${WORK}/out" 2> "${WORK}/err"; local rc=$?
    expect "$1" "rc=${rc} $(cat "${WORK}/out") $(grep -m1 -E 'WARNING: ThreadSanitizer|ERROR: AddressSanitizer|runtime error' "${WORK}/err")" "rc=0 bad=0 freed=1 "
}
san "1 no data race" -fsanitize=thread
san "2 no memory error or undefined behaviour" -fsanitize=address,undefined

# 3: toml.c and the parser compiled with their allocator renamed to a counter.
cat > "${WORK}/n.c" <<'EOT'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "toml.h"
static long live, seen;
void *n_malloc(size_t n) { live++; seen++; return malloc(n); }
void *n_realloc(void *p, size_t n) { if (!p) { live++; seen++; } return realloc(p, n); }
void n_free(void *p) { if (p) live--; free(p); }
char *n_strdup(const char *s) { size_t n = strlen(s) + 1; char *c = n_malloc(n); if (c) memcpy(c, s, n); return c; }
static long cmps;
int n_strcmp(const char *a, const char *b) { cmps++; return strcmp(a, b); }
/* toml_load_file is not called here */
#include "file.h"
StrFileResult file_read(const char *p) { StrFileResult r = {NULL, 1, {0, "unused"}}; (void)p; return r; }
static void use(const char *src)
{
    TomlResult r = toml_load(src);
    if (r.is_err) return;
    TomlStrResult s = toml_get_str(r.ok, "s");
    if (!s.is_err) n_free((void *)(uintptr_t)s.ok);
    (void)toml_get_str(r.ok, "a");
    for (const char *k = "sidbt"; *k; k++) {
        TomlArrResult a = toml_get_arr(r.ok, "a", *k);
        if (*k == 's' && !a.is_err) for (int64_t i = 0; i < a.len; i++) n_free((void *)(intptr_t)a.data[i]);
        n_free(a.data);
    }
    TomlResult t = toml_get_section(r.ok, "t");
    if (!t.is_err) toml_free_table(t.ok);   /* a view: nothing */
    toml_free_root(r.ok);
}
/* 16000 keys "kNNNNN\u0000", each a key of its own; then one of them twice */
static void nulkeys(void)
{
    char *b = malloc(16001 * 24), *p = b;
    for (int i = 0; i < 16000; i++) p += sprintf(p, "\"k%05d\\u0000\"=1\n", i);
    cmps = 0;
    TomlResult r = toml_load(b);
    printf("%s %s", r.is_err ? r.err_msg : "loaded", cmps < 2000000 ? "sorted" : "every pair");
    if (!r.is_err) toml_free_root(r.ok);
    sprintf(p, "k00007=1\n");
    r = toml_load(b);
    printf(", %s\n", r.is_err ? r.err_msg : "loaded");
    free(b);
}
int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) { nulkeys(); return 0; }
    static const char *docs[] = {
        "s=\"x\"\na=[\"p\",\"q\"]\n[t]\nk={v=[1,{w=2}]}\n[[r]]\nz=1\n", "a=[\"p\",1]", "",
        "a=[1,[2,{b=[3,", "a={b=1,b=2}", "a=1\na=2", "a=\"x", "a=\"\351\"", "[t]\nx=1\n[t]",
        "a.b.c.d.e.f.g.h.i.j.k=1", "a=1\n\"a\\u0000b\"=2", "s=\"\\ud800\"",
        "a=[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[1]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]" };
    use(docs[0]);
    long base = live;   /* the registry's one block stays */
    for (size_t d = 0; d < sizeof docs / sizeof docs[0]; d++) {
        seen = 0;
        for (int i = 0; i < 1000; i++) use(docs[d]);
        if (live != base) { printf("doc %d leaks %ld per 1000\n", (int)d, live - base); base = live; }
        if (d != 7 && seen < 1000) printf("doc %d: the counter saw %ld allocations\n", (int)d, seen);
    }
    printf("live after the first round: %s\n", base == 1 ? "1" : "not 1");
    return 0;
}
EOT
R=(-Dmalloc=n_malloc -Drealloc=n_realloc -Dfree=n_free -Dstrdup=n_strdup)
W=(-Dstrcmp=n_strcmp)   # toml.c's own comparisons only
if "${CC}" -std=c99 -D_GNU_SOURCE -g -w -iquote "${S}" "${R[@]}" "${W[@]}" -c "${S}/toml.c" -o "${WORK}/w.o" > "${WORK}/log" 2>&1 \
   && "${CC}" -std=c99 -D_GNU_SOURCE -g -w "${R[@]}" -c "${V}" -o "${WORK}/v.o" >> "${WORK}/log" 2>&1 \
   && "${CC}" -std=c99 -D_GNU_SOURCE -g -w -iquote "${S}" "${WORK}/n.c" "${WORK}/w.o" "${WORK}/v.o" -o "${WORK}/n" -lpthread -lm >> "${WORK}/log" 2>&1; then
    expect "3 nothing stays allocated" "$("${WORK}/n" 2>&1)" "live after the first round: 1"
    expect "4 keys that hold U+0000 are sorted, not compared pair by pair" "$("${WORK}/n" keys 2>&1)" \
        "loaded sorted, line 16001: duplicate key (a \$str ends at U+0000)"
else
    echo "FAIL 3 build"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1))
fi

# 5: threads 0-3 free their own documents; 4-7 race in pairs to free one.
cat > "${WORK}/r.c" <<'EOT'
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include "tk_runtime.h"
typedef int64_t I;
I tk_toml_load_w(I); I tk_toml_section_w(I,I); I tk_toml_i64_w(I,I); I tk_toml_free_w(I);
#define S(x) ((I)(intptr_t)(x))
#define N 20000
static long badread, badview, badfree, badpair;
static struct { I doc; int won; int at[2]; char pad[64]; } pr[2];
static void add(long *c) { __atomic_add_fetch(c, 1, __ATOMIC_RELAXED); }
static void meet(int p, int me, int stage)   /* both of the pair have reached `stage` */
{
    __atomic_store_n(&pr[p].at[me], stage, __ATOMIC_RELEASE);
    /* spin first, to free in step; then yield, or 8 threads on a small runner wait out whole time slices */
    for (int k = 0; __atomic_load_n(&pr[p].at[!me], __ATOMIC_ACQUIRE) < stage; k++)
        if (k > 2000) sched_yield();
}
static void *run(void *arg)
{
    int id = (int)(intptr_t)arg, p = (id - 4) / 2, me = id % 2;
    for (int i = 0; i < N; i++) {
        I d = 0;
        if (id < 4 || me == 0) {
            d = tk_toml_load_w(S("k = 7\n[t]\nz = 9\n"));
            if (tk_toml_i64_w(d, S("k")) != 7) add(&badread);
            if (tk_toml_i64_w(tk_toml_section_w(d, S("t")), S("z")) != 9) add(&badview);
        }
        if (id < 4) { if (tk_toml_free_w(d) != 1) add(&badfree); continue; }
        if (me == 0) { pr[p].doc = d; pr[p].won = 0; }
        meet(p, me, 3 * i + 1);
        if (tk_toml_free_w(pr[p].doc) == 1) __atomic_add_fetch(&pr[p].won, 1, __ATOMIC_RELAXED);
        meet(p, me, 3 * i + 2);
        if (me == 0 && pr[p].won != 1) add(&badpair);
        meet(p, me, 3 * i + 3);
    }
    return NULL;
}
int main(void)
{
    pthread_t th[8];
    for (int i = 0; i < 8; i++) if (pthread_create(&th[i], NULL, run, (void *)(intptr_t)i)) return 2;
    for (int i = 0; i < 8; i++) pthread_join(th[i], NULL);
    printf("read=%ld view=%ld free=%ld pair=%ld\n", badread, badview, badfree, badpair);
    return 0;
}
EOT
CF=(-std=c99 -D_GNU_SOURCE -O2 -w -iquote "${S}")
link "${CF[@]}"
if "${CC}" "${CF[@]}" "${WORK}/r.c" "${LINK[@]}" -o "${WORK}/r" -lpthread -lm > "${WORK}/log" 2>&1; then
    expect "5 a free takes no other thread's handle" "$( (ulimit -t 300; "${WORK}/r") 2>&1)" "read=0 view=0 free=0 pair=0"
else
    echo "FAIL 5 build"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1))
fi

cat > "${WORK}/k.tk" <<'EOT'
m=main;i=io:std.io;i=toml:std.toml;i=task:std.task;
f=round():i64{
  let d = mt toml.load("k = 7\n[t]\nz = 9\n") {$ok:v v;$err:e < 1};
  let k = mt toml.i64(d; "k") {$ok:v v;$err:e 0};
  let t = mt toml.section(d; "t") {$ok:v v;$err:e < 1};
  let z = mt toml.i64(t; "z") {$ok:v v;$err:e 0};
  if(!(toml.free(d))){<1};
  if(k!=7||z!=9){<1};
  <0
};
f=work():i64{
  let bad = mut.0;
  lp(let i=0;i<10000;i=i+1){bad = bad + round()};
  <bad
};
f=main():i64{
  let s = task.scope();
  let hs = mut.@();
  lp(let i=0;i<6;i=i+1){hs = hs.push(task.spawn(s; &work))};
  let w = task.awaitall(s);
  let n = mut.0;
  lp(let i=0;i<6;i=i+1){n = n + task.result(hs.get(i))};
  io.println("wrong \(n)");
  <0
};
EOT
for O in 0 2; do
    if "${TKC}" "${WORK}/k.tk" -O${O} --out "${WORK}/k${O}" > "${WORK}/log" 2>&1; then
        expect "6 a toke program's tasks keep their documents (-O${O})" "$( (ulimit -t 300; "${WORK}/k${O}") 2>&1 | head -c 300)" "wrong 0"
    else
        echo "FAIL 6 build -O${O}"; head -c 600 "${WORK}/log"; FAIL=$((FAIL + 1))
    fi
done

echo "C2784: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
