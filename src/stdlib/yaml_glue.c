/* SPDX-License-Identifier: MIT */
/*
 * yaml_glue.c — i64-ABI wrappers for std.yaml (Story 136.32).
 *
 * std.yaml shipped a complete C parser/emitter (yaml.c, 602 lines), a
 * normative interface (stdlib/yaml.tki) and a full reference page
 * (docs/stdlib/yaml.md) — and not one of the nine documented entry points had
 * a wrapper, so every one of the page's ten examples died at link. The module
 * was documented end to end and unreachable from toke.
 *
 * The four wrappers that DID exist (parse/stringify/load/print — none of them
 * documented) lived in tk_web_glue.c, which src/stdlib_deps.c registers under
 * the HTTP module, so even those only linked when a program happened to import
 * std.http. They are moved here verbatim, the same extraction 114.35 did for
 * toon_glue.c, 114.31 for net_glue.c and 136.25 for ml_glue.c.
 *
 * This file is the exact analogue of toon_glue.c: yaml.h and toon.h declare
 * the same seven-function shape over the same result-struct family, so the
 * marshalling below matches toon's line for line, including the error
 * convention 114.53/127.67 established — set tk_current_error and still
 * return the real value, because 0 and false are legitimate results that the
 * 0 sentinel cannot distinguish from failure.  A failure stores a $yamlerr
 * {tag, msg} box, not the payload-less flag 1 (127.577, 127.601).
 */
#include "yaml.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "file.h"
#include "str.h"
#include "tk_array.h"
#include "capabilities.h"   /* 121.42 (5): yaml.load is an fs.read sink */

static int64_t f64_to_i64(double d) { int64_t i; memcpy(&i, &d, sizeof(i)); return i; }

/* 127.101/127.504: the thread-local slot and tk_err_box, declared once
 * (runtime-abi.md §7). */
#include "tk_runtime.h"

/* Yaml handles are stored as heap-allocated Yaml structs cast to i64. */

static int64_t yaml_heap(Yaml y) {
    Yaml *heap = (Yaml *)malloc(sizeof(Yaml));
    if (!heap) return 0;
    *heap = y;
    return (int64_t)(intptr_t)heap;
}

/* A failure stores a {tag, msg} box of $yamlerr's sum layout -- the tag is
 * YamlErrKind itself ($parse 0, $type 1, $missing 2, $toolarge 3; yaml.h) --
 * so the $err arm binds the variant, as toon_raise does for $toonerr
 * (127.241).  127.577 introduced it for yaml.fromjson. */
static int64_t yaml_raise(YamlErrKind kind, const char *msg) {
    int64_t *box = (int64_t *)tk_err_box(2 * (int64_t)sizeof(int64_t));
    box[0] = (int64_t)kind;
    box[1] = (int64_t)(intptr_t)(msg && *msg ? msg : "yaml: parse error");
    tk_current_error = (int64_t)(intptr_t)box;
    return 0;
}

/* 127.601: yaml.dec and the typed accessors raise a real box too.  Until
 * 2026-12-23 they stored the payload-less flag 1 (runtime-abi.md 7.2), so
 * `$err:e` bound nil and a match on $parse/$type/$missing died RT005: nil
 * dereference, the defect std.toon fixed in 127.241/127.246 (2).  The message
 * names the call and the key, and is copied through tk_err_msg's per-thread
 * ring (tk_runtime.c) because the key is the caller's string. */
static int64_t yaml_raise_at(const char *op, YamlErr e, int64_t key) {
    /* 127.737: the document, not the key, is at fault */
    if (e.at >= 0)
        return yaml_raise(e.kind, tk_err_msg("%s: %s at byte %lld", op, e.msg,
                                             (long long)e.at));
    if (e.kind == YAML_ERR_TOOLARGE || !key)
        return yaml_raise(e.kind, tk_err_msg("%s: %s", op,
                              e.msg && *e.msg ? e.msg : "parse error"));
    const char *why = e.kind == YAML_ERR_MISSING ? "missing key"
                    : (e.msg && *e.msg ? e.msg : "parse error");
    return yaml_raise(e.kind, tk_err_msg("%s: %s: %s", op, why,
                          key ? (const char *)(intptr_t)key : ""));
}
static int64_t yaml_raise_null(const char *op) {
    return yaml_raise(YAML_ERR_PARSE, tk_err_msg("%s: null yaml or key", op));
}

/* ── documented surface (stdlib/yaml.tki, docs/stdlib/yaml.md) ─────── */

int64_t tk_yaml_enc_w(int64_t v) {
    if (!v) return 0;
    const char *s = yaml_enc((const char *)(intptr_t)v);
    return (int64_t)(intptr_t)s;
}

int64_t tk_yaml_dec_w(int64_t s) {
    if (!s) return yaml_raise(YAML_ERR_PARSE, "yaml.dec: null input");
    YamlResult r = yaml_dec((const char *)(intptr_t)s);
    if (r.is_err) return yaml_raise_at("yaml.dec", r.err, 0);
    int64_t h = yaml_heap(r.ok);
    if (!h) return yaml_raise(YAML_ERR_PARSE, "yaml.dec: out of memory");
    tk_current_error = 0;   /* 127.123: an ok return MUST clear the slot. */
    return h;
}

/*
 * yaml.empty() : $yaml — the empty document.
 *
 * Every `mt yaml.dec(...)` in the documentation needs a $yaml for its $err
 * arm, and nothing else in the module can produce one: yaml.dec is the only
 * constructor and it is precisely the call that failed. The page has always
 * been written against `yaml.empty()`; it was simply never declared. Added to
 * stdlib/yaml.tki alongside this wrapper (and to std.toon, which carries the
 * same idiom on three of its pages).
 */
int64_t tk_yaml_empty_w(void) {
    Yaml y; y.raw = "";
    return yaml_heap(y);
}

int64_t tk_yaml_str_w(int64_t v, int64_t key) {
    if (!v || !key) return yaml_raise_null("yaml.str");
    Yaml *y = (Yaml *)(intptr_t)v;
    StrYamlResult r = yaml_str(*y, (const char *)(intptr_t)key);
    if (r.is_err) return yaml_raise_at("yaml.str", r.err, key);
    tk_current_error = 0;
    return (int64_t)(intptr_t)r.ok;
}

int64_t tk_yaml_i64_w(int64_t v, int64_t key) {
    if (!v || !key) return yaml_raise_null("yaml.i64");
    Yaml *y = (Yaml *)(intptr_t)v;
    I64YamlResult r = yaml_i64(*y, (const char *)(intptr_t)key);
    if (r.is_err) return yaml_raise_at("yaml.i64", r.err, key);
    tk_current_error = 0;
    return r.ok;
}

int64_t tk_yaml_f64_w(int64_t v, int64_t key) {
    if (!v || !key) return yaml_raise_null("yaml.f64");
    Yaml *y = (Yaml *)(intptr_t)v;
    F64YamlResult r = yaml_f64(*y, (const char *)(intptr_t)key);
    if (r.is_err) return yaml_raise_at("yaml.f64", r.err, key);
    tk_current_error = 0;
    return f64_to_i64(r.ok);
}

int64_t tk_yaml_bool_w(int64_t v, int64_t key) {
    if (!v || !key) return yaml_raise_null("yaml.bool");
    Yaml *y = (Yaml *)(intptr_t)v;
    BoolYamlResult r = yaml_bool(*y, (const char *)(intptr_t)key);
    if (r.is_err) return yaml_raise_at("yaml.bool", r.err, key);
    tk_current_error = 0;
    return (int64_t)r.ok;
}

/*
 * yaml.arr(y; key) : @($yaml)!$yamlerr.
 *
 * Returns a real toke array (tk_array.h layout) whose elements are heap Yaml
 * handles of the same shape tk_yaml_dec_w hands out, so each element can be
 * fed straight back into yaml.str/i64/f64/bool. Mirrors tk_toon_arr_w.
 */
int64_t tk_yaml_arr_w(int64_t v, int64_t key) {
    if (!v || !key) return yaml_raise_null("yaml.arr");
    Yaml *y = (Yaml *)(intptr_t)v;
    YamlArrayResult r = yaml_arr(*y, (const char *)(intptr_t)key);
    if (r.is_err) return yaml_raise_at("yaml.arr", r.err, key);

    int64_t n = (int64_t)r.ok.len;
    int64_t h = tk_arr_alloc(n, n);
    if (!h) {
        for (int64_t i = 0; i < n; i++) free((char *)r.ok.data[i].raw);
        free(r.ok.data);
        return yaml_raise(YAML_ERR_PARSE, "yaml.arr: out of memory");
    }
    int64_t *slots = (int64_t *)(intptr_t)h;
    for (int64_t i = 0; i < n; i++) {
        int64_t elem = yaml_heap(r.ok.data[i]);
        if (!elem) {
            /* slots[0..i) share their raw strings with r.ok.data[]. */
            for (int64_t j = 0; j < i; j++) free((void *)(intptr_t)slots[j]);
            for (int64_t j = 0; j < n; j++) free((char *)r.ok.data[j].raw);
            free(slots - TK_ARR_HDR);   /* the block tk_arr_alloc returned */
            free(r.ok.data);
            return yaml_raise(YAML_ERR_PARSE, "yaml.arr: out of memory");
        }
        slots[i] = elem;
    }
    free(r.ok.data);
    tk_current_error = 0;   /* 127.123: an ok return MUST clear the slot. */
    return h;
}

/* 127.577: yaml.fromjson(s:$str):$str!$yamlerr.  The YAML is refused, never
 * truncated, past 1 MiB + 64 bytes per input byte (at most 256 MiB) or past
 * 256 levels of nesting: $toolarge, whose messages are literals in yaml.c.
 * 127.600: an input that is not JSON is $parse, never a partial document;
 * its message ends with the byte offset of the first byte that is not JSON
 * (copied through tk_err_msg's per-thread ring, as yaml_raise_at's are). */
int64_t tk_yaml_fromjson_w(int64_t json) {
    if (!json) return yaml_raise(YAML_ERR_PARSE, "yaml.fromjson: null input");
    size_t at = 0;
    StrYamlResult r = yaml_from_json_at((const char *)(intptr_t)json, &at);
    if (r.is_err && r.err.kind == YAML_ERR_PARSE)
        return yaml_raise(r.err.kind, tk_err_msg("%s at byte %zu", r.err.msg, at));
    if (r.is_err) return yaml_raise(r.err.kind, r.err.msg);
    tk_current_error = 0;   /* 127.123: an ok return MUST clear the slot. */
    return (int64_t)(intptr_t)r.ok;
}

/* 127.704: yaml.tojson(y:$str):$str!$yamlerr.  It returned a plain $str, so
 * YAML it did not understand came back as wrong JSON.  Raised as
 * tk_yaml_fromjson_w raises. */
int64_t tk_yaml_tojson_w(int64_t v) {
    if (!v) return yaml_raise(YAML_ERR_PARSE, "yaml.tojson: null input");
    size_t at = 0;
    StrYamlResult r = yaml_to_json_at((const char *)(intptr_t)v, &at);
    if (r.is_err && r.err.kind == YAML_ERR_PARSE)
        return yaml_raise(r.err.kind, tk_err_msg("%s at byte %zu", r.err.msg, at));
    if (r.is_err) return yaml_raise(r.err.kind, r.err.msg);
    tk_current_error = 0;   /* 127.123: an ok return MUST clear the slot. */
    return (int64_t)(intptr_t)r.ok;
}

/* ── undocumented wrappers moved verbatim from tk_web_glue.c ───────── */

int64_t tk_yaml_parse_w(int64_t s) {
    if (!s) return 0;
    YamlResult r = yaml_dec((const char *)(intptr_t)s);
    if (r.is_err) return 0;
    return yaml_heap(r.ok);
}

int64_t tk_yaml_stringify_w(int64_t val) {
    if (!val) return 0;
    const char *s = yaml_enc((const char *)(intptr_t)val);
    return (int64_t)(intptr_t)s;
}

/* 121.42 (5): reads the file named by the program -- fs.read, like file.read. */
int64_t tk_yaml_load_w(int64_t path) {
    TK_REQUIRE_PATH(TK_CAP_FS_READ, (const char *)(intptr_t)path);   /* 138.19 */
    if (!path) return 0;
    StrFileResult fr = file_read((const char *)(intptr_t)path);
    if (fr.is_err || !fr.ok) return 0;
    YamlResult r = yaml_dec(fr.ok);
    if (r.is_err) return 0;
    return yaml_heap(r.ok);
}

int64_t tk_yaml_print_w(int64_t v) {
    if (!v) return 0;
    const char *s = yaml_enc((const char *)(intptr_t)v);
    if (s) printf("%s\n", s);
    return 0;
}

int64_t tk_yaml_getnestedmap_w(int64_t m, int64_t key) {
    if (!m || !key) return 0;
    Yaml *y = (Yaml *)(intptr_t)m;
    StrYamlResult r = yaml_str(*y, (const char *)(intptr_t)key);
    if (r.is_err || !r.ok) return 0;
    /* Treat the string value as raw YAML for a nested map */
    YamlResult nested = yaml_dec(r.ok);
    if (nested.is_err) return 0;
    return yaml_heap(nested.ok);
}

int64_t tk_yaml_getrootmap_w(int64_t doc) {
    return doc;
}

int64_t tk_yaml_getstring_w(int64_t m, int64_t key) {
    if (!m || !key) return 0;
    Yaml *y = (Yaml *)(intptr_t)m;
    StrYamlResult r = yaml_str(*y, (const char *)(intptr_t)key);
    if (r.is_err) return 0;
    return (int64_t)(intptr_t)r.ok;
}

int64_t tk_yaml_maphaskey_w(int64_t m, int64_t key) {
    if (!m || !key) return 0;
    Yaml *y = (Yaml *)(intptr_t)m;
    StrYamlResult r = yaml_str(*y, (const char *)(intptr_t)key);
    return r.is_err ? 0 : 1;
}

int64_t tk_yaml_splitstr_w(int64_t s, int64_t delim) {
    if (!s) return 0;
    const char *str = (const char *)(intptr_t)s;
    const char *d = delim ? (const char *)(intptr_t)delim : ",";
    StrArray parts = str_split(str, d);
    StrArray *heap = (StrArray *)malloc(sizeof(StrArray));
    if (!heap) return 0;
    *heap = parts;
    return (int64_t)(intptr_t)heap;
}
