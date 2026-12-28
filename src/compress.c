/*
 * compress.c — `tkc --compress` / `--decompress`.  The input rule, the form
 * and the round trip are stated in compress.h.
 *
 * Both directions walk the input twice with the same code: once to check it
 * all, with no output, and once to write.  Keys and values are copied as the
 * JSON text they are, never decoded and encoded again.
 */

#include "compress.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static const char MAGIC[] = "TK:JSON:";
#define MAGIC_LEN (sizeof MAGIC - 1)

/* ── Reading JSON text ───────────────────────────────────────────────── */

typedef struct {
    const char      *s;
    size_t           len, pos;
    CompressRefusal *refusal;
} Scan;

static int refuse(Scan *sc, size_t at, const char *why)
{
    sc->refusal->at = at;
    sc->refusal->why = why;
    return 0;
}

/* The next byte, or -1 at the end. */
static int peek(const Scan *sc)
{
    return sc->pos < sc->len ? (unsigned char)sc->s[sc->pos] : -1;
}

static int take(Scan *sc, char c)
{
    if (peek(sc) != (unsigned char)c) return 0;
    sc->pos++;
    return 1;
}

static void skip_space(Scan *sc)
{
    int c;
    while ((c = peek(sc)) == ' ' || c == '\t' || c == '\n' || c == '\r') sc->pos++;
}

static int is_digit(int c) { return c >= '0' && c <= '9'; }

static int hex_value(int c)
{
    if (is_digit(c)) return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Length of the UTF-8 character at p (n bytes left), 0 if it is not one:
 * overlong forms, surrogates and values past U+10FFFF are not (RFC 3629). */
static size_t utf8_len(const unsigned char *p, size_t n)
{
    size_t need = p[0] < 0x80 ? 1 : p[0] >= 0xC2 && p[0] <= 0xDF ? 2
                : (p[0] & 0xF0) == 0xE0 ? 3 : p[0] >= 0xF0 && p[0] <= 0xF4 ? 4 : 0;
    if (need == 0 || need > n) return 0;
    for (size_t i = 1; i < need; i++)
        if ((p[i] & 0xC0) != 0x80) return 0;
    if ((p[0] == 0xE0 && p[1] < 0xA0) || (p[0] == 0xED && p[1] > 0x9F) ||
        (p[0] == 0xF0 && p[1] < 0x90) || (p[0] == 0xF4 && p[1] > 0x8F)) return 0;
    return need;
}

static int scan_string(Scan *sc)
{
    size_t start = sc->pos;
    if (!take(sc, '"')) return refuse(sc, start, "a string was expected here");
    for (;;) {
        int c = peek(sc);
        if (c < 0) return refuse(sc, start, "this string is not closed");
        if (c < 0x20) return refuse(sc, sc->pos, "a string holds an unescaped control character");
        if (c == '"') { sc->pos++; return 1; }
        if (c != '\\') {
            size_t n = utf8_len((const unsigned char *)sc->s + sc->pos, sc->len - sc->pos);
            if (n == 0) return refuse(sc, sc->pos, "a string holds bytes that are not UTF-8");
            sc->pos += n;
            continue;
        }
        size_t at = sc->pos++;
        switch (peek(sc)) {
        case '"': case '\\': case '/': case 'b': case 'f': case 'n': case 'r': case 't':
            sc->pos++;
            break;
        case 'u':
            sc->pos++;
            for (int k = 0; k < 4; k++, sc->pos++)
                if (hex_value(peek(sc)) < 0)
                    return refuse(sc, at, "a \\u escape needs four hexadecimal digits");
            break;
        default:
            return refuse(sc, at, "this is not a JSON escape");
        }
    }
}

static int scan_digits(Scan *sc)
{
    if (!is_digit(peek(sc))) return refuse(sc, sc->pos, "a number needs a digit here");
    while (is_digit(peek(sc))) sc->pos++;
    return 1;
}

static int scan_number(Scan *sc)
{
    (void)take(sc, '-');
    size_t first = sc->pos;
    if (!scan_digits(sc)) return 0;
    if (sc->s[first] == '0' && sc->pos > first + 1)
        return refuse(sc, first, "a JSON number has no leading zero");
    if (take(sc, '.') && !scan_digits(sc)) return 0;
    if (take(sc, 'e') || take(sc, 'E')) {
        if (!take(sc, '+')) (void)take(sc, '-');
        if (!scan_digits(sc)) return 0;
    }
    return 1;
}

/* A string, number, true, false or null. */
static int scan_value(Scan *sc)
{
    static const char *const words[] = { "true", "false", "null" };
    int c = peek(sc);
    if (c == '"') return scan_string(sc);
    if (c == '-' || is_digit(c)) return scan_number(sc);
    if (c == '{' || c == '[')
        return refuse(sc, sc->pos, "a value is an object or an array, and records must be flat");
    for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
        size_t n = strlen(words[i]);
        if (sc->len - sc->pos >= n && memcmp(sc->s + sc->pos, words[i], n) == 0) {
            sc->pos += n;
            return 1;
        }
    }
    return refuse(sc, sc->pos, "a JSON value was expected here");
}

/* ── The keys ────────────────────────────────────────────────────────── */

typedef struct { const char *p; size_t len; } Key;   /* quotes included */
typedef struct { Key *v; size_t n, cap; } Keys;

static int add_key(Keys *keys, const char *p, size_t len)
{
    if (keys->n == keys->cap) {
        size_t cap = keys->cap ? keys->cap * 2 : 16;
        if (cap > SIZE_MAX / sizeof(Key)) return 0;
        Key *v = realloc(keys->v, cap * sizeof(Key));
        if (!v) return 0;
        keys->v = v;
        keys->cap = cap;
    }
    keys->v[keys->n].p = p;
    keys->v[keys->n++].len = len;
    return 1;
}

/* The UTF-16 code units a checked JSON string stands for, one at a time, so
 * that two spellings of one string compare equal. */
typedef struct { const unsigned char *p, *end; int low; } Units;

static Units units_of(const Key *k)
{
    const unsigned char *p = (const unsigned char *)k->p;
    Units u = { p + 1, p + k->len - 1, -1 };
    return u;
}

static int next_unit(Units *u)   /* -1 at the end */
{
    if (u->low >= 0) { int low = u->low; u->low = -1; return low; }
    if (u->p == u->end) return -1;
    const unsigned char *p = u->p;
    if (p[0] == '\\') {
        u->p += p[1] == 'u' ? 6 : 2;
        switch (p[1]) {
        case 'b': return '\b';
        case 'f': return '\f';
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'u': return hex_value(p[2]) << 12 | hex_value(p[3]) << 8 |
                         hex_value(p[4]) << 4 | hex_value(p[5]);
        default:  return p[1];
        }
    }
    size_t n = utf8_len(p, (size_t)(u->end - p));
    u->p += n;
    if (n == 1) return p[0];
    if (n == 2) return (p[0] & 0x1F) << 6 | (p[1] & 0x3F);
    if (n == 3) return (p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F);
    int c = ((p[0] & 0x07) << 18 | (p[1] & 0x3F) << 12 | (p[2] & 0x3F) << 6 | (p[3] & 0x3F))
            - 0x10000;
    u->low = 0xDC00 | (c & 0x3FF);
    return 0xD800 | c >> 10;
}

static int same_string_order(const void *a, const void *b)
{
    Units x = units_of(a), y = units_of(b);
    for (;;) {
        int cx = next_unit(&x), cy = next_unit(&y);
        if (cx != cy) return cx < cy ? -1 : 1;
        if (cx < 0) return 0;
    }
}

/* Refuse when two keys are one string.  Sorted, so n keys do not cost n * n
 * comparisons.  On COMPRESS_OK the keys are as they were. */
static CompressStatus check_keys_differ(Scan *sc, const Keys *keys)
{
    if (keys->n < 2) return COMPRESS_OK;
    Key *v = malloc(keys->n * sizeof(Key));
    if (!v) return COMPRESS_NOMEM;
    memcpy(v, keys->v, keys->n * sizeof(Key));
    qsort(v, keys->n, sizeof(Key), same_string_order);
    CompressStatus st = COMPRESS_OK;
    for (size_t i = 1; i < keys->n && st == COMPRESS_OK; i++) {
        if (same_string_order(&v[i - 1], &v[i]) != 0) continue;
        const char *later = v[i - 1].p > v[i].p ? v[i - 1].p : v[i].p;
        refuse(sc, (size_t)(later - sc->s), "a record has this key twice");
        st = COMPRESS_REFUSED;
    }
    free(v);
    return st;
}

/* ── JSON records to the compressed form ─────────────────────────────── */

/* Walk the array.  With no `out`, check it, and collect the first record's
 * keys and the number of records; with one, write the record lines. */
static CompressStatus walk_records(Scan *sc, Keys *keys, size_t *records, FILE *out)
{
    sc->pos = 0;
    *records = 0;
    skip_space(sc);
    if (!take(sc, '[')) { refuse(sc, sc->pos, "the input is not a JSON array"); return COMPRESS_REFUSED; }
    skip_space(sc);
    if (peek(sc) == ']') { refuse(sc, sc->pos, "the array holds no records"); return COMPRESS_REFUSED; }
    do {
        skip_space(sc);
        if (!take(sc, '{')) { refuse(sc, sc->pos, "an object was expected here"); return COMPRESS_REFUSED; }
        skip_space(sc);
        if (peek(sc) == '}') { refuse(sc, sc->pos, "this record has no keys"); return COMPRESS_REFUSED; }
        size_t k = 0;
        do {
            skip_space(sc);
            size_t at = sc->pos;
            if (!scan_string(sc)) return COMPRESS_REFUSED;
            const char *key = sc->s + at;
            size_t klen = sc->pos - at;
            if (*records == 0 && !out) {
                if (!add_key(keys, key, klen)) return COMPRESS_NOMEM;
            } else if (k == keys->n || keys->v[k].len != klen ||
                       memcmp(keys->v[k].p, key, klen) != 0) {
                refuse(sc, at, "this is not the first record's key at this place");
                return COMPRESS_REFUSED;
            }
            skip_space(sc);
            if (!take(sc, ':')) { refuse(sc, sc->pos, "a ':' was expected here"); return COMPRESS_REFUSED; }
            skip_space(sc);
            at = sc->pos;
            if (!scan_value(sc)) return COMPRESS_REFUSED;
            if (out) {
                if (k > 0) putc(',', out);
                fwrite(sc->s + at, 1, sc->pos - at, out);
            }
            k++;
            skip_space(sc);
        } while (take(sc, ','));
        if (peek(sc) != '}') { refuse(sc, sc->pos, "a ',' or '}' was expected here"); return COMPRESS_REFUSED; }
        if (k < keys->n) { refuse(sc, sc->pos, "this record lacks a key the first one has"); return COMPRESS_REFUSED; }
        sc->pos++;
        if (out) putc('\n', out);
        ++*records;
        skip_space(sc);
    } while (take(sc, ','));
    if (!take(sc, ']')) { refuse(sc, sc->pos, "a ',' or ']' was expected here"); return COMPRESS_REFUSED; }
    skip_space(sc);
    if (sc->pos < sc->len) { refuse(sc, sc->pos, "there is more text after the array"); return COMPRESS_REFUSED; }
    return COMPRESS_OK;
}

CompressStatus compress_records(const char *in, size_t len, FILE *out,
                                CompressRefusal *refusal)
{
    if (len > COMPRESS_JSON_MAX) return COMPRESS_TOO_BIG;
    Scan sc = { in, len, 0, refusal };
    Keys keys = { NULL, 0, 0 };
    size_t records = 0;
    CompressStatus st = walk_records(&sc, &keys, &records, NULL);
    if (st == COMPRESS_OK) st = check_keys_differ(&sc, &keys);
    if (st == COMPRESS_OK) {
        fprintf(out, "%s%zu\n", MAGIC, records);
        for (size_t k = 0; k < keys.n; k++) {
            fwrite(keys.v[k].p, 1, keys.v[k].len, out);
            putc(k + 1 < keys.n ? ',' : '\n', out);
        }
        st = walk_records(&sc, &keys, &records, out);
    }
    free(keys.v);
    return st;
}

/* ── The compressed form to JSON ─────────────────────────────────────── */

/* The first line.  Sets *records, which is at least 1. */
static int scan_header(Scan *sc, size_t *records)
{
    if (sc->len < MAGIC_LEN || memcmp(sc->s, MAGIC, MAGIC_LEN) != 0)
        return refuse(sc, 0, "the input does not begin with TK:JSON:");
    sc->pos = MAGIC_LEN;
    if (!is_digit(peek(sc)) || peek(sc) == '0')
        return refuse(sc, sc->pos, "the number of records was expected here");
    *records = 0;
    for (; is_digit(peek(sc)); sc->pos++) {
        *records = *records * 10 + (size_t)(peek(sc) - '0');
        if (*records > sc->len)   /* a record takes at least two bytes */
            return refuse(sc, MAGIC_LEN, "the input is too short for this number of records");
    }
    if (!take(sc, '\n'))
        return refuse(sc, sc->pos, "a line break was expected after the number of records");
    return 1;
}

/* Walk the record lines from sc->pos.  With no `out`, check them and count the
 * bytes of their values; with one, write the JSON. */
static int walk_lines(Scan *sc, const Keys *keys, size_t records, uint64_t *value_bytes, FILE *out)
{
    *value_bytes = 0;
    for (size_t r = 0; r < records; r++) {
        if (sc->pos == sc->len)
            return refuse(sc, sc->pos, "the input ends before the last record");
        if (out) fputs(r ? ",{" : "{", out);
        for (size_t k = 0; k < keys->n; k++) {
            size_t at = sc->pos;
            if (!scan_value(sc)) return 0;
            *value_bytes += sc->pos - at;
            if (out) {
                if (k > 0) putc(',', out);
                fwrite(keys->v[k].p, 1, keys->v[k].len, out);
                putc(':', out);
                fwrite(sc->s + at, 1, sc->pos - at, out);
            }
            int last = k + 1 == keys->n;
            if (!take(sc, last ? '\n' : ','))
                return refuse(sc, sc->pos, last ? "a line break was expected after the last value of this record"
                                                : "a ',' was expected here: this record has too few values");
        }
        if (out) putc('}', out);
    }
    return sc->pos == sc->len || refuse(sc, sc->pos, "there is more text after the last record");
}

CompressStatus decompress_records(const char *in, size_t len, FILE *out,
                                  CompressRefusal *refusal)
{
    if (len > COMPRESS_FORM_MAX) return COMPRESS_TOO_BIG;
    Scan sc = { in, len, 0, refusal };
    Keys keys = { NULL, 0, 0 };
    size_t records = 0;
    CompressStatus st = COMPRESS_REFUSED;
    if (!scan_header(&sc, &records)) return st;

    uint64_t key_bytes = 0, value_bytes = 0;
    do {
        size_t at = sc.pos;
        if (!scan_string(&sc)) goto done;
        if (!add_key(&keys, in + at, sc.pos - at)) { st = COMPRESS_NOMEM; goto done; }
        key_bytes += sc.pos - at;
    } while (take(&sc, ','));
    if (!take(&sc, '\n')) {
        refuse(&sc, sc.pos, "a ',' or a line break was expected after this key");
        goto done;
    }
    size_t body = sc.pos;
    if (!walk_lines(&sc, &keys, records, &value_bytes, NULL)) goto done;
    st = check_keys_differ(&sc, &keys);
    if (st != COMPRESS_OK) goto done;

    /* Every record repeats every key, so a small hostile form could stand for
     * terabytes.  Each factor is at most COMPRESS_FORM_MAX: no overflow. */
    if (1 + records * (key_bytes + 2 * (uint64_t)keys.n + 2) + value_bytes > COMPRESS_JSON_MAX) {
        refuse(&sc, MAGIC_LEN, "the JSON would be larger than any input --compress accepts");
        st = COMPRESS_REFUSED;
        goto done;
    }
    putc('[', out);
    sc.pos = body;
    (void)walk_lines(&sc, &keys, records, &value_bytes, out);
    putc(']', out);
done:
    free(keys.v);
    return st;
}
