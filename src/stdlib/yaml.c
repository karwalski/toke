/* SPDX-License-Identifier: MIT */
/*
 * yaml.c — Implementation of std.yaml for the toke compiler runtime.
 *
 * Minimal YAML parser/emitter for toke. Handles:
 *   - Flat key-value mappings (key: value)
 *   - Simple sequences (- item)
 *   - Scalar types: strings, integers, floats, booleans, null
 *
 * Does NOT handle:
 *   - Anchors/aliases (&, *)
 *   - Multi-document streams (---)
 *   - Flow collections ({}, [])
 *   - Complex keys
 *   - Tags (!!)
 *
 * Story: 6.3.3
 */

#include "yaml.h"
#include "tk_strhdr.h"  /* 127.295: sealed strings, tk_strlen */
#include <stdlib.h>
#include <string.h>
#include "tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */
#include <stdio.h>
#include <errno.h>
#include <ctype.h>
#include <stdarg.h>

/*
 * 121.4 (PAR-01) replaced an overflowing `pos += snprintf(out+pos, cap-pos,…)`
 * with a clamp, which traded the overflow for silent truncation at a cap of
 * 2*strlen(input)+256 (an int, so it also overflowed past 1 GiB of input).
 * 122.2: both converters now append to a TkStrBuf, which grows instead.
 */
#include "strbuf.h"

/*
 * 127.295 (S1 step 5, fourteenth tranche): every string yaml.c returns to a
 * caller -- yaml_enc, yaml_str, yaml_from_json, yaml_to_json -- is sealed
 * (tks_alloc/tks_dup + tks_seal), so tk_strlen reads its length in O(1).
 * No C caller frees one: yaml_glue.c hands them to toke, and the tests and
 * fuzz-yaml never freed them (each producer has literal fallbacks -- "null",
 * "\"\"", "", "{}" -- so a free was never allowed).  A sealed string is never
 * freed, by anyone.  If the sealed copy cannot be made the converters hand
 * over their malloc'd buffer instead (read correctly, only with strlen).
 *
 * Stays malloc'd, on purpose: the element raws yaml_arr builds (internal
 * Yaml handle storage, never a str toke reads; yaml_arr frees them itself on
 * failure), and the TkStrBuf the converters build in.
 */

/* A sealed copy of b's contents past `skip` bytes, b freed; lit when the
 * buffer hit OOM (a partial string is never handed out). */
static const char *seal_buf(TkStrBuf *b, size_t skip, const char *lit) {
    size_t n = b->len;
    char *out = strbuf_take(b);
    if (!out) return lit;
    if (skip > n) skip = n;
    char *s = tks_dup(out + skip, n - skip);
    if (!s) {
        if (skip) memmove(out, out + skip, n - skip + 1);
        return out;
    }
    free(out);
    return s;
}

/* Bound converter recursion depth (121.6 companion) — indent grows by 2/level. */
#define YAML_MAX_INDENT 512

/* ------------------------------------------------------------------ */
/* Internal helpers                                                     */
/* ------------------------------------------------------------------ */

static YamlErr make_err(YamlErrKind kind, const char *msg) {
    YamlErr e; e.kind = kind; e.msg = msg; return e;
}

/* Skip spaces and tabs (not newlines) */
static const char *skip_inline_ws(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

/* Find the end of the current line */
static const char *find_eol(const char *p) {
    while (*p && *p != '\n' && *p != '\r') p++;
    return p;
}

/* Advance past newline */
static const char *skip_newline(const char *p) {
    if (*p == '\r') p++;
    if (*p == '\n') p++;
    return p;
}

/*
 * Find a key in YAML mapping.
 * Scans for "key: value" lines at the top indentation level.
 * Sets *val_start to the first char of value, *val_end past it.
 */
static int find_yaml_key(const char *raw, const char *key,
                         const char **val_start, const char **val_end) {
    size_t klen = tk_strlen(key);
    const char *p = raw;

    while (*p) {
        const char *line = skip_inline_ws(p);
        const char *eol = find_eol(line);

        /* Check if this line starts with "key:" */
        if ((size_t)(eol - line) >= klen + 1 &&
            strncmp(line, key, klen) == 0 &&
            line[klen] == ':') {

            const char *vs = skip_inline_ws(line + klen + 1);

            /* Handle inline value */
            if (vs < eol && *vs != '\0' && *vs != '\n') {
                /* Strip optional trailing comment */
                const char *ve = eol;
                /* Trim trailing whitespace */
                while (ve > vs && (*(ve - 1) == ' ' || *(ve - 1) == '\t')) ve--;
                /* Strip surrounding quotes if present */
                if (ve - vs >= 2 &&
                    ((*vs == '"' && *(ve - 1) == '"') ||
                     (*vs == '\'' && *(ve - 1) == '\''))) {
                    vs++;
                    ve--;
                }
                *val_start = vs;
                *val_end = ve;
                return 1;
            }

            /* Block scalar or sequence on next lines — return everything
               at deeper indentation */
            int base_indent = (int)(line - p);
            const char *block_start = skip_newline(eol);
            const char *block_end = block_start;
            while (*block_end) {
                const char *next_line = block_end;
                const char *content = skip_inline_ws(next_line);
                int indent = (int)(content - next_line);
                if (*content == '\n' || *content == '\0') {
                    block_end = skip_newline(content);
                    continue;
                }
                if (indent <= base_indent) break;
                block_end = skip_newline(find_eol(content));
            }
            *val_start = block_start;
            *val_end = block_end;
            return 1;
        }

        p = skip_newline(eol);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Public API                                                           */
/* ------------------------------------------------------------------ */

/* yaml_enc — encode a value to YAML string */
const char *yaml_enc(const char *v) {
    if (!v) return "null";
    /* Check if value needs quoting */
    int needs_quote = 0;
    const char *p = v;
    if (*p == '\0') needs_quote = 1;
    while (*p && !needs_quote) {
        if (*p == ':' || *p == '#' || *p == '[' || *p == ']' ||
            *p == '{' || *p == '}' || *p == ',' || *p == '&' ||
            *p == '*' || *p == '!' || *p == '|' || *p == '>' ||
            *p == '\'' || *p == '"' || *p == '%' || *p == '@' ||
            *p == '\n') {
            needs_quote = 1;
        }
        p++;
    }
    size_t n = tk_strlen(v);
    if (needs_quote) {
        char *buf = tks_alloc(n + 2);
        if (!buf) return "\"\"";
        buf[0] = '"';
        memcpy(buf + 1, v, n);
        buf[n + 1] = '"';
        buf[n + 2] = '\0';
        return tks_seal(buf, n + 2);
    }
    char *buf = tks_dup(v, n);
    return buf ? buf : "";
}

/* yaml_dec — validate and store raw YAML string */
YamlResult yaml_dec(const char *s) {
    YamlResult r = {0};
    if (!s || !*s) {
        r.is_err = 1;
        r.err = make_err(YAML_ERR_PARSE, "empty input");
        return r;
    }
    r.is_err = 0;
    r.ok.raw = s;
    return r;
}

/* yaml_str — extract a string value for key */
StrYamlResult yaml_str(Yaml y, const char *key) {
    StrYamlResult r = {0};
    const char *vs, *ve;
    if (!find_yaml_key(y.raw, key, &vs, &ve)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }
    size_t len = (size_t)(ve - vs);
    char *buf = tks_dup(vs, len);
    if (!buf) { r.is_err = 1; r.err = make_err(YAML_ERR_PARSE, "oom"); return r; }
    r.is_err = 0; r.ok = buf; return r;
}

/* yaml_i64 — extract an integer value for key */
I64YamlResult yaml_i64(Yaml y, const char *key) {
    I64YamlResult r = {0};
    const char *vs, *ve;
    if (!find_yaml_key(y.raw, key, &vs, &ve)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }
    char *end; errno = 0;
    int64_t v = (int64_t)strtoll(vs, &end, 10);
    if (end == vs || errno) {
        r.is_err = 1; r.err = make_err(YAML_ERR_TYPE, "not an i64"); return r;
    }
    r.is_err = 0; r.ok = v; return r;
}

/* yaml_f64 — extract a float value for key */
F64YamlResult yaml_f64(Yaml y, const char *key) {
    F64YamlResult r = {0};
    const char *vs, *ve;
    if (!find_yaml_key(y.raw, key, &vs, &ve)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }
    char *end; errno = 0;
    double v = strtod(vs, &end);
    if (end == vs || errno) {
        r.is_err = 1; r.err = make_err(YAML_ERR_TYPE, "not an f64"); return r;
    }
    r.is_err = 0; r.ok = v; return r;
}

/* yaml_bool — extract a boolean value for key */
BoolYamlResult yaml_bool(Yaml y, const char *key) {
    BoolYamlResult r = {0};
    const char *vs, *ve;
    if (!find_yaml_key(y.raw, key, &vs, &ve)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }
    size_t len = (size_t)(ve - vs);
    if (len == 4 && strncmp(vs, "true", 4) == 0) {
        r.is_err = 0; r.ok = 1; return r;
    }
    if (len == 5 && strncmp(vs, "false", 5) == 0) {
        r.is_err = 0; r.ok = 0; return r;
    }
    /* YAML also accepts yes/no, on/off */
    if (len == 3 && strncmp(vs, "yes", 3) == 0) {
        r.is_err = 0; r.ok = 1; return r;
    }
    if (len == 2 && strncmp(vs, "no", 2) == 0) {
        r.is_err = 0; r.ok = 0; return r;
    }
    r.is_err = 1; r.err = make_err(YAML_ERR_TYPE, "not a bool"); return r;
}

/* 121.43 (5): one predicate for "this line is a sequence item", used by
 * both passes of yaml_arr.  The counting pass took only "- " and "-\n"; the
 * extraction pass took ANY line starting with '-'.  So a block such as
 *     -5
 *     - a
 *     - b
 * was counted as two items and extracted as "5" and "a" -- a value that was
 * never an item, and the last real item dropped.  A '-' starts an item only
 * when followed by a space, a tab, a line end or the end of the block (YAML
 * 1.2 8.2.1); "-5" and "--x" are scalars and are not items. */
static int yaml_is_seq_item(const char *line, const char *end) {
    if (line >= end || *line != '-') return 0;
    if (line + 1 >= end) return 1;
    char c = line[1];
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\0';
}

/* yaml_arr — extract a YAML sequence as YamlArray */
YamlArrayResult yaml_arr(Yaml y, const char *key) {
    YamlArrayResult r = {0};
    const char *vs, *ve;
    if (!find_yaml_key(y.raw, key, &vs, &ve)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }

    /* Count sequence items */
    uint64_t count = 0;
    const char *p = vs;
    while (p < ve) {
        const char *line = skip_inline_ws(p);
        if (yaml_is_seq_item(line, ve)) count++;
        const char *eol = find_eol(line);
        p = skip_newline(eol);
    }

    Yaml *arr = (Yaml *)malloc(count * sizeof(Yaml));
    if (!arr && count > 0) {
        r.is_err = 1; r.err = make_err(YAML_ERR_PARSE, "oom"); return r;
    }

    /* Extract items -- the same predicate, so idx reaches exactly count */
    p = vs;
    uint64_t idx = 0;
    while (p < ve && idx < count) {
        const char *line = skip_inline_ws(p);
        if (yaml_is_seq_item(line, ve)) {
            const char *item = skip_inline_ws(line + 1);
            const char *eol = find_eol(item);
            if (eol > ve) eol = ve;
            /* Trim trailing whitespace */
            while (eol > item && (*(eol - 1) == ' ' || *(eol - 1) == '\t')) eol--;
            size_t len = eol > item ? (size_t)(eol - item) : 0;
            char *val = (char *)malloc(len + 1);
            if (!val) {
                /* 121.41: this was unchecked -- memcpy through NULL. */
                for (uint64_t i = 0; i < idx; i++) free((char *)arr[i].raw);
                free(arr);
                r.is_err = 1; r.err = make_err(YAML_ERR_PARSE, "oom"); return r;
            }
            memcpy(val, item, len);
            val[len] = '\0';
            /* Strip quotes */
            if (len >= 2 && ((val[0] == '"' && val[len - 1] == '"') ||
                             (val[0] == '\'' && val[len - 1] == '\''))) {
                memmove(val, val + 1, len - 2);
                val[len - 2] = '\0';
            }
            arr[idx].raw = val;
            idx++;
        }
        const char *eol = find_eol(line);
        p = skip_newline(eol);
    }

    r.is_err = 0;
    r.ok.data = arr;
    r.ok.len = idx;
    return r;
}

/* ------------------------------------------------------------------ */
/* JSON <-> YAML conversion                                             */
/* ------------------------------------------------------------------ */

/* Forward declarations for JSON parsing helpers */
static const char *json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

static const char *json_skip_string(const char *p) {
    if (*p != '"') return p;
    p++;
    while (*p) {
        if (*p == '\\') { p++; if (*p) p++; continue; }   /* 121.5: no OOB on trailing '\' */
        if (*p == '"') return p + 1;
        p++;
    }
    return p;
}

static const char *json_skip_value(const char *p);

static const char *json_skip_array(const char *p) {
    if (*p != '[') return p;
    p++;
    p = json_skip_ws(p);
    if (*p == ']') return p + 1;
    while (*p) {
        p = json_skip_value(json_skip_ws(p));
        p = json_skip_ws(p);
        if (*p == ']') return p + 1;
        if (*p == ',') { p++; continue; }
        return p;
    }
    return p;
}

static const char *json_skip_object(const char *p) {
    if (*p != '{') return p;
    p++;
    p = json_skip_ws(p);
    if (*p == '}') return p + 1;
    while (*p) {
        p = json_skip_string(json_skip_ws(p));
        p = json_skip_ws(p);
        if (*p == ':') p++;
        p = json_skip_value(json_skip_ws(p));
        p = json_skip_ws(p);
        if (*p == '}') return p + 1;
        if (*p == ',') { p++; continue; }
        return p;
    }
    return p;
}

/* 127.544: the literals true/false/null were skipped as a fixed p+4 / p+5,
 * so a document ending inside one (`[t`, `{"a":n`) left p past the string's
 * terminator and every later read was out of bounds (heap-buffer-overflow
 * under ASan; a loop over whatever memory followed).  Skip at most n bytes,
 * never the terminator. */
static const char *json_skip_lit(const char *p, int n) {
    while (n-- > 0 && *p) p++;
    return p;
}

static const char *json_skip_value(const char *p) {
    p = json_skip_ws(p);
    if (*p == '"') return json_skip_string(p);
    if (*p == '{') return json_skip_object(p);
    if (*p == '[') return json_skip_array(p);
    if (*p == 't') return json_skip_lit(p, 4);
    if (*p == 'f') return json_skip_lit(p, 5);
    if (*p == 'n') return json_skip_lit(p, 4);
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        if (*p == '-') p++;
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.') { p++; while (*p >= '0' && *p <= '9') p++; }
        if (*p == 'e' || *p == 'E') {
            p++;
            if (*p == '+' || *p == '-') p++;
            while (*p >= '0' && *p <= '9') p++;
        }
        return p;
    }
    return p;
}

/*
 * 127.577: the output bound of yaml_from_json.  A block element is indented
 * two columns per level, so an element d arrays deep costs 2d + 1 bytes of
 * YAML besides its own text, however short its JSON: a 60,511-byte array nested 256 deep around 30,000
 * one-byte elements made 15,485,534 bytes of YAML (255.9x, 35 MB RSS), and a
 * 4 MiB request body would make about 1 GB.  The YAML may be at most
 * YAML_JSON_FLOOR + YAML_JSON_RATIO x the input length, and never more than
 * YAML_JSON_CEIL; past that the call returns YAML_ERR_TOOLARGE and no
 * document, never a truncated one (a cut document is a silent wrong answer).
 *
 * Why these numbers (the same as toon.tojson's, 127.546): every JSON document
 * in the workspace outside the adversarial fuzz inputs (the toke tree, ooke,
 * the website, toke-test-programs and toke-mcp: 12,916 documents counting
 * each file as found and minified, the JSON blocks of the docs and each YAML
 * config re-encoded as JSON) converts at 2.13x or less, and nests at most 9
 * levels deep.  64 lets minified arrays of one-byte scalars through at any
 * size up to 63 levels deep (2d + 2 bytes of YAML for each 2 of JSON); the
 * 1 MiB floor means no input whose YAML is under 1 MiB is ever refused, and
 * the 256 MiB ceiling caps what any one call can make the process allocate.
 *
 * The length is measured first, by a pass that writes nothing, so an input
 * past the bound is refused before any output is allocated; the second pass
 * writes exactly that many bytes into a buffer reserved once.
 *
 * The depth limit (YAML_JSON_MAX_DEPTH, counted by yaml_json_check since
 * 127.600; YAML_MAX_INDENT, 121.6, in the converter) is the same kind of
 * limit: more than 256 nested arrays or objects are refused with
 * YAML_ERR_TOOLARGE too.  Until 127.577 the converter stopped there and
 * returned the document written so far (a 400-deep array: 66,562 bytes of
 * YAML with its innermost 144 levels missing), which is also a silent wrong
 * answer.
 */
#define YAML_JSON_RATIO 64u
#define YAML_JSON_FLOOR ((size_t)1 << 20)   /* 1 MiB */
#define YAML_JSON_CEIL  ((size_t)1 << 28)   /* 256 MiB */

static const char YAML_JSON_TOOLARGE[] =
    "yaml.fromjson: the YAML would exceed the output bound "
    "(1 MiB + 64 bytes per input byte, at most 256 MiB)";
static const char YAML_JSON_TOODEEP[] =
    "yaml.fromjson: the JSON nests more than 256 levels deep";

/* The most bytes yaml_from_json may return for an input of `inlen` bytes. */
static size_t yaml_json_bound(size_t inlen) {
    if (inlen > (YAML_JSON_CEIL - YAML_JSON_FLOOR) / YAML_JSON_RATIO)
        return YAML_JSON_CEIL;
    return YAML_JSON_FLOOR + inlen * YAML_JSON_RATIO;
}

/*
 * 127.600: yaml_from_json converts JSON only.  Until then the converter was
 * lenient: an element it could not read ended the conversion with the YAML
 * written so far (`[1@]` -> "- 1\n- ", a 60 KiB sequence ending in '@' ->
 * 120,002 bytes), elided elements converted as empty ones (`[1,,2]` ->
 * "- 1\n-\n- 2"), a truncated literal converted as its prefix (`[t` -> "- t")
 * and trailing bytes were ignored.  None of those inputs is JSON, and the
 * caller could not tell the result from a real conversion: a silent wrong
 * answer.  The input is now checked against the JSON grammar (RFC 8259 §2-7:
 * one value with optional whitespace around it, no trailing commas, strings
 * with no raw control character and only the escapes \" \\ \/ \b \f \n \r \t
 * \uXXXX, numbers -?(0|[1-9][0-9]*)(.[0-9]+)?([eE][+-]?[0-9]+)?, the
 * literals true/false/null) before anything is converted, and anything else
 * is YAML_ERR_PARSE with the byte offset of the first byte that is not JSON.
 * Bytes >= 0x80 are not checked as UTF-8; they pass through, as before.
 *
 * The check also owns the depth limit: at most YAML_JSON_MAX_DEPTH (256)
 * nested arrays or objects, counting an empty innermost `[]` or `{}`.  Until
 * 127.600 the converter's own cap counted only the levels that hold a
 * value, so 257 nested arrays converted when the innermost was empty and
 * were refused when it held an element, although the documentation says at
 * most 256 levels either way.  The recursion is bounded by the same limit.
 */
#define YAML_JSON_MAX_DEPTH 256

#define YJ_BAD(w) "yaml.fromjson: not valid JSON: " w

typedef struct {
    const char *base;   /* start of the input, for the offset */
    const char *at;     /* first byte that is not JSON */
    const char *why;    /* YJ_BAD message, or YAML_JSON_TOODEEP */
    int         deep;   /* 1: the depth limit, not the grammar */
} YCheck;

static int yc_fail(YCheck *c, const char *p, const char *why) {
    c->at = p; c->why = why; return 0;
}

static int yc_value(YCheck *c, const char **pp, int depth);

static int yc_digits(const char **pp) {
    const char *p = *pp;
    if (!(*p >= '0' && *p <= '9')) return 0;
    while (*p >= '0' && *p <= '9') p++;
    *pp = p;
    return 1;
}

static int yc_number(YCheck *c, const char **pp) {
    const char *p = *pp;
    if (*p == '-') p++;
    if (*p == '0') p++;
    else if (!(*p >= '1' && *p <= '9'))
        return yc_fail(c, p, YJ_BAD("expected a digit in a number"));
    else while (*p >= '0' && *p <= '9') p++;
    if (*p == '.') {
        p++;
        if (!yc_digits(&p))
            return yc_fail(c, p, YJ_BAD("expected a digit after '.' in a number"));
    }
    if (*p == 'e' || *p == 'E') {
        p++;
        if (*p == '+' || *p == '-') p++;
        if (!yc_digits(&p))
            return yc_fail(c, p, YJ_BAD("expected a digit in a number's exponent"));
    }
    *pp = p;
    return 1;
}

static int yc_hex(char ch) {
    return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
           (ch >= 'A' && ch <= 'F');
}

static int yc_string(YCheck *c, const char **pp) {
    const char *p = *pp + 1;                    /* past the opening quote */
    for (;;) {
        unsigned char ch = (unsigned char)*p;
        if (ch == 0)   return yc_fail(c, p, YJ_BAD("unterminated string"));
        if (ch == '"') { *pp = p + 1; return 1; }
        if (ch < 0x20) return yc_fail(c, p, YJ_BAD("control character in a string"));
        if (ch == '\\') {
            char e = p[1];
            if (e == 'u') {
                for (int i = 2; i < 6; i++)
                    if (!yc_hex(p[i]))
                        return yc_fail(c, p, YJ_BAD("\\u needs four hex digits"));
                p += 6;
                continue;
            }
            if (!e || !strchr("\"\\/bfnrt", e))
                return yc_fail(c, p, YJ_BAD("invalid escape in a string"));
            p += 2;
            continue;
        }
        p++;
    }
}

static int yc_literal(YCheck *c, const char **pp, const char *lit) {
    const char *p = *pp;
    for (const char *l = lit; *l; l++, p++)
        if (*p != *l) return yc_fail(c, *pp, YJ_BAD("expected true, false or null"));
    *pp = p;
    return 1;
}

/* An array or an object: open is '[' or '{', at depth `depth` (1-based). */
static int yc_container(YCheck *c, const char **pp, int depth) {
    const char *p = *pp;
    const char open = *p, close = open == '[' ? ']' : '}';
    if (depth > YAML_JSON_MAX_DEPTH) {
        c->deep = 1;
        return yc_fail(c, p, YAML_JSON_TOODEEP);
    }
    p = json_skip_ws(p + 1);
    if (*p == close) { *pp = p + 1; return 1; }
    for (;;) {
        if (open == '{') {
            if (*p != '"')
                return yc_fail(c, p, YJ_BAD("expected a string key"));
            if (!yc_string(c, &p)) return 0;
            p = json_skip_ws(p);
            if (*p != ':')
                return yc_fail(c, p, YJ_BAD("expected ':' after a key"));
            p++;
        }
        if (!yc_value(c, &p, depth)) return 0;
        p = json_skip_ws(p);
        if (*p == close) { *pp = p + 1; return 1; }
        if (*p != ',')
            return yc_fail(c, p, open == '[' ? YJ_BAD("expected ',' or ']'")
                                             : YJ_BAD("expected ',' or '}'"));
        p = json_skip_ws(p + 1);
    }
}

/* One value, with the whitespace before it; `depth` = enclosing levels. */
static int yc_value(YCheck *c, const char **pp, int depth) {
    const char *p = json_skip_ws(*pp);
    int ok;
    switch (*p) {
    case '[': case '{': ok = yc_container(c, &p, depth + 1); break;
    case '"': ok = yc_string(c, &p); break;
    case 't': ok = yc_literal(c, &p, "true"); break;
    case 'f': ok = yc_literal(c, &p, "false"); break;
    case 'n': ok = yc_literal(c, &p, "null"); break;
    case '-': case '0': case '1': case '2': case '3': case '4':
    case '5': case '6': case '7': case '8': case '9':
        ok = yc_number(c, &p); break;
    case 0:  return yc_fail(c, p, YJ_BAD("unexpected end of input"));
    default: return yc_fail(c, p, YJ_BAD("expected a value"));
    }
    if (ok) *pp = p;
    return ok;
}

/* 1 when json is one JSON value (with whitespace around it) nested at most
 * YAML_JSON_MAX_DEPTH deep; else 0 with c->at / c->why / c->deep set. */
static int yaml_json_check(const char *json, YCheck *c) {
    c->base = json; c->at = NULL; c->why = NULL; c->deep = 0;
    const char *p = json_skip_ws(json);
    if (!*p) return yc_fail(c, p, YJ_BAD("empty input"));
    if (!yc_value(c, &p, 0)) return 0;
    p = json_skip_ws(p);
    if (*p) return yc_fail(c, p, YJ_BAD("unexpected bytes after the value"));
    return 1;
}

/* Why the converter stopped (YSink.code). */
enum { YJ_OK = 0, YJ_NOPROGRESS = 1, YJ_TOODEEP = 2, YJ_TOOLARGE = 3 };

/* Where json_to_yaml_r writes: b NULL only counts. */
typedef struct {
    TkStrBuf *b;
    size_t    n;       /* bytes produced so far */
    size_t    limit;   /* yaml_json_bound of the input, + 1 (see below) */
    int       code;    /* YJ_*: nonzero stops every frame */
    int       lead;    /* the first byte produced is the newline that
                          yaml_from_json_r trims */
} YSink;

static void ys_put(YSink *o, const char *s, size_t n) {
    if (o->code) return;
    if (n > o->limit - o->n) { o->code = YJ_TOOLARGE; return; }
    if (o->n == 0 && n > 0) o->lead = s[0] == '\n';
    o->n += n;
    if (o->b) strbuf_appendn(o->b, s, n);
}

/* A newline and `indent` spaces. */
static void ys_line(YSink *o, int indent) {
    static const char sp[] = "                                "; /* 32 */
    ys_put(o, "\n", 1);
    while (indent > 0) {
        int k = indent < 32 ? indent : 32;
        ys_put(o, sp, (size_t)k);
        indent -= k;
    }
}

/* Recursive JSON-to-YAML with indentation.
 *
 * 127.542: every loop iteration below must consume input.  An element that
 * is none of { [ " and no literal json_skip_value knows (the fuzz input
 * `{"b":[1,2@]}`: '@') comes back with *pp unmoved; the sequence loop then
 * saw the same byte, not ']', and appended "\n- " forever (libFuzzer OOM at
 * 2 GiB).  The sequence loop now stops when an element made no progress
 * (YJ_NOPROGRESS), and a nonzero o->code unwinds every enclosing frame, so no
 * parent goes on to parse the bytes a child left behind.  The object loop
 * needs no such guard: each of its iterations consumes a key's '"' or
 * breaks.  The work is linear in the input.  An empty element on a comma
 * (`[1,,2]`, `{"a":,"b":1}`) consumes the comma.
 * 127.577: a container past the depth cap sets YJ_TOODEEP, and an output
 * past o->limit YJ_TOOLARGE; both make yaml_from_json_r return an error.
 * 127.600: yaml_from_json_at runs only on input yaml_json_check accepted,
 * so none of the malformed shapes above reaches it from there; the guards
 * stay, so the walk terminates on any input on its own. */
static void json_to_yaml_r(const char **pp, YSink *o, int indent) {
    if (o->code) return;
    const char *p = json_skip_ws(*pp);
    /* 121.6: the 257th nested array or object (indent 2 x 256) is too deep,
     * empty or not, as yaml_json_check counts it (127.600); the check has
     * refused such an input already, so this only keeps the recursion
     * bounded on its own. */
    if ((*p == '{' || *p == '[') && indent >= YAML_MAX_INDENT) {
        o->code = YJ_TOODEEP; return;
    }

    if (*p == '{') {
        p++;
        p = json_skip_ws(p);
        if (*p == '}') { *pp = p + 1; ys_put(o, "{}", 2); return; }
        while (*p && *p != '}') {
            /* Key */
            p = json_skip_ws(p);
            if (*p != '"') break;
            p++;
            const char *ks = p;
            while (*p && *p != '"') p++;
            ys_line(o, indent);
            ys_put(o, ks, (size_t)(p - ks));
            ys_put(o, ": ", 2);
            if (*p == '"') p++;
            p = json_skip_ws(p);
            if (*p == ':') p++;
            p = json_skip_ws(p);
            /* Value */
            json_to_yaml_r(&p, o, indent + 2);
            /* Only a stop from below ends this loop: it cannot spin, because
             * every iteration consumes a key's '"' or breaks at the key check
             * above, so a value that consumes nothing (`{"a":}`) still
             * converts as before. */
            if (o->code) break;
            p = json_skip_ws(p);
            if (*p == ',') p++;
        }
        if (!o->code && *p == '}') p++;
        *pp = p;
        return;
    }

    if (*p == '[') {
        p++;
        p = json_skip_ws(p);
        if (*p == ']') { *pp = p + 1; ys_put(o, "[]", 2); return; }
        while (*p && *p != ']') {
            p = json_skip_ws(p);
            ys_line(o, indent);
            ys_put(o, "- ", 2);
            const char *before = p;
            json_to_yaml_r(&p, o, indent + 2);
            if (o->code) break;
            /* 127.542: no progress (except on a comma) -- stop everything */
            if (p == before && *p != ',') { o->code = YJ_NOPROGRESS; break; }
            p = json_skip_ws(p);
            if (*p == ',') p++;
        }
        if (!o->code && *p == ']') p++;
        *pp = p;
        return;
    }

    if (*p == '"') {
        p++;
        const char *vs = p;
        while (*p && !(*p == '"' && *(p - 1) != '\\')) p++;
        ys_put(o, vs, (size_t)(p - vs));
        if (*p == '"') p++;
        *pp = p;
        return;
    }

    /* Number, boolean, null — copy literally */
    const char *start = p;
    p = json_skip_value(p);
    ys_put(o, start, (size_t)(p - start));
    *pp = p;
}

static StrYamlResult yaml_json_err(YamlErrKind kind, const char *msg) {
    StrYamlResult r; r.ok = NULL; r.is_err = 1;
    r.err = make_err(kind, msg);
    return r;
}

/*
 * yaml_from_json_at — convert JSON to YAML.
 *
 * .ok is a sealed string, or "" for a NULL input or an allocation failure
 * (unchanged behaviour).  .is_err, with no document, when:
 *   - the input is not JSON (127.600): YAML_ERR_PARSE, message
 *     "yaml.fromjson: not valid JSON: <what>", and *err_at (when err_at is
 *     not NULL) the byte offset of the first byte that is not JSON;
 *   - it nests more than 256 arrays or objects (127.577, counted by the
 *     check since 127.600): YAML_ERR_TOOLARGE, *err_at where the 257th opens;
 *   - the YAML would exceed yaml_json_bound() (127.577): YAML_ERR_TOOLARGE.
 * The check runs first, so a malformed input is refused before the bound is
 * measured and nothing partial is ever returned.
 */
StrYamlResult yaml_from_json_at(const char *json, size_t *err_at) {
    StrYamlResult res; res.ok = ""; res.is_err = 0;
    res.err = make_err(YAML_ERR_PARSE, NULL);
    if (err_at) *err_at = 0;
    if (!json) return res;

    YCheck c;
    if (!yaml_json_check(json, &c)) {
        if (err_at) *err_at = (size_t)(c.at - c.base);
        return yaml_json_err(c.deep ? YAML_ERR_TOOLARGE : YAML_ERR_PARSE, c.why);
    }

    /* Pass 1: measure, writing nothing.  The bound is on the document
     * returned, which loses the leading newline a top-level mapping or
     * sequence starts with: count to one past it, then judge what is left. */
    const size_t bound = yaml_json_bound(tk_strlen(json));
    YSink m = { NULL, 0, bound + 1, YJ_OK, 0 };
    const char *p = json;
    json_to_yaml_r(&p, &m, 0);
    if (m.code == YJ_TOODEEP)
        return yaml_json_err(YAML_ERR_TOOLARGE, YAML_JSON_TOODEEP);
    if (m.code == YJ_TOOLARGE || m.n - (size_t)m.lead > bound)
        return yaml_json_err(YAML_ERR_TOOLARGE, YAML_JSON_TOOLARGE);
    if (m.code)   /* YJ_NOPROGRESS: cannot follow the check; never partial */
        return yaml_json_err(YAML_ERR_PARSE, YJ_BAD("unreadable element"));

    /* Pass 2: the same walk, into a buffer of exactly that size. */
    TkStrBuf ob = TK_STRBUF_INIT;
    if (strbuf_reserve(&ob, m.n) < 0) { strbuf_free(&ob); return res; }
    YSink w = { &ob, 0, m.limit, YJ_OK, 0 };
    p = json;
    json_to_yaml_r(&p, &w, 0);
    /* Trim the leading newline a top-level mapping starts with. */
    size_t skip = (!ob.oom && ob.len && ob.buf[0] == '\n') ? 1 : 0;
    res.ok = seal_buf(&ob, skip, "");
    return res;
}

/* yaml_from_json_r — yaml_from_json_at without the offset. */
StrYamlResult yaml_from_json_r(const char *json) {
    return yaml_from_json_at(json, NULL);
}

/* yaml_from_json — yaml_from_json_r's document, or NULL when it is refused:
 * not JSON (127.600), or past the output bound or the depth limit (127.577). */
const char *yaml_from_json(const char *json) {
    StrYamlResult r = yaml_from_json_r(json);
    return r.is_err ? NULL : r.ok;
}

/*
 * yaml_to_json — convert simple YAML back to JSON.
 * Handles flat mappings and simple sequences.
 */
const char *yaml_to_json(const char *yaml_str) {
    if (!yaml_str) return "{}";
    const char *p = yaml_str;

    TkStrBuf ob = TK_STRBUF_INIT;

    /* Detect if top-level is a sequence or mapping */
    const char *first_line = skip_inline_ws(p);
    if (*first_line == '-') {
        /* Sequence */
        strbuf_appendf(&ob, "[");
        int first = 1;
        while (*p) {
            const char *line = skip_inline_ws(p);
            const char *eol = find_eol(line);
            if (line >= eol) { p = skip_newline(eol); continue; }

            if (*line == '-') {
                if (!first) strbuf_appendf(&ob, ",");
                first = 0;
                const char *item = skip_inline_ws(line + 1);
                if (*item == ' ') item++;
                const char *ie = eol;
                while (ie > item && (*(ie - 1) == ' ' || *(ie - 1) == '\t')) ie--;
                /* Check if numeric/bool/null */
                int is_num = 1;
                const char *check = item;
                if (check < ie && *check == '-') check++;
                if (check == ie) is_num = 0;
                while (check < ie) {
                    if (*check != '.' && !isdigit((unsigned char)*check)) { is_num = 0; break; }
                    check++;
                }
                size_t ilen = (size_t)(ie - item);
                int is_bool = (ilen == 4 && strncmp(item, "true", 4) == 0) ||
                              (ilen == 5 && strncmp(item, "false", 5) == 0) ||
                              (ilen == 4 && strncmp(item, "null", 4) == 0);
                if (is_num || is_bool) {
                    strbuf_appendf(&ob, "%.*s", (int)ilen, item);
                } else {
                    /* Strip quotes if present */
                    if (ilen >= 2 && ((*item == '"' && *(ie - 1) == '"') ||
                                      (*item == '\'' && *(ie - 1) == '\''))) {
                        item++; ie--; ilen -= 2;
                    }
                    strbuf_appendf(&ob, "\"%.*s\"", (int)ilen, item);
                }
            }
            p = skip_newline(eol);
        }
        strbuf_appendf(&ob, "]");
    } else {
        /* Mapping */
        strbuf_appendf(&ob, "{");
        int first = 1;
        while (*p) {
            const char *line = skip_inline_ws(p);
            const char *eol = find_eol(line);
            if (line >= eol) { p = skip_newline(eol); continue; }

            /* Find colon */
            const char *colon = line;
            while (colon < eol && *colon != ':') colon++;
            if (colon >= eol) { p = skip_newline(eol); continue; }

            if (!first) strbuf_appendf(&ob, ",");
            first = 0;

            /* Key */
            const char *ke = colon;
            while (ke > line && (*(ke - 1) == ' ' || *(ke - 1) == '\t')) ke--;
            strbuf_appendf(&ob, "\"%.*s\":", (int)(ke - line), line);

            /* Value */
            const char *vs = skip_inline_ws(colon + 1);
            const char *ve = eol;
            while (ve > vs && (*(ve - 1) == ' ' || *(ve - 1) == '\t')) ve--;
            /* Strip quotes */
            size_t vlen = (size_t)(ve - vs);
            if (vlen >= 2 && ((*vs == '"' && *(ve - 1) == '"') ||
                              (*vs == '\'' && *(ve - 1) == '\''))) {
                vs++; ve--; vlen -= 2;
            }
            int is_num = 1;
            const char *check = vs;
            if (check < ve && *check == '-') check++;
            if (check == ve) is_num = 0;
            while (check < ve) {
                if (*check != '.' && !isdigit((unsigned char)*check)) { is_num = 0; break; }
                check++;
            }
            int is_bool = (vlen == 4 && strncmp(vs, "true", 4) == 0) ||
                          (vlen == 5 && strncmp(vs, "false", 5) == 0) ||
                          (vlen == 4 && strncmp(vs, "null", 4) == 0);
            if (is_num || is_bool) {
                strbuf_appendf(&ob, "%.*s", (int)vlen, vs);
            } else {
                strbuf_appendf(&ob, "\"%.*s\"", (int)vlen, vs);
            }

            p = skip_newline(eol);
        }
        strbuf_appendf(&ob, "}");
    }

    return seal_buf(&ob, 0, "{}");
}
