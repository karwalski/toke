/* SPDX-License-Identifier: MIT */
/*
 * toml.c — Implementation of the std.toml standard library module.
 *
 * Wrapper around tomlc17 (CK Tan, MIT licence), a TOML 1.1 parser vendored
 * unmodified at stdlib/vendor/tomlc17/ (127.743).
 *
 * How a document is held.  tomlc17 returns a toml_result_t: a tree of
 * toml_datum_t nodes plus a pool that owns every string.  The tree is never
 * changed after the parse, so a node's address is stable until the document
 * is freed.  A std.toml table is therefore the address of its TOML_TABLE
 * node; a document's is the address of the root node, the first member of
 * the TomlDoc that owns the whole result.
 *
 * Story: 55.6.2, 127.743
 */

#include "toml.h"
#include "tk_runtime.h" /* 127.272: TK_TLS for g_toml_err */
#include "file.h"   /* 121.74: file_read -- AMB-07, $isdir, FIFO-safe */
#include "../../stdlib/vendor/tomlc17/tomlc17.h"
#include <stdlib.h>
#include "tk_c99_string.h" /* 127.439: C99 strstr on glibc */
#include <stdio.h>

/*
 * Internal helper — create a TomlErr result.
 */
static TomlResult toml_err(const char *msg)
{
    TomlResult r = {NULL, 1, NULL};
    r.err_msg = msg ? msg : "toml error";
    return r;
}

typedef struct { toml_datum_t top; toml_result_t res; } TomlDoc;

/*
 * The value at `key`, or NULL.  Keys are compared as C strings, not with
 * tomlc17's toml_get: a $str ends at its first 0 byte (runtime-abi.md 3.1),
 * so the key `"a\u0000b"`, which toml.keys lists as "a", is found as "a".
 * toml_nul_clash refuses a table where that would name two keys.
 */
static const toml_datum_t *toml_at(const void *tab, const char *key)
{
    const toml_datum_t *t = (const toml_datum_t *)tab;
    for (int32_t i = 0; i < t->u.tab.size; i++)
        if (strcmp(t->u.tab.key[i], key) == 0) return &t->u.tab.value[i];
    return NULL;
}

/*
 * 113.B.4 — toml_miss: the reason an accessor failed.
 *
 * Every accessor used to say "key not found or not a string" (or integer,
 * boolean; "section not found" for a table), so a typo in a key could not be
 * told from a value of the wrong type -- and the caller's fix differs.  The
 * message says which: `key not found` when the table has no such key, else
 * the accessor's own `wrongtype` reason.
 */
static const char *toml_miss(const toml_datum_t *v, const char *wrongtype)
{
    return v ? wrongtype : "key not found";
}

/*
 * toml_load — parse a TOML string.
 *
 * Returns a TomlResult whose ok is the document's root table (a TomlDoc).
 * On success the caller owns it and releases it with toml_free_root().
 * On error, err_msg describes the parse failure.
 *
 * 127.272: err_msg points into this thread's g_toml_err and is valid until
 * the next toml_load on the same thread -- the contract csv.c (g_csv_err)
 * and file.c (file_err_ring, 127.594) keep.  It used to be a malloc'd copy
 * of the parser's stack buffer that nothing ever freed: the glue stored the
 * pointer in the error box, which the runtime reuses and never frees
 * (127.109), so every failed toml.load leaked 256 bytes.  A message that must
 * outlive the next call is the CALLER's copy to make: toml_glue.c's
 * toml_raise copies it through tk_err_msg(), the stdlib's message ring.
 */
static TK_TLS char g_toml_err[256];

/*
 * 127.743 — toml_set_msg: tomlc17's message, in the form std.toml documents.
 *
 * tomlc17 writes "(line 3) duplicate key"; std.toml's messages read
 * "line 3: duplicate key" (docs/stdlib/toml.md).  The four parser limits get
 * a sentence that names the limit ("stack overflow" for a 31st nested
 * bracket tells a user nothing), and "ENDL" a plain word.  An upgrade that
 * rewords one of them is caught by test/conform/C2781.  A message can quote
 * a key and is cut at 199 bytes, so a UTF-8 sequence cut in half at its end
 * is dropped.
 */
static const struct { const char *raw, *text; } toml_texts[] = {
    { "stack overflow",     "arrays or inline tables nested more than 30 deep (std.toml's limit)" },
    { "array too large",    "array has more than 16384 elements (std.toml's limit)" },
    { "while parsing array: array too large",
                            "array has more than 16384 elements (std.toml's limit)" },
    { "table too large",    "table has more than 16384 keys (std.toml's limit)" },
    { "too many key parts", "key has more than 10 dotted parts (std.toml's limit)" },
    { "ENDL expected",      "extra characters after the value or table header" },
};

/* Does line `line` (from 1) of src hold a control character TOML forbids? */
static int toml_line_has_ctl(const char *src, int line)
{
    while (line > 1 && *src) if (*src++ == '\n') line--;
    for (; *src && *src != '\n'; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == 0x7f || (c < 0x20 && c != '\t' && !(c == '\r' && src[1] == '\n'))) return 1;
    }
    return 0;
}

/*
 * The line on which the string src leaves open begins, or 0.  Only for a
 * document tomlc17 read up to an unterminated triple-quoted string, so a
 * quote outside a comment always opens a string, and every one before the
 * last is closed.
 */
static int toml_open_line(const char *s)
{
    int line = 1;
    while (*s) {
        char q = *s;
        if (q == '#') { while (*s && *s != '\n') s++; continue; }
        if (q != '"' && q != '\'') { if (q == '\n') line++; s++; continue; }
        int opened = line, triple = s[1] == q && s[2] == q;
        s += triple ? 3 : 1;
        /* of four or five quotes in a row the last three close */
        while (*s && !(triple ? s[0] == q && s[1] == q && s[2] == q && s[3] != q : *s == q)) {
            if (q == '"' && *s == '\\' && s[1]) s++;
            if (*s == '\n') line++;
            s++;
        }
        if (!*s) return opened;
        s += triple ? 3 : 1;
    }
    return 0;
}

static void toml_set_msg(const char *raw, const char *src)
{
    int line = 0, used = 0;
    const char *text = raw;
    if (sscanf(raw, "(line %d) %n", &line, &used) == 1 && used > 0) {
        text = raw + used;
        /* A missing closing quote runs into the newline, and tomlc17 counts
         * that newline before it reports: it names the line after the
         * mistake.  With no forbidden character on the line it names, the
         * newline itself was the "invalid char". */
        if (line > 1 && strcmp(text, "invalid char in string") == 0 && !toml_line_has_ctl(src, line)) {
            line--;
            text = "unterminated string";
        }
        /* An open """ or ''' runs to the end of the document, which is the
         * line tomlc17 names; the mistake is where the string begins. */
        if (strcmp(text, "unterminated \"\"\"") == 0 ||
            strcmp(text, "unterminated multiline lit string") == 0) {
            int opened = toml_open_line(src);
            if (opened) line = opened;
        }
        for (size_t i = 0; i < sizeof toml_texts / sizeof toml_texts[0]; i++)
            if (strcmp(text, toml_texts[i].raw) == 0) { text = toml_texts[i].text; break; }
    } else if (strncmp(raw, "invalid UTF8 char", 17) == 0) {
        const char *on = strstr(raw, "on line ");
        if (on && sscanf(on, "on line %d", &line) == 1) text = "invalid UTF-8";
    }
    int len = line > 0 ? snprintf(g_toml_err, sizeof g_toml_err, "line %d: %s", line, text)
                       : snprintf(g_toml_err, sizeof g_toml_err, "%s", text[0] ? text : "parse error");

    size_t n = len < 0 ? 0 : (size_t)len, k = 0;
    if (n >= sizeof g_toml_err) n = sizeof g_toml_err - 1;
    while (k < 3 && k < n && ((unsigned char)g_toml_err[n - 1 - k] & 0xC0) == 0x80) k++;
    if (k < n) {
        unsigned char c = (unsigned char)g_toml_err[n - 1 - k];
        size_t want = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (k < want) g_toml_err[n - 1 - k] = '\0';
    }
}

/*
 * 127.743 — two keys of one table that differ only after a U+0000 (`"a"` and
 * `"a\u0000b"`) are one key to every $str: toml.keys would list "a" twice and
 * an accessor could only ever reach the first.  Refuse the document, as it
 * always was ("key exists"), rather than answer with the wrong value.
 * Returns the line of the second key, 0 if there is none, -1 if there is no
 * memory to look.  The keys are sorted, not compared pair by pair: a table
 * may hold 16384 of them, and a document many such tables.  Recursion is
 * bounded by the parser's own nesting limits.
 */
typedef struct { const char *key; int line; } TomlKeyLine;

static int toml_key_cmp(const void *a, const void *b)
{
    const TomlKeyLine *x = (const TomlKeyLine *)a, *y = (const TomlKeyLine *)b;
    int c = strcmp(x->key, y->key);
    return c ? c : (x->line > y->line) - (x->line < y->line);
}

static int toml_nul_clash(const toml_datum_t *d)
{
    int32_t n = d->type == TOML_TABLE ? d->u.tab.size
              : d->type == TOML_ARRAY ? d->u.arr.size : 0;
    int32_t z = n;   /* the first key that holds a U+0000 */
    if (d->type == TOML_TABLE)
        for (z = 0; z < n; z++)
            if (memchr(d->u.tab.key[z], 0, (size_t)d->u.tab.len[z])) break;
    if (z < n) {
        TomlKeyLine *k = (TomlKeyLine *)malloc((size_t)n * sizeof *k);
        if (!k) return -1;
        for (int32_t i = 0; i < n; i++) {
            k[i].key = d->u.tab.key[i];
            k[i].line = d->u.tab.value[i].lineno;
        }
        qsort(k, (size_t)n, sizeof *k, toml_key_cmp);
        int line = 0;
        for (int32_t i = 1; i < n; i++)
            if (strcmp(k[i - 1].key, k[i].key) == 0 && (!line || k[i].line < line)) line = k[i].line;
        free(k);
        if (line) return line;
    }
    for (int32_t i = 0; i < n; i++) {
        int line = toml_nul_clash(d->type == TOML_TABLE ? &d->u.tab.value[i] : &d->u.arr.elem[i]);
        if (line) return line;
    }
    return 0;
}

/*
 * 113.B.4 — the registry of live top-level tables, so toml.free is safe to
 * call on any handle a program holds.
 *
 * A `$tomlval` is either a document (from toml.load / toml.loadfile), which
 * owns its whole tree, or a view into one (toml.section, toml.sectionarr).
 * toke cannot tell the two apart by type, and a view is an address inside its
 * document's tree, which nothing may free.  So toml_load records every
 * document it returns here, and
 * toml_free_root frees only a recorded document, once: on a view, an
 * already-freed document, or any other value it does nothing.
 *
 * Guarded by a spinlock (the tables may be shared between tasks); the
 * registry is a plain array, append on load, swap-remove on free.
 */
static void       **g_toml_roots;
static int64_t      g_toml_nroots, g_toml_caproots;
static int          g_toml_roots_lock;

static void toml_roots_lock(void)
{
    while (__atomic_exchange_n(&g_toml_roots_lock, 1, __ATOMIC_ACQUIRE)) { /* spin */ }
}
static void toml_roots_unlock(void)
{
    __atomic_store_n(&g_toml_roots_lock, 0, __ATOMIC_RELEASE);
}

static int toml_root_add(void *tab)
{
    int rc = 0;
    toml_roots_lock();
    if (g_toml_nroots == g_toml_caproots) {
        int64_t nc = g_toml_caproots ? g_toml_caproots * 2 : 16;
        void **n = (void **)realloc(g_toml_roots, (size_t)nc * sizeof *n);
        if (!n) rc = -1;
        else { g_toml_roots = n; g_toml_caproots = nc; }
    }
    if (rc == 0) g_toml_roots[g_toml_nroots++] = tab;
    toml_roots_unlock();
    return rc;
}

int toml_free_root(void *tab)
{
    int found = 0;
    if (!tab) return 0;
    toml_roots_lock();
    for (int64_t i = 0; i < g_toml_nroots; i++) {
        if (g_toml_roots[i] == tab) {
            g_toml_roots[i] = g_toml_roots[--g_toml_nroots];
            found = 1;
            break;
        }
    }
    toml_roots_unlock();
    if (found) {
        TomlDoc *doc = (TomlDoc *)tab;   /* top is its first member */
        toml_free(doc->res);
        free(doc);
    }
    return found;
}

/*
 * 127.743 — TOML documents are UTF-8, and tomlc17 checks that only when asked,
 * through an option that is one unsynchronised process-wide variable.  Every
 * load passes here before it parses: the first one sets the option under the
 * lock, and taking the lock orders that write before every other load's reads
 * of it, on any thread.  Nothing else in the stdlib calls toml_set_option.
 */
static void toml_options_once(void)
{
    static int done;
    toml_roots_lock();
    if (!done) {
        toml_option_t opt = toml_default_option();
        opt.check_utf8 = true;
        toml_set_option(opt);
        done = 1;
    }
    toml_roots_unlock();
}

TomlResult toml_load(const char *src)
{
    TomlResult r = {NULL, 0, NULL};
    if (!src) return toml_err("null input");

    /* tomlc17 takes an int length and allocates at most 1 GiB at a time. */
    size_t n = strlen(src);
    if (n >= ((size_t)1 << 30)) return toml_err("document is 1 GiB or larger");

    toml_options_once();
    toml_result_t res = toml_parse(src, (int)n);
    if (!res.ok) {
        toml_set_msg(res.errmsg, src);   /* a failed result owns nothing */
        return toml_err(g_toml_err);
    }
    int clash = toml_nul_clash(&res.toptab);
    if (clash) {
        toml_free(res);
        if (clash < 0) return toml_err("out of memory");
        snprintf(g_toml_err, sizeof g_toml_err,
                 "line %d: duplicate key (a $str ends at U+0000)", clash);
        return toml_err(g_toml_err);
    }
    TomlDoc *doc = (TomlDoc *)malloc(sizeof *doc);
    if (doc) {
        doc->top = res.toptab;
        doc->res = res;
    }
    if (!doc || toml_root_add(doc) != 0) {
        /* Not tracked means toml.free could never release it; refuse rather
         * than hand out a table that leaks by construction. */
        toml_free(res);
        free(doc);
        return toml_err("out of memory");
    }
    r.ok = doc;
    return r;
}

/*
 * toml_load_file — read a TOML file and parse it.
 *
 * 121.74: read through std.file's file_read(), not a plain fopen().  fopen
 * followed a symlinked final path component -- the AMB-07 rule every
 * std.file read enforces with O_NOFOLLOW -- and on Darwin it opened a
 * directory, whose fseek/ftell/fread do not fail, so a directory parsed as
 * an empty TOML document.  file_read refuses both ("final path component is
 * a symlink ..." and "is a directory"), and does not hang on a FIFO with no
 * writer (121.73).
 */
TomlResult toml_load_file(const char *path)
{
    if (!path) return toml_err("null path");
    StrFileResult fr = file_read(path);
    if (fr.is_err) return toml_err(fr.err.msg ? fr.err.msg : "file read failed");
    TomlResult r = toml_load(fr.ok);
    free((void *)fr.ok);
    return r;
}

void toml_free_table(void *tab)
{
    (void)toml_free_root(tab);
}

/*
 * 127.743 — toml_slot: node `v` read as `kind` -- 's' string, 'i' integer,
 * 'd' float, 'b' boolean, 't' table -- into an i64 slot.  1 on success, 0 if
 * the value has another type (or there is no memory for the string's copy).
 * Every accessor and every array element is read here, so an element is
 * accepted exactly when the same value under a key would be.
 *
 * TOML types its numbers.  'i' reads integers only; 'd' reads a float, and an
 * integer as the nearest double, so a config author need not write 1.0
 * (121.68).  A string is a malloc'd copy, the caller's to free.
 */
static int toml_slot(const toml_datum_t *v, char kind, int64_t *slot)
{
    double d;
    switch (kind) {
    case 's': {
        if (v->type != TOML_STRING) return 0;
        char *c = strdup(v->u.str.ptr);   /* a $str ends at U+0000 */
        if (!c) return 0;
        *slot = (int64_t)(intptr_t)c;
        return 1;
    }
    case 'i':
        if (v->type != TOML_INT64) return 0;
        *slot = v->u.int64;
        return 1;
    case 'd':
        if (v->type == TOML_FP64)       d = v->u.fp64;
        else if (v->type == TOML_INT64) d = (double)v->u.int64;
        else return 0;
        memcpy(slot, &d, sizeof *slot);
        return 1;
    case 'b':
        if (v->type != TOML_BOOLEAN) return 0;
        *slot = v->u.boolean ? 1 : 0;
        return 1;
    default:
        if (v->type != TOML_TABLE) return 0;
        *slot = (int64_t)(intptr_t)v;
        return 1;
    }
}

/* The value at `key` as `kind`, or the reason there is none (NULL = success). */
static const char *toml_read(void *tab, const char *key, char kind,
                             const char *wrongtype, int64_t *slot)
{
    if (!tab || !key) return "null argument";
    const toml_datum_t *v = toml_at(tab, key);
    return v && toml_slot(v, kind, slot) ? NULL : toml_miss(v, wrongtype);
}

/*
 * toml_get_str — get a string value from a table by key (malloc'd; the
 * caller frees it).
 */
TomlStrResult toml_get_str(void *tab, const char *key)
{
    TomlStrResult r = {NULL, 0, NULL};
    int64_t v = 0;
    r.err_msg = toml_read(tab, key, 's', "key is not a string", &v);
    r.is_err = r.err_msg != NULL;
    r.ok = (const char *)(intptr_t)v;
    return r;
}

/*
 * toml_get_i64 — get an integer value from a table by key.
 */
TomlI64Result toml_get_i64(void *tab, const char *key)
{
    TomlI64Result r = {0, 0, NULL};
    r.err_msg = toml_read(tab, key, 'i', "key is not an integer", &r.ok);
    r.is_err = r.err_msg != NULL;
    return r;
}

/*
 * toml_get_bool — get a boolean value from a table by key.
 */
TomlBoolResult toml_get_bool(void *tab, const char *key)
{
    TomlBoolResult r = {0, 0, NULL};
    int64_t v = 0;
    r.err_msg = toml_read(tab, key, 'b', "key is not a boolean", &v);
    r.is_err = r.err_msg != NULL;
    r.ok = (int)v;
    return r;
}

/*
 * toml_get_section — get a sub-table by key.
 * Returns a non-owning pointer into the parent table; do not free separately.
 */
TomlResult toml_get_section(void *tab, const char *key)
{
    TomlResult r = {NULL, 0, NULL};
    int64_t v = 0;
    r.err_msg = toml_read(tab, key, 't', "key is not a table", &v);
    r.is_err = r.err_msg != NULL;
    r.ok = (void *)(intptr_t)v;
    return r;
}

/*
 * 121.68 — toml_get_f64: a float value from a table by key; an integer is
 * read as the nearest double (toml_slot).
 */
TomlF64Result toml_get_f64(void *tab, const char *key)
{
    TomlF64Result r = {0.0, 0, NULL};
    int64_t v = 0;
    r.err_msg = toml_read(tab, key, 'd', "key is not a float", &v);
    r.is_err = r.err_msg != NULL;
    memcpy(&r.ok, &v, sizeof r.ok);
    return r;
}

/*
 * 121.68 — toml_has: is `key` present in this table, whatever its value --
 * a string, number, bool, date, array or sub-table.  `key` is one key of
 * this table, not a dotted path: `server.port` is found by
 * toml.section(cfg; "server") then toml.has(server; "port").
 */
int toml_has(void *tab, const char *key)
{
    return tab && key && toml_at(tab, key) != NULL;
}

/*
 * 113.B.4 — toml_get_arr: the array at `key`, element by element, each read
 * as `kind` by toml_slot.  An empty array is a success with len 0.  Slot
 * encoding: a string pointer (malloc'd, the caller's), the integer, the
 * double's bit pattern, 0/1, or a non-owning table view.  On failure
 * `err_msg` is `key not found`, `key is not an array`, or `array element N is
 * not a <type>` (N from 0), in a per-thread buffer valid until the next call
 * on the thread.
 */
static TK_TLS char g_toml_arr_err[64];

TomlArrResult toml_get_arr(void *tab, const char *key, char kind)
{
    TomlArrResult r = {NULL, 0, 0, NULL};
    if (!tab || !key) { r.is_err = 1; r.err_msg = "null argument"; return r; }
    const toml_datum_t *a = toml_at(tab, key);
    if (!a || a->type != TOML_ARRAY) {
        r.is_err = 1;
        r.err_msg = toml_miss(a, "key is not an array");
        return r;
    }
    int32_t n = a->u.arr.size;
    if (n <= 0) return r;
    r.data = (int64_t *)malloc((size_t)n * sizeof(int64_t));
    if (!r.data) { r.is_err = 1; r.err_msg = "out of memory"; return r; }
    const char *what = kind == 's' ? "a string"  : kind == 'i' ? "an integer" :
                       kind == 'd' ? "a float"   : kind == 'b' ? "a boolean"  :
                                     "a table";
    for (int32_t i = 0; i < n; i++) {
        if (!toml_slot(&a->u.arr.elem[i], kind, &r.data[i])) {
            if (kind == 's') for (int32_t j = 0; j < i; j++) free((void *)(intptr_t)r.data[j]);
            free(r.data);
            r.data = NULL;
            r.is_err = 1;
            snprintf(g_toml_arr_err, sizeof g_toml_arr_err,
                     "array element %d is not %s", (int)i, what);
            r.err_msg = g_toml_arr_err;
            return r;
        }
    }
    r.len = n;
    return r;
}

/*
 * 113.B.4 — toml_count / toml_keys: the keys of one table, whatever their
 * values.  The order is documented (docs/stdlib/toml.md) and older than
 * tomlc17, whose tables are in document order: plain values, then arrays,
 * then sub-tables, each group in document order.  toml_keys fills
 * toml_count(tab) slots with pointers that belong to the table; a caller that
 * outlives it copies them.
 */
int64_t toml_count(void *tab)
{
    return tab ? (int64_t)((const toml_datum_t *)tab)->u.tab.size : 0;
}

void toml_keys(void *tab, int64_t *slots)
{
    if (!tab) return;
    const toml_datum_t *t = (const toml_datum_t *)tab;
    int64_t n = 0;
    for (int group = 0; group < 3; group++)
        for (int32_t i = 0; i < t->u.tab.size; i++) {
            toml_type_t ty = t->u.tab.value[i].type;
            if ((ty == TOML_ARRAY ? 1 : ty == TOML_TABLE ? 2 : 0) == group)
                slots[n++] = (int64_t)(intptr_t)t->u.tab.key[i];
        }
}
