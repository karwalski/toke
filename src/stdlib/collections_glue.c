/* SPDX-License-Identifier: MIT */
/*
 * collections_glue.c — i64-ABI wrappers for std.stack, std.queue, std.set,
 *                      and array/map/sort runtime functions.
 *
 * Split from tk_web_glue.c so that --emit-deps can include only this file
 * when a program imports collection modules.
 */

#include "collections.h"
#include "tk_array.h"
#include "tk_runtime.h"   /* 127.30: tk_current_error (runtime-abi.md §7.2) */
#include "tk_strhdr.h"  /* 127.295: sealed strings, tk_strlen */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if !(defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__))
#include <unistd.h>      /* getentropy (glibc >= 2.25 with _DEFAULT_SOURCE, musl) */
/* 121.55: glibc declares getentropy in <unistd.h> only under _DEFAULT_SOURCE,
 * which -std=c99 turns off; <sys/random.h> declares it unconditionally there
 * (glibc >= 2.25), and on every other libc that ships the header. */
#if defined(__has_include)
#if __has_include(<sys/random.h>)
#include <sys/random.h>
#endif
#endif
#endif

/*
 * tk_array_retain — bump the refcount on an array-typed handle (ADR-0006 D2).
 * NOTHING CALLS THIS.  ADR-0006 D2 planned for codegen to emit it at every
 * array-typed handle duplication; its 2026-06-30 implementation note replaced
 * that with a static, per-function linear-array analysis (the in-place fast
 * path fires only where the array is proven unaliased), so no call is
 * emitted.  Kept for the ADR's D1 (release/free) follow-up, and
 * acknowledged `dead` in scripts/stdlib_c_api.txt (136.76).  Monotonic and
 * NULL-safe.
 */
void tk_array_retain(int64_t h) {
    /* 127.571 (ADR-0017 O2): an atomic relaxed add -- two `sc` tasks may
     * duplicate one array at once, and a plain += is a C data race even
     * though a lost increment would still leave rc >= 2. */
    if (h) __atomic_fetch_add(&((int64_t *)(intptr_t)h)[-3], 1, __ATOMIC_RELAXED);
}

/* ── Map runtime (tk_map_new / tk_map_put / tk_map_get) ────────────── */
/*
 * 127.22: open-addressing hash map over an insertion-ordered dense entry
 * array (the "compact dict" layout). Replaces the 2.8.0 linear strcmp list,
 * which made m.get/m.set O(N) and a build loop O(N^2).
 *
 *   entries[0..len)  dense {key,val} pairs in insertion order. keys() and
 *                    template_glue.c (which mirrors the first three fields as
 *                    TkMapImplT) iterate this exactly as they did on 2.8.0, so
 *                    keys() order is unchanged: insertion order, overwrite
 *                    keeps the original position.
 *   hashes[i]        64-bit hash of entries[i].key. A parallel array, kept out
 *                    of TkMapEntry so the mirrored 16-byte entry stays intact.
 *   slots[]          power-of-two index table of int32 indices into entries
 *                    (-1 = empty); linear probing; load factor <= 0.7; doubled
 *                    and rebuilt from entries/hashes on growth. The ABI has no
 *                    remove op, so there are no tombstones.
 *
 * The first three fields (entries, len, cap) are a layout contract shared with
 * template_glue.c and tk_map_len_w — do not reorder them.
 *
 * Key kinds (127.20): codegen passes every key as a bare i64, so the glue can
 * only tell str keys from int keys by a per-map tag fixed at creation:
 *   TK_MAP_KEY_STR  (tk_map_new)      key is a NUL-terminated char*, compared
 *                                     by content, hashed over its bytes.
 *   TK_MAP_KEY_INT  (tk_map_new_int)  key is the i64 itself, hashed over its
 *                                     eight bytes.
 * Both hashes are keyed SipHash-1-3 under a per-process random key (121.32,
 * see tk_map_hash_key below).
 * On a str-keyed map a key that cannot be a user-space pointer (negative, or
 * inside the unmapped zero page) traps as RT006 instead of being handed to
 * strcmp — that was the 2.8.0 `@(1:0); m=m.set(2;5)` segfault.
 *
 * Value semantics are unchanged from 2.8.0: tk_map_put mutates in place and
 * tk_map_set_w returns the same handle (maps have no copy-on-write yet; the
 * language's `m=m.set(k;v)` reassignment idiom is what makes this safe).
 */
#define TK_MAP_KEY_STR   0
#define TK_MAP_KEY_INT   1
#define TK_MAP_MIN_SLOTS 16
#define TK_MAP_MIN_CAP   8

typedef struct { int64_t key; int64_t val; } TkMapEntry;
typedef struct {
    TkMapEntry *entries;   /* dense, insertion order  (mirrored by template_glue.c) */
    int len;               /* entry count             (mirrored) */
    int cap;               /* entries/hashes capacity (mirrored) */
    int kind;              /* TK_MAP_KEY_STR / TK_MAP_KEY_INT */
    int64_t nslots;        /* slots[] length, power of two (0 until first put) */
    int32_t *slots;        /* index into entries, or -1 when empty */
    uint64_t *hashes;      /* hashes[i] == hash of entries[i].key */
} TkMapImpl;

/*
 * 121.32: the hash is keyed, so a caller cannot choose colliding keys.
 *
 * THE DEFECT.  127.22 replaced the linear strcmp scan with open addressing,
 * which removed the O(N) lookup the row was filed against but kept its
 * consequence: the index hash was unkeyed FNV-1a 64 (str keys) and the
 * unkeyed splitmix64 finaliser (int keys).  Both are public functions, so
 * whoever supplies the keys chooses the hashes.  For FNV-1a the low k bits of
 * the state depend only on the low k bits of the previous state, so 2^m keys
 * sharing their low 24 hash bits are a minute's birthday search (m chained
 * 5-byte block collisions), and under linear probing every one of them lands
 * in the same probe run.  Measured at main 8efba9e with 75-byte keys:
 * N=2048 0.004 s, 4096 0.019 s, 8192 0.065 s, 16384 0.28 s, 32768 1.09 s --
 * x4 per doubling, O(N^2) -- against 0.006 s for 32768 random keys.  Any
 * program that materialises untrusted keys into a map (JSON object keys,
 * query parameters, form fields, headers) inherited that.
 *
 * THE FIX.  SipHash-1-3 (Aumasson & Bernstein; the variant Python and Rust
 * use for exactly this purpose) under a 128-bit key drawn once per process
 * from the OS CSPRNG (arc4random_buf, or getentropy(3) elsewhere).  Without
 * the key the attacker cannot predict which slot a key takes, so the colliding set above spreads like random keys.
 * The int-key hash goes through the same function over the eight bytes of
 * the i64: an unkeyed bijection like splitmix64 is invertible, so int keys
 * parsed from input could be aimed at one slot just as easily.
 *
 * ITERATION ORDER IS NOT AFFECTED.  keys() walks the dense entry array, which
 * is insertion order (overwrite keeps the first position) -- the hash only
 * chooses the slot a lookup starts from.  So output never depends on the key,
 * the key cannot be read back out of iteration order, and two runs of one
 * program print the same thing (semantics.md §10.2).
 *
 * The key is initialised on first use, once, under an atomic state word:
 * maps are created on the pool threads of `sc` tasks too, and two threads that each
 * drew their own key would hash one map's entries under two keys.
 */
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define TK_MAP_HAVE_ARC4RANDOM 1
#endif

static uint64_t tk_map_k0, tk_map_k1;
static int tk_map_key_state;            /* 0 unset, 1 being set, 2 ready */

static void tk_map_key_fill(uint64_t k[2]) {
#ifdef TK_MAP_HAVE_ARC4RANDOM
    arc4random_buf(k, 2 * sizeof(uint64_t));
#else
    /* getentropy(3): a syscall, not a file -- it works in a chroot without
     * /dev and is not a filesystem sink (check_capability_sinks, 121.22). */
    if (getentropy(k, 2 * sizeof(uint64_t)) != 0) {
        /* No kernel entropy reachable: the key is then only as
         * unpredictable as the clock and the address space layout, which
         * still defeats a precomputed collision set but not an adaptive
         * attacker who can time the process.  Documented, not hidden. */
        uint64_t a = (uint64_t)time(NULL), b = (uint64_t)clock();
        uint64_t c = (uint64_t)(uintptr_t)&a, d = (uint64_t)(uintptr_t)k;
        k[0] = (a * 0x9e3779b97f4a7c15ULL) ^ c ^ (b << 32);
        k[1] = (c * 0xbf58476d1ce4e5b9ULL) ^ d ^ b;
    }
#endif
}

static void tk_map_key_init(void) {
    if (__atomic_load_n(&tk_map_key_state, __ATOMIC_ACQUIRE) == 2) return;
    int expect = 0;
    if (__atomic_compare_exchange_n(&tk_map_key_state, &expect, 1, 0,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        uint64_t k[2] = {0, 0};
        tk_map_key_fill(k);
        tk_map_k0 = k[0]; tk_map_k1 = k[1];
        __atomic_store_n(&tk_map_key_state, 2, __ATOMIC_RELEASE);
        return;
    }
    while (__atomic_load_n(&tk_map_key_state, __ATOMIC_ACQUIRE) != 2) { /* another thread is drawing it */ }
}

#define TK_ROTL64(x, b) (((x) << (b)) | ((x) >> (64 - (b))))
#define TK_SIPROUND                                                     \
    do {                                                                \
        v0 += v1; v1 = TK_ROTL64(v1, 13); v1 ^= v0; v0 = TK_ROTL64(v0, 32); \
        v2 += v3; v3 = TK_ROTL64(v3, 16); v3 ^= v2;                     \
        v0 += v3; v3 = TK_ROTL64(v3, 21); v3 ^= v0;                     \
        v2 += v1; v1 = TK_ROTL64(v1, 17); v1 ^= v2; v2 = TK_ROTL64(v2, 32); \
    } while (0)

/* SipHash-1-3 of in[0..len) under (tk_map_k0, tk_map_k1). */
static uint64_t tk_map_siphash(const unsigned char *in, size_t len) {
    tk_map_key_init();
    uint64_t v0 = 0x736f6d6570736575ULL ^ tk_map_k0;
    uint64_t v1 = 0x646f72616e646f6dULL ^ tk_map_k1;
    uint64_t v2 = 0x6c7967656e657261ULL ^ tk_map_k0;
    uint64_t v3 = 0x7465646279746573ULL ^ tk_map_k1;
    const unsigned char *end = in + (len & ~(size_t)7);
    for (; in != end; in += 8) {
        uint64_t m = 0;
        for (int i = 0; i < 8; i++) m |= (uint64_t)in[i] << (8 * i);   /* little-endian, any host */
        v3 ^= m; TK_SIPROUND; v0 ^= m;
    }
    uint64_t b = (uint64_t)len << 56;
    for (int i = 0; i < (int)(len & 7); i++) b |= (uint64_t)in[i] << (8 * i);
    v3 ^= b; TK_SIPROUND; v0 ^= b;
    v2 ^= 0xff;
    TK_SIPROUND; TK_SIPROUND; TK_SIPROUND;
    return v0 ^ v1 ^ v2 ^ v3;
}

static uint64_t tk_map_hash_str(const char *s) {
    if (!s) return tk_map_siphash((const unsigned char *)"", 0);   /* NULL key: one fixed slot, as before */
    return tk_map_siphash((const unsigned char *)s, tk_strlen(s));
}
static uint64_t tk_map_hash_int(int64_t k) {
    unsigned char b[8];
    for (int i = 0; i < 8; i++) b[i] = (unsigned char)((uint64_t)k >> (8 * i));
    return tk_map_siphash(b, 8);
}
static uint64_t tk_map_hash(const TkMapImpl *m, int64_t key) {
    return m->kind == TK_MAP_KEY_INT ? tk_map_hash_int(key)
                                     : tk_map_hash_str((const char *)(intptr_t)key);
}
static int tk_map_key_eq(const TkMapImpl *m, int64_t a, int64_t b) {
    if (m->kind == TK_MAP_KEY_INT) return a == b;
    const char *sa = (const char *)(intptr_t)a, *sb = (const char *)(intptr_t)b;
    if (!sa || !sb) return sa == sb;                   /* NULL key == NULL key, as on 2.8.0 */
    return strcmp(sa, sb) == 0;
}

/* RT006 (127.20): an int used as the key of a str-keyed map. A negative value
 * or one inside the zero page can never be a str pointer, so trap with a
 * message rather than crash inside strcmp. Larger ints are indistinguishable
 * from pointers at this ABI — the complete fix is codegen creating int-keyed
 * map literals via tk_map_new_int (see the 127.20 report / llvm.c patch). */
static void tk_map_check_key(const TkMapImpl *m, int64_t key) {
    if (m->kind == TK_MAP_KEY_STR && (key < 0 || (key > 0 && key < 4096))) {
        fprintf(stderr, "RT006: map key %lld is not a str (int key on a str-keyed map)\n",
                (long long)key);
        exit(1);
    }
}

/* Index into entries of `key` (with hash h), or -1. Load <= 0.7 guarantees
 * an empty slot, so the probe loop always terminates. */
static int tk_map_find(const TkMapImpl *m, int64_t key, uint64_t h) {
    if (m->nslots == 0) return -1;
    uint64_t mask = (uint64_t)m->nslots - 1;
    for (uint64_t i = h & mask;; i = (i + 1) & mask) {
        int32_t e = m->slots[i];
        if (e < 0) return -1;
        if (m->hashes[e] == h && tk_map_key_eq(m, m->entries[e].key, key)) return e;
    }
}

static void tk_map_slot_insert(TkMapImpl *m, int e) {
    uint64_t mask = (uint64_t)m->nslots - 1;
    uint64_t i = m->hashes[e] & mask;
    while (m->slots[i] >= 0) i = (i + 1) & mask;
    m->slots[i] = (int32_t)e;
}

/* Rebuild slots[] at `nslots` (a power of two) from entries/hashes. */
static int tk_map_rehash(TkMapImpl *m, int64_t nslots) {
    int32_t *ns = (int32_t *)malloc((size_t)nslots * sizeof(int32_t));
    if (!ns) return 0;
    memset(ns, 0xff, (size_t)nslots * sizeof(int32_t));   /* every slot = -1 */
    free(m->slots);
    m->slots = ns; m->nslots = nslots;
    for (int e = 0; e < m->len; e++) tk_map_slot_insert(m, e);
    return 1;
}

static void *tk_map_new_kind(int kind) {
    TkMapImpl *m = (TkMapImpl *)calloc(1, sizeof(TkMapImpl));
    if (m) m->kind = kind;
    return m;
}
void *tk_map_new(void)     { return tk_map_new_kind(TK_MAP_KEY_STR); }
/* 127.20: constructor for int-keyed maps — for codegen to emit at a map
 * literal whose key type is i64 (instead of tk_map_new). */
void *tk_map_new_int(void) { return tk_map_new_kind(TK_MAP_KEY_INT); }

void tk_map_put(void *m_ptr, int64_t key, int64_t val) {
    TkMapImpl *m = (TkMapImpl *)m_ptr;
    if (!m) return;
    tk_map_check_key(m, key);
    uint64_t h = tk_map_hash(m, key);
    int e = tk_map_find(m, key, h);
    if (e >= 0) { m->entries[e].val = val; return; }   /* overwrite keeps position */
    if (m->len >= m->cap) {
        int nc = m->cap ? m->cap * 2 : TK_MAP_MIN_CAP;
        TkMapEntry *ne = (TkMapEntry *)realloc(m->entries, (size_t)nc * sizeof(TkMapEntry));
        if (!ne) return;
        m->entries = ne;
        uint64_t *nh = (uint64_t *)realloc(m->hashes, (size_t)nc * sizeof(uint64_t));
        if (!nh) return;
        m->hashes = nh; m->cap = nc;
    }
    /* keep load <= 0.7 after this insert: (len+1)/nslots <= 7/10 */
    if ((int64_t)(m->len + 1) * 10 > m->nslots * 7) {
        int64_t ns = m->nslots ? m->nslots * 2 : TK_MAP_MIN_SLOTS;
        if (!tk_map_rehash(m, ns)) return;
    }
    e = m->len;
    m->entries[e].key = key;
    m->entries[e].val = val;
    m->hashes[e] = h;
    m->len++;
    tk_map_slot_insert(m, e);
}

/*
 * tk_map_get — `m.get(k)`, a fallible lookup (127.30, owner decision
 * 2026-09-22: error unions, not a 0 sentinel).
 *
 * THE DEFECT.  A missing key returned 0 and so did a stored 0, and nothing
 * else was returned: `mt m.get(k){$ok:v …;$err:e …}` decided on the value, so
 * a key holding 0 (or "" or false) took the $err arm exactly as a missing
 * key did — the substitute-a-default-for-an-unestablished-fact class.
 *
 * THE FIX.  The lookup keeps @tk_current_error truthful on every return,
 * as the 127.193 stdlib slot wrappers do: 0 on a hit, 1 (failed, no
 * payload — the key is the caller's own) on a miss.  llvm.c's
 * classify_fallible_call() treats a map `.get` as a slot call, so the match,
 * the let-bound match and `!` all decide on the slot, never the value.
 * The value channel still carries 0 on a miss (runtime-abi.md §7.1: the zero
 * filler), which is what an unconsumed `m.get(k)` evaluates to.
 */
int64_t tk_map_get(void *m_ptr, int64_t key) {
    TkMapImpl *m = (TkMapImpl *)m_ptr;
    if (!m) { tk_current_error = 1; return 0; }
    tk_map_check_key(m, key);
    int e = tk_map_find(m, key, tk_map_hash(m, key));
    if (e < 0) { tk_current_error = 1; return 0; }       /* miss: filler 0, slot says so */
    tk_current_error = 0;
    return m->entries[e].val;
}

/* ── Array/map instance method wrappers ──────────────────────────────── */

int64_t tk_array_append_w(int64_t arr_i64, int64_t elem) {
    int64_t len = tk_arr_len(arr_i64);
    int64_t h = tk_arr_alloc(len + 1, len + 1);
    if (!h) return arr_i64;
    int64_t *out = (int64_t *)(intptr_t)h;
    if (len > 0) memcpy(out, (int64_t *)(intptr_t)arr_i64, (size_t)len * sizeof(int64_t));
    out[len] = elem;
    return h;
}

/*
 * tk_array_append_inplace_w — append assuming the caller uniquely owns `arr`
 * (ADR-0006 D2). Emitted by codegen only at a self-update `x = x.append(e)`
 * where a per-function linearity analysis proves `x` is never aliased. Writes
 * into spare capacity (amortised O(1)); doubles capacity and copies once when
 * full. Turns an O(N) loop of appends from O(N^2) into O(N).
 */
int64_t tk_array_append_inplace_w(int64_t arr_i64, int64_t elem) {
    if (!arr_i64) {
        int64_t h = tk_arr_alloc(1, 1);
        if (h) ((int64_t *)(intptr_t)h)[0] = elem;
        return h;
    }
    int64_t *p = (int64_t *)(intptr_t)arr_i64;
    int64_t len = p[-1], cap = p[-2];
    if (len < cap) {            /* spare capacity → write in place */
        p[len] = elem;
        p[-1] = len + 1;
        return arr_i64;
    }
    int64_t ncap = cap > 0 ? cap * 2 : 1;   /* grow (amortised doubling) */
    int64_t h = tk_arr_alloc(ncap, len + 1);
    if (!h) return arr_i64;
    int64_t *out = (int64_t *)(intptr_t)h;
    if (len > 0) memcpy(out, p, (size_t)len * sizeof(int64_t));
    out[len] = elem;
    return h;
}

/*
 * tk_map_clone — a fresh TkMapImpl holding the same entries as `src`.
 *
 * Entries are copied by value (the i64 key/val slots), exactly as
 * tk_array_append_w copies an array block: the keys and values themselves are
 * shared, only the container is new.  slots[] is rebuilt rather than copied so
 * the clone owns every allocation it points at.
 */
static void *tk_map_clone(const TkMapImpl *src) {
    TkMapImpl *d = (TkMapImpl *)calloc(1, sizeof(TkMapImpl));
    if (!d) return NULL;
    d->kind = src->kind;
    if (src->len > 0) {
        int cap = src->len > TK_MAP_MIN_CAP ? src->len : TK_MAP_MIN_CAP;
        d->entries = (TkMapEntry *)malloc((size_t)cap * sizeof(TkMapEntry));
        d->hashes  = (uint64_t *)malloc((size_t)cap * sizeof(uint64_t));
        if (!d->entries || !d->hashes) {
            free(d->entries); free(d->hashes); free(d);
            return NULL;
        }
        memcpy(d->entries, src->entries, (size_t)src->len * sizeof(TkMapEntry));
        memcpy(d->hashes,  src->hashes,  (size_t)src->len * sizeof(uint64_t));
        d->len = src->len;
        d->cap = cap;
        int64_t ns = TK_MAP_MIN_SLOTS;
        while ((double)d->len > 0.7 * (double)ns) ns *= 2;
        if (!tk_map_rehash(d, ns)) {
            free(d->entries); free(d->hashes); free(d);
            return NULL;
        }
    }
    return d;
}

/*
 * tk_map_set_w — `m.set(k; v)` VALUE SEMANTICS (story 127.55).
 *
 * Returns a NEW map; the receiver is untouched.  This mirrors
 * tk_array_append_w, which has always copied: `docs/spec/semantics.md` gives
 * maps and arrays the same value semantics, and `let m2 = m.set(k;v)` must
 * therefore leave `m` as it was.
 *
 * Until 127.55 this function called tk_map_put on the receiver and returned
 * the same handle, so every binding derived from a map aliased it — `m`, `m2`
 * and `m3` in a chain were one object, and `m` could be observed to contain a
 * key added two statements after it was bound.  Nothing diagnosed it.
 *
 * The accumulator idiom `m = m.set(k;v)` does NOT pay for the copy: codegen
 * recognises that self-update on a linearly-owned local and emits
 * tk_map_set_inplace_w instead (llvm.c, ADR-0006 D2), which is the same
 * arrangement arrays have had since 114.18.
 */
int64_t tk_map_set_w(int64_t map_i64, int64_t key, int64_t val) {
    TkMapImpl *src = (TkMapImpl *)(intptr_t)map_i64;
    if (!src) return map_i64;
    void *cp = tk_map_clone(src);
    if (!cp) return map_i64;            /* OOM: degrade to the old aliasing behaviour */
    tk_map_put(cp, key, val);
    return (int64_t)(intptr_t)cp;
}

/*
 * tk_map_set_inplace_w — `m = m.set(k; v)` where the compiler has PROVEN the
 * receiver is linearly owned (never aliased) in this function.  Amortised
 * O(1); turns an N-set accumulation loop from O(N^2) back into O(N).
 * Emitted by codegen only at a self-update assignment — see
 * compute_linear_arrays / la_self_update_call in llvm.c.  The exact
 * counterpart of tk_array_append_inplace_w.
 */
int64_t tk_map_set_inplace_w(int64_t map_i64, int64_t key, int64_t val) {
    tk_map_put((void *)(intptr_t)map_i64, key, val);
    return map_i64;
}

/* tk_map_keys_w — extract keys from TkMapImpl into a toke-format array. */
int64_t tk_map_keys_w(int64_t map) {
    if (!map) return 0;
    TkMapImpl *m = (TkMapImpl *)(intptr_t)map;
    int64_t count = m->len;
    int64_t h = tk_arr_alloc(count, count);
    if (!h) return 0;
    int64_t *out = (int64_t *)(intptr_t)h;
    for (int i = 0; i < m->len; i++)
        out[i] = m->entries[i].key;
    return h;
}
/* 127.8: map.len — entry count of a TkMapImpl. A map is not an array block,
 * so the ptr[-1] header load the backend used for `.len` read garbage (0). */
int64_t tk_map_len_w(int64_t map) {
    if (!map) return 0;
    return ((TkMapImpl *)(intptr_t)map)->len;
}
/* 127.34: map.getor(k; d) — the stored value when k is present, else d.
 * Unlike tk_map_get (missing -> 0) this distinguishes "absent" from "stored 0",
 * which is what `coll-lookup-default` needs. Same O(1) hash lookup as get. */
int64_t tk_map_getor_w(int64_t map, int64_t key, int64_t def) {
    TkMapImpl *m = (TkMapImpl *)(intptr_t)map;
    if (!m) return def;
    tk_map_check_key(m, key);
    int e = tk_map_find(m, key, tk_map_hash(m, key));
    return e >= 0 ? m->entries[e].val : def;
}
/* 127.31: map.contains(k) — 1 when k is a key of the map, else 0. Hash lookup
 * (O(1) after 127.22); the value is not consulted, so a stored 0 still counts
 * as present. Codegen routed `m.contains(k)` to tk_str_contains_w, which
 * strcmp'd the map struct — a segfault or a silent 0. */
int64_t tk_map_contains_w(int64_t map, int64_t key) {
    TkMapImpl *m = (TkMapImpl *)(intptr_t)map;
    if (!m) return 0;
    tk_map_check_key(m, key);
    return tk_map_find(m, key, tk_map_hash(m, key)) >= 0;
}

/* array extras — allocate empty toke-format arrays */
int64_t tk_array_newarray_w(void) {
    return tk_arr_alloc(0, 0);
}
int64_t tk_array_newstrarray_w(void) {
    return tk_arr_alloc(0, 0);
}
int64_t tk_array_strarrayappend_w(int64_t arr, int64_t s) { return tk_array_append_w(arr, s); }
int64_t tk_array_arrayappend_w(int64_t arr, int64_t elem) { return tk_array_append_w(arr, elem); }
int64_t tk_array_appendarray_w(int64_t arr, int64_t arr2) { (void)arr2; return arr; }
int64_t tk_array_list_w(int64_t arr) { return arr; }

/* ── Higher-order array functions (map/filter/reduce/sort) ───────────── */

/* 127.548: the compiler hands each of these a pair, never a bare function:
 * `fn` is a C-ABI adapter it emitted for the value's signature
 * (`int64_t adapter(int64_t fv, int64_t a0[, int64_t a1])`, llvm.c
 * fvc_adapter) and `fv` the toke function value itself (a function address
 * or a closure).  The adapter narrows each i64 slot to the parameter type,
 * makes the toke call, and returns a well-defined i64.  A bare toke function
 * cast to `int64_t (*)(int64_t)` was wrong for every non-i64 signature: a
 * `bool` predicate defines only bit 0 of the return register on x86-64, so
 * filter kept elements the predicate rejected.  A predicate is not masked
 * here: any non-zero i64 is true (an i64 predicate returning 2 counts). */
typedef int64_t (*tk_fv1_fn)(int64_t fv, int64_t a);
typedef int64_t (*tk_fv2_fn)(int64_t fv, int64_t a, int64_t b);

int64_t tk_arr_map(int64_t arr_i64, int64_t fn, int64_t fv) {
    int64_t *ptr = (int64_t *)(intptr_t)arr_i64;
    int64_t len = ptr[-1];
    int64_t h = tk_arr_alloc(len, len);
    if (!h) return arr_i64;
    int64_t *out = (int64_t *)(intptr_t)h;
    tk_fv1_fn f = (tk_fv1_fn)(intptr_t)fn;
    for (int64_t i = 0; i < len; i++)
        out[i] = f(fv, ptr[i]);
    return h;
}

int64_t tk_arr_filter(int64_t arr_i64, int64_t fn, int64_t fv) {
    int64_t *ptr = (int64_t *)(intptr_t)arr_i64;
    int64_t len = ptr[-1];
    int64_t h = tk_arr_alloc(len, len);
    if (!h) return arr_i64;
    int64_t *out = (int64_t *)(intptr_t)h;
    tk_fv1_fn f = (tk_fv1_fn)(intptr_t)fn;
    int64_t out_len = 0;
    for (int64_t i = 0; i < len; i++) {
        if (f(fv, ptr[i]))
            out[out_len] = ptr[i], out_len++;
    }
    tk_arr_setlen(h, out_len);
    return h;
}

int64_t tk_arr_reduce(int64_t arr_i64, int64_t init, int64_t fn, int64_t fv) {
    int64_t *ptr = (int64_t *)(intptr_t)arr_i64;
    int64_t len = ptr[-1];
    tk_fv2_fn f = (tk_fv2_fn)(intptr_t)fn;
    int64_t acc = init;
    for (int64_t i = 0; i < len; i++)
        acc = f(fv, acc, ptr[i]);
    return acc;
}

/* qsort's comparator carries no user data, so the pair is held here for the
 * duration of one sort; the previous pair is restored after, so a comparator
 * that itself sorts does not clobber the outer sort's. */
static tk_fv2_fn tk_arr_sort_cmp_global;
static int64_t   tk_arr_sort_fv_global;
static int tk_arr_sort_qsort_cmp(const void *a, const void *b) {
    int64_t va = *(const int64_t *)a;
    int64_t vb = *(const int64_t *)b;
    int64_t r = tk_arr_sort_cmp_global(tk_arr_sort_fv_global, va, vb);
    return (r > 0) - (r < 0);
}

int64_t tk_arr_sort(int64_t arr_i64, int64_t fn, int64_t fv) {
    int64_t *ptr = (int64_t *)(intptr_t)arr_i64;
    int64_t len = ptr[-1];
    int64_t h = tk_arr_alloc(len, len);
    if (!h) return arr_i64;
    int64_t *out = (int64_t *)(intptr_t)h;
    if (len > 0) memcpy(out, ptr, (size_t)len * sizeof(int64_t));
    tk_fv2_fn saved_fn = tk_arr_sort_cmp_global;
    int64_t   saved_fv = tk_arr_sort_fv_global;
    tk_arr_sort_cmp_global = (tk_fv2_fn)(intptr_t)fn;
    tk_arr_sort_fv_global  = fv;
    qsort(out, (size_t)len, sizeof(int64_t), tk_arr_sort_qsort_cmp);
    tk_arr_sort_cmp_global = saved_fn;
    tk_arr_sort_fv_global  = saved_fv;
    return h;
}

/* ── std.array instance methods ──────────────────────────────────────── */

/* array.get(arr, idx) — get element at index */
int64_t tk_array_get_w(int64_t arr, int64_t idx) {
    if (!arr) return 0;
    int64_t *ptr = (int64_t *)(intptr_t)arr;
    int64_t len = ptr[-1];
    if (idx < 0 || idx >= len) return 0;
    return ptr[idx];
}

/* array.length(arr) — get array length */
int64_t tk_array_length_w(int64_t arr) {
    if (!arr) return 0;
    int64_t *ptr = (int64_t *)(intptr_t)arr;
    return ptr[-1];
}

/* array.new(type) — create empty array (type tag ignored at runtime) */
int64_t tk_array_new_w(int64_t type_tag) {
    (void)type_tag;
    return tk_arr_alloc(0, 0);
}

/* array.push(arr, elem) — append element, return new array */
int64_t tk_array_push_w(int64_t arr, int64_t elem) {
    return tk_array_append_w(arr, elem);
}

/* array.pop(arr) — remove last element, return new array */
int64_t tk_array_pop_w(int64_t arr) {
    if (!arr) return 0;
    int64_t *ptr = (int64_t *)(intptr_t)arr;
    int64_t len = ptr[-1];
    if (len <= 0) return arr;
    int64_t new_len = len - 1;
    int64_t h = tk_arr_alloc(new_len, new_len);
    if (!h) return arr;
    int64_t *out = (int64_t *)(intptr_t)h;
    if (new_len > 0) memcpy(out, ptr, (size_t)new_len * sizeof(int64_t));
    return h;
}

/* array.len — alias for array.length */
int64_t tk_array_len_w(int64_t arr) { return tk_array_length_w(arr); }

/* ── collections wrappers (toke array layout: block[-1]=count, return block+1) */

/* tk_collections_newarray_w — allocate an empty toke-format array. */
int64_t tk_collections_newarray_w(void) {
    return tk_arr_alloc(0, 0);
}

/* tk_collections_append_w — copy array + append item (immutable style). */
int64_t tk_collections_append_w(int64_t arr, int64_t item) {
    return tk_array_append_w(arr, item);
}

/* tk_collections_push_w — same as append (alias). */
int64_t tk_collections_push_w(int64_t arr, int64_t item) {
    return tk_array_append_w(arr, item);
}

/* ── stack / queue / set wrappers ────────────────────────────────────── */

int64_t tk_stack_new_w(void)                         { return tk_stack_new(); }
int64_t tk_stack_push_w(int64_t s, int64_t val)      { return tk_stack_push(s, val); }
int64_t tk_stack_pop_w(int64_t s)                    { return tk_stack_pop(s); }
int64_t tk_stack_peek_w(int64_t s)                   { return tk_stack_peek(s); }
int64_t tk_stack_len_w(int64_t s)                    { return tk_stack_len(s); }
int64_t tk_stack_empty_w(int64_t s)                  { return tk_stack_empty(s); }

int64_t tk_queue_new_w(void)                         { return tk_queue_new(); }
int64_t tk_queue_push_w(int64_t q, int64_t val)      { return tk_queue_push(q, val); }
int64_t tk_queue_pop_w(int64_t q)                    { return tk_queue_pop(q); }
int64_t tk_queue_peek_w(int64_t q)                   { return tk_queue_peek(q); }
int64_t tk_queue_len_w(int64_t q)                    { return tk_queue_len(q); }

int64_t tk_set_new_w(void)                           { return tk_set_new(); }
int64_t tk_set_add_w(int64_t s, int64_t val)         { return tk_set_add(s, val); }
int64_t tk_set_has_w(int64_t s, int64_t val)         { return tk_set_has(s, val); }
int64_t tk_set_remove_w(int64_t s, int64_t val)      { return tk_set_remove(s, val); }
int64_t tk_set_len_w(int64_t s)                      { return tk_set_len(s); }

int64_t tk_arr_push_w(int64_t arr, int64_t item) {
    return tk_array_append_w(arr, item);
}

/* arr.join — alias for str.join (join array elements with separator) */
int64_t tk_arr_join_w(int64_t arr, int64_t sep) {
    extern int64_t tk_str_join_w(int64_t, int64_t);
    return tk_str_join_w(sep, arr); /* str_join takes (sep, arr) */
}
/* 127.16: module form `arr.join(a;sep)` (`i=arr:std.array;`) resolves through
 * the generic tk_<module>_<method>_w rule to tk_array_join_w, which did not
 * exist (link error). Same (arr, sep) order as the method form. */
int64_t tk_array_join_w(int64_t arr, int64_t sep) { return tk_arr_join_w(arr, sep); }

/* ── std.vec — mutable growable vector wrappers (Story 114.18) ──── */
/* 138.45: a vechandle is looked up in the runtime's handle registry
 * (tk_runtime.c) before it is read.  Any value std.vec did not hand out -- an
 * integer, `n as $vechandle`, another module's handle -- is answered as the
 * null handle is (len 0, get/pop 0, push/set return 0, toarray @()); it used
 * to be read as a DynArr and the program died with SIGSEGV.  The value stays
 * the DynArr's address because compiled code calls these wrappers directly
 * (`v.get(i)`); a vec is never freed, so its entry lives as long as it does. */
static int64_t vec_out(int64_t v) { return (int64_t)(intptr_t)tk_handle_adopt(TK_HK_VEC, (void *)(intptr_t)v); }
static int64_t vec_in(int64_t v)  { return (int64_t)(intptr_t)tk_handle_addr(TK_HK_VEC, v); }
int64_t tk_vec_new_w(void)                                { return vec_out(tk_vec_new()); }
int64_t tk_vec_push_w(int64_t v, int64_t val)             { return tk_vec_push(vec_in(v), val); }
int64_t tk_vec_pop_w(int64_t v)                           { return tk_vec_pop(vec_in(v)); }
int64_t tk_vec_get_w(int64_t v, int64_t idx)              { return tk_vec_get(vec_in(v), idx); }
int64_t tk_vec_set_w(int64_t v, int64_t idx, int64_t val) { return tk_vec_set(vec_in(v), idx, val); }
int64_t tk_vec_len_w(int64_t v)                           { return tk_vec_len(vec_in(v)); }
int64_t tk_vec_tovec_w(int64_t arr)                       { return vec_out(tk_vec_tovec(arr)); }
int64_t tk_vec_toarray_w(int64_t v)                       { return tk_vec_toarray(vec_in(v)); }

/* ── 127.45: arr.slice(start;end) ───────────────────────────────────────
 *
 * There was no array slice glue at all: `xs.slice(a;b)` on an @i64 resolved to
 * tk_str_slice_w (the UFCS `slice` entry in src/llvm.c is unconditional), which
 * ran strlen over the backing block and returned 0 / garbage — `j.print` of the
 * result showed zeros. This is the array receiver's target.
 *
 * Half-open [start, end), clamped to [0, len]; start >= end yields an empty
 * array. Elements are copied one word each, so str / f64 / nested-array
 * elements slice exactly like i64 ones. The result is a fresh block (rc 1);
 * the source is untouched, matching toke's value semantics for arrays.
 */
int64_t tk_arr_slice_w(int64_t arr, int64_t start, int64_t end_) {
    int64_t len = tk_arr_len(arr);
    if (start < 0) start = 0;
    if (end_ > len) end_ = len;
    if (start > len) start = len;
    int64_t n = end_ - start;
    if (n < 0) n = 0;
    int64_t h = tk_arr_alloc(n, n);
    if (!h) return 0;
    if (n > 0) {
        const int64_t *src = (const int64_t *)(intptr_t)arr;
        int64_t *dst = (int64_t *)(intptr_t)h;
        memcpy(dst, src + start, (size_t)n * sizeof(int64_t));
    }
    return h;
}

/* Module form `arr.slice(a;start;end)` (`i=arr:std.array;`) resolves through
 * the generic tk_<module>_<method>_w rule — same semantics (cf. 127.16 join). */
int64_t tk_array_slice_w(int64_t arr, int64_t start, int64_t end_) {
    return tk_arr_slice_w(arr, start, end_);
}

/* ── 127.11: membership / search on an ARRAY receiver ───────────────────
 *
 * `a.contains(v)` / `a.indexof(v)` / `a.find(v)` had no array glue at all, so
 * codegen routed them to the std.str wrappers, which read the array's backing
 * block as a NUL-terminated string (SIGSEGV — a check-clean silent-wrong
 * class). These are the array targets: a linear scan over the i64 element
 * words. `find` is by value, not by predicate — the same relation `find` has
 * to `indexof` for strings (tk_str_find_w).
 *
 * The *str variants compare with strcmp so a `@str` array (from str.split,
 * str.chars, …) matches on content rather than on pointer identity.
 */
int64_t tk_arr_indexof_w(int64_t arr, int64_t v) {
    if (!arr) return -1;
    int64_t len = tk_arr_len(arr);
    const int64_t *el = (const int64_t *)(intptr_t)arr;
    for (int64_t i = 0; i < len; i++)
        if (el[i] == v) return i;
    return -1;
}
int64_t tk_arr_indexofstr_w(int64_t arr, int64_t s) {
    if (!arr || !s) return -1;
    int64_t len = tk_arr_len(arr);
    const int64_t *el = (const int64_t *)(intptr_t)arr;
    const char *needle = (const char *)(intptr_t)s;
    for (int64_t i = 0; i < len; i++) {
        const char *cand = (const char *)(intptr_t)el[i];
        if (cand && !strcmp(cand, needle)) return i;
    }
    return -1;
}
int64_t tk_arr_find_w(int64_t arr, int64_t v) { return tk_arr_indexof_w(arr, v); }
int64_t tk_arr_findstr_w(int64_t arr, int64_t s) { return tk_arr_indexofstr_w(arr, s); }
int64_t tk_arr_contains_w(int64_t arr, int64_t v) { return tk_arr_indexof_w(arr, v) >= 0; }
int64_t tk_arr_containsstr_w(int64_t arr, int64_t s) { return tk_arr_indexofstr_w(arr, s) >= 0; }

/* Module forms `arr.contains(a;v)` / `arr.indexof(a;v)` / `arr.find(a;v)`
 * (`i=arr:std.array;`) resolve through the generic tk_<module>_<method>_w
 * rule — same semantics (cf. 127.16 join, 127.45 slice). */
int64_t tk_array_contains_w(int64_t arr, int64_t v) { return tk_arr_contains_w(arr, v); }
int64_t tk_array_indexof_w(int64_t arr, int64_t v) { return tk_arr_indexof_w(arr, v); }
int64_t tk_array_find_w(int64_t arr, int64_t v) { return tk_arr_find_w(arr, v); }
