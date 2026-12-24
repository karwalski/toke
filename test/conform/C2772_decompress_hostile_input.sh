#!/usr/bin/env bash
# C2772_decompress_hostile_input.sh -- hostile input to src/compress.c: no
# memory error, no undefined behaviour, no unbounded memory, no quadratic time
# (story 131.168; audit-120 COM-01 and COM-04 were in the decoder it replaced).
#
# 1. compress.c is built with ASan and UBSan under a driver that hands it each
#    input in a heap block of exactly its size.  Inputs: every prefix of two
#    forms and of the JSON they stand for, 60,000 seeded mutations of these
#    (bytes changed, removed, inserted, swapped), and numbers of records that
#    do not fit in 64 bits.  Also 30,000 mutations of a single record, whose
#    form is the one that grows most.  For each: a refusal writes nothing and
#    points inside the input; an acceptance is exact, that is,
#    compress(decompress(x)) is x, and decompress(compress(y)) is what compress
#    reads as y again.
#    And the limits: the most a form was longer than its JSON is what the limits
#    of the two directions differ by, so what --compress accepts at its limit
#    --decompress can still read (until the review of 131.168 both limits were
#    2^31-1, and a record of that many bytes could not be restored); each
#    direction takes input of its limit and refuses one byte more unread.
# 2. A form of 200 KB that stands for over 2 GiB of JSON (every record repeats
#    every key) is refused before anything is written; one that stands for the
#    largest JSON --compress accepts is restored, and for one byte more refused.
# 3. A form that stands for 200 MB is restored without holding it: the peak
#    resident size stays under 64 MB.
# 4. 600,000 keys in one record, all different or with the last one a
#    duplicate, are judged inside the hang guard (comparing every pair would
#    take 180 billion comparisons).
#
# Negative control: C2772_SRC=<613fa47e's src> TKC=<its tkc>: every check fails.
#
# Story: 131.168
set -uo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
. "${REPO_ROOT}/test/conform_timing.sh"
TKC="${TKC:-${REPO_ROOT}/tkc}"
SRC="${C2772_SRC:-${REPO_ROOT}/src}"
CC="${CC:-cc}"
PASS=0; FAIL=0
pass() { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }
if [ ! -x "${TKC}" ]; then echo "FAIL: tkc binary not found at ${TKC} (run 'make' first)"; exit 1; fi
WORK="$(mktemp -d "${TMPDIR:-/tmp}/tkc_c2772_XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
cd "${WORK}" || exit 1
echo "C2772: hostile input to --compress / --decompress (131.168)"
echo "------------------------------------------------------------"

cat > "${WORK}/drv.c" <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compress.h"

typedef CompressStatus Fn(const char *, size_t, FILE *, CompressRefusal *);
typedef struct { char *p; size_t n; CompressStatus st; } Out;
static unsigned long accepted, refused;
static size_t growth;                    /* the most a form was longer than its JSON */

static void die(const char *what, const char *in, size_t n) {
    printf("%s, for: ", what);
    for (size_t i = 0; i < n; i++) printf(in[i] >= 32 && in[i] < 127 ? "%c" : "\\x%02x", (unsigned char)in[i]);
    printf("\n");
    exit(1);
}
static Out run(Fn *fn, const char *in, size_t n) {
    char *exact = malloc(n ? n : 1);     /* a read past the end is an ASan error */
    memcpy(exact, in, n);
    Out o = { NULL, 0, COMPRESS_OK };
    FILE *f = open_memstream(&o.p, &o.n);
    CompressRefusal r = { (size_t)-1, NULL };
    o.st = fn(n ? exact : exact + 1, n, f, &r);
    fclose(f);
    free(exact);
    if (o.st == COMPRESS_REFUSED && (o.n != 0 || r.at > n || !r.why)) die("a refusal wrote, or points outside", in, n);
    if (o.st == COMPRESS_NOMEM) die("out of memory", in, n);
    return o;
}
static int feed(Fn *fn, Fn *inverse, const char *in, size_t n) {
    Out a = run(fn, in, n);
    int ok = a.st == COMPRESS_OK;
    if (ok) {
        accepted++;
        if (fn == compress_records && a.n > n && a.n - n > growth) growth = a.n - n;
        Out b = run(inverse, a.p, a.n);
        if (b.st != COMPRESS_OK) die("the result is refused by the other direction", in, n);
        if (fn == decompress_records) {
            if (b.n != n || memcmp(b.p, in, n) != 0) die("compress(decompress(x)) is not x", in, n);
        } else {
            Out c = run(fn, b.p, b.n);
            if (c.st != COMPRESS_OK || c.n != a.n || memcmp(c.p, a.p, a.n) != 0) die("the restored JSON is another one", in, n);
            free(c.p);
        }
        free(b.p);
    } else refused++;
    free(a.p);
    return ok;
}
static unsigned long long seed = 131168;
static unsigned rnd(unsigned n) {
    seed = seed * 6364136223846793005ULL + 1442695040888963407ULL;
    return (unsigned)(seed >> 33) % n;
}
int main(void) {
    static const char *const json[] = {
        "[{\"a\":1,\"b\":\"x,\\n\"},{\"a\":-2.5e+10,\"b\":null},{\"a\":true,\"b\":\"\\u00e9\\ud83d\\ude00\xc3\xa9\xf0\x9f\x98\x80\"}]",
        " [ {\"k,\\\"\" : \"\" , \"\":0} , {\"k,\\\"\":false,\"\":\"$PERSON_1\"} ]\n",
        "[{\"id\":-1,\"s\":\"\"}]" };
    static const char bits[] = "\"\\,:{}[]\n\t 019-+.eEutfnTKJSON\x80\xc3\xf0\xff";
    for (int i = 0; i < 3; i++) {
        Out form = run(compress_records, json[i], strlen(json[i]));
        if (form.st != COMPRESS_OK) die("a seed is refused", json[i], strlen(json[i]));
        for (int way = 0; way < 2; way++) {
            Fn *fn = way ? decompress_records : compress_records, *inv = way ? compress_records : decompress_records;
            const char *s = way ? form.p : json[i];
            size_t n = way ? form.n : strlen(json[i]);
            for (size_t k = 0; k < n; k++)
                if (feed(fn, inv, s, k) && !(fn == compress_records && k == n - 1 && s[k] == '\n'))
                    die("a prefix is accepted", s, k);
            if (!feed(fn, inv, s, n)) die("a seed is refused", s, n);
            for (int m = 0; m < 15000; m++) {
                char buf[512];
                size_t len = n;
                memcpy(buf, s, n);
                for (unsigned e = 1 + rnd(3); e > 0; e--) {
                    size_t at = rnd((unsigned)len);
                    char c = bits[rnd(sizeof bits - 1)];
                    switch (rnd(4)) {
                    case 0: buf[at] = c; break;
                    case 1: memmove(buf + at, buf + at + 1, len - at - 1); len--; break;
                    case 2: memmove(buf + at + 1, buf + at, len - at); buf[at] = c; len++; break;
                    default: { size_t b = rnd((unsigned)len); char t = buf[at]; buf[at] = buf[b]; buf[b] = t; }
                    }
                }
                (void)feed(fn, inv, buf, len);
            }
        }
        free(form.p);
    }
    static const char *const counts[] = { "4294967297", "18446744073709551617", "99999999999999999999999999999999" };
    for (int i = 0; i < 3; i++) {
        char buf[128];
        int n = snprintf(buf, sizeof buf, "TK:JSON:%s\n\"a\"\n1\n", counts[i]);
        if (feed(decompress_records, compress_records, buf, (size_t)n)) die("a record count wrapped", buf, (size_t)n);
    }
    if (growth != COMPRESS_FORM_MAX - COMPRESS_JSON_MAX) {
        printf("a form was %zu bytes longer than its JSON, the limits differ by %zu\n",
               growth, COMPRESS_FORM_MAX - COMPRESS_JSON_MAX);
        return 1;
    }
    /* This text is refused at its start: neither length is ever read. */
    static const char no[] = "not either form of it";
    CompressRefusal r;
    if (compress_records(no, COMPRESS_JSON_MAX, stdout, &r) != COMPRESS_REFUSED ||
        compress_records(no, COMPRESS_JSON_MAX + 1, stdout, &r) != COMPRESS_TOO_BIG ||
        decompress_records(no, COMPRESS_FORM_MAX, stdout, &r) != COMPRESS_REFUSED ||
        decompress_records(no, COMPRESS_FORM_MAX + 1, stdout, &r) != COMPRESS_TOO_BIG) {
        printf("a direction does not take exactly the input up to its limit\n");
        return 1;
    }
    printf("ok, %s\n", accepted > 1000 && refused > 1000 ? "both outcomes over 1,000 times" : "but one outcome was rare");
    return 0;
}
C
rc=0
tk_build "${CC}" -std=c99 -D_GNU_SOURCE -Wall -Wextra -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all \
    -I"${SRC}" -o "${WORK}/drv" "${WORK}/drv.c" "${SRC}/compress.c" >"${WORK}/cc.log" 2>&1 || rc=$?
if [ "${rc}" -ne 0 ]; then
    fail "1 driver: $(tk_build_failed "${rc}"): $(grep -m1 error "${WORK}/cc.log")"
else
    out="$(ASAN_OPTIONS=detect_leaks=0 tk_run "${WORK}/drv" 2>&1)" || rc=$?
    if [ "${rc}" -eq 0 ] && [ "${out}" = "ok, both outcomes over 1,000 times" ]; then
        pass "1 prefixes, 90,000 mutations, huge counts and the limits under ASan and UBSan"
    else
        fail "1 driver: rc $(tk_rc "${rc}"): $(printf '%s' "${out}" | head -c 1500)"
    fi
fi

TK_GUARD="${TK_RUN_SECS}" TKC="${TKC}" python3 - <<'PY'
import json, os, resource, subprocess, sys

TKC, GUARD = os.environ["TKC"], int(os.environ["TK_GUARD"])
fails = passes = 0


def tkc(flag, data, stdout=subprocess.PIPE):
    r = subprocess.run([TKC, flag], input=data, stdout=stdout, stderr=subprocess.PIPE, timeout=GUARD)
    code = json.loads(r.stderr)["error_code"] if r.stderr.startswith(b"{") else r.stderr[:200]
    return r.returncode, len(r.stdout or b""), code


def check(name, ok, got):
    global fails, passes
    passes, fails = passes + ok, fails + (not ok)
    print(f"  {'PASS' if ok else 'FAIL'}: {name}" + ("" if ok else f": {got}"))


def form(key_bytes, records):
    return b"TK:JSON:%d\n\"%s\"\n" % (records, b"k" * key_bytes) + b"1\n" * records


# 3 before 2 and 4: ru_maxrss is the peak over every child so far.
with open("form", "wb") as f:
    f.write(form(100_000, 2_000))
with open("form", "rb") as f, subprocess.Popen([TKC, "--decompress"], stdin=f, stdout=subprocess.PIPE) as p:
    size = sum(iter(lambda: len(p.stdout.read(1 << 20)), 0))
peak = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss * (1 if sys.platform == "darwin" else 1024)
want = 1 + 2_000 * (100_002 + 5)   # each record: its key, `{:1}` and a comma or the last ]
check("3 200 MB restored in under 64 MB", (p.returncode, size) == (0, want) and peak < 64 << 20,
      (p.returncode, size, want, peak))
got = tkc("--decompress", form(100_000, 50_000))
check("2 200 KB that stand for over 2 GiB are refused", got == (1, 0, "E9040"), got)

LIMIT = 2_147_483_640                       # COMPRESS_JSON_MAX
head, base = form(107_367, 20_000), 1 + 20_000 * (107_369 + 5)
got = []
for extra in (LIMIT - base, LIMIT - base + 1):   # the last value is this much longer than 1 digit
    with open(os.devnull, "wb") as null:
        got.append(tkc("--decompress", head[:-1] + b"1" * extra + b"\n", null))
check("2b JSON of exactly the largest input is restored, one byte more refused",
      got == [(0, 0, b""), (1, 0, "E9040")], got)

keys = [b'"%06d"' % i for i in range(600_000)]
got = []
for ks in (keys, keys[:-1] + keys[:1]):
    line = b",".join(ks)
    ones = b",".join([b"1"] * len(ks))
    with open(os.devnull, "wb") as null:
        got.append(tkc("--compress", b"[{" + b",".join(k + b":1" for k in ks) + b"}]", null))
        got.append(tkc("--decompress", b"TK:JSON:1\n" + line + b"\n" + ones + b"\n", null))
want = [(0, 0, b""), (0, 0, b""), (1, 0, "E9039"), (1, 0, "E9040")]
check("4 600,000 keys, different or with one duplicate, are judged in time", got == want, got)
sys.exit(1 if fails else 0)
PY
if [ $? -eq 0 ]; then PASS=$((PASS + 4)); else FAIL=$((FAIL + 1)); fi

echo "------------------------------------------------------------"
echo "C2772: ${PASS} passed, ${FAIL} failed"
[ "${FAIL}" -eq 0 ]
