/* SPDX-License-Identifier: MIT */
/*
 * yaml.c — Implementation of std.yaml for the toke compiler runtime.
 *
 * yaml_from_json writes block YAML for any JSON; yaml_to_json reads nested
 * block and one-line flow YAML and refuses what it does not read (see the
 * comment above TjRead for the exact subset).
 *
 * The keyed accessors (yaml_str, yaml_i64, ...) scan lines for a key and do
 * not follow nesting.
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

/* ------------------------------------------------------------------ */
/* Quoted scalars (127.640)                                             */
/*                                                                      */
/* yaml.fromjson writes a string as a double-quoted scalar when its     */
/* plain form would not read back as the same string, so the readers    */
/* below must read that form: until 127.640 they stripped the quotes    */
/* and left the escapes as text, and never matched a quoted key.        */
/* ------------------------------------------------------------------ */

/* s is an opening quote; the byte after its closing quote, or NULL when the
 * scalar does not close before e.  In "..." a backslash escapes the next
 * byte; in '...' a quote is written ''. */
static const char *quoted_end(const char *s, const char *e) {
    const char q = *s++;
    while (s < e) {
        if (q == '"' && *s == '\\') { s += 2; continue; }
        if (*s == q) {
            if (q == '\'' && s + 1 < e && s[1] == q) { s += 2; continue; }
            return s + 1;
        }
        s++;
    }
    return NULL;
}

/* The n hex digits at s (all before e), or -1. */
static int64_t hex_n(const char *s, const char *e, int n) {
    int64_t v = 0;
    if (e - s < n) return -1;
    for (int i = 0; i < n; i++) {
        const char c = s[i];
        int d;
        if (c >= '0' && c <= '9')      d = c - '0';
        else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
        else return -1;
        v = v * 16 + d;
    }
    return v;
}

/* The code point of the YAML 1.2 (5.7) escape at *ps, a backslash, all of it
 * before e; *ps moves past it.  A \uD8xx\uDCxx pair is one code point, as JSON
 * writes it; a lone surrogate and 0 come back as they are.  -1, with *ps
 * unmoved, when no YAML escape starts there. */
static int64_t yaml_escape(const char **ps, const char *e) {
    const char *s = *ps;
    if (s + 1 >= e) return -1;
    const char c = s[1];
    int64_t cp = -1;
    int digits = 0;
    switch (c) {
    case '0':  cp = 0;      break;
    case 'a':  cp = 0x07;   break;
    case 'b':  cp = 0x08;   break;
    case 't':  case '\t': cp = 0x09; break;
    case 'n':  cp = 0x0A;   break;
    case 'v':  cp = 0x0B;   break;
    case 'f':  cp = 0x0C;   break;
    case 'r':  cp = 0x0D;   break;
    case 'e':  cp = 0x1B;   break;
    case ' ': case '"': case '/': case '\\': cp = c; break;
    case 'N':  cp = 0x85;   break;
    case '_':  cp = 0xA0;   break;
    case 'L':  cp = 0x2028; break;
    case 'P':  cp = 0x2029; break;
    case 'x':  digits = 2;  break;
    case 'u':  digits = 4;  break;
    case 'U':  digits = 8;  break;
    default:   break;
    }
    if (digits) cp = hex_n(s + 2, e, digits);
    if (cp < 0 || cp > 0x10FFFF) return -1;
    s += 2 + digits;
    if (digits == 4 && cp >= 0xD800 && cp <= 0xDBFF && e - s >= 6
        && s[0] == '\\' && s[1] == 'u') {
        const int64_t lo = hex_n(s + 2, e, 4);
        if (lo >= 0xDC00 && lo <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            s += 6;
        }
    }
    *ps = s;
    return cp;
}

/* Append the text of the quoted scalar whose body (without its quotes) is
 * s..e, q its quote: the escapes of yaml_escape in "...", '' in '...'.
 * U+0000 and a lone surrogate become U+FFFD, as std.json's do, since a str can
 * hold neither.  A backslash that starts no YAML escape stays as it is
 * written. */
static void append_unquoted(TkStrBuf *b, const char *s, const char *e, char q) {
    while (s < e) {
        if (q == '\'' && *s == '\'' && s + 1 < e && s[1] == '\'') {
            strbuf_putc(b, '\''); s += 2; continue;
        }
        int64_t cp = q == '"' && *s == '\\' ? yaml_escape(&s, e) : -1;
        if (cp < 0) { strbuf_putc(b, *s++); continue; }
        if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
        strbuf_append_utf8(b, (uint32_t)cp);
    }
}

/* Strip the quotes of the scalar *s..*e; its quote character, or 0 when it is
 * plain. */
static char strip_quotes(const char **s, const char **e) {
    if (*e - *s < 2) return 0;
    const char q = **s;
    if ((q != '"' && q != '\'') || (*e)[-1] != q) return 0;
    (*s)++; (*e)--;
    return q;
}

/* 1 when c ends a YAML token: a blank, a line end or the end of the text. */
static int ws_or_end(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\0';
}

/* 1 when nothing but blanks and a comment is left between p and eol. */
static int rest_blank(const char *p, const char *eol) {
    const char *q = skip_inline_ws(p);
    return q >= eol || (*q == '#' && q > p);
}

/* 127.704: the end of the value that starts at s on a line ending at eol,
 * without its trailing blanks and comment.  A '#' starts a comment only after
 * a blank and outside quotes. */
static const char *value_end(const char *s, const char *eol) {
    const char *e = eol;
    if (*s == '"' || *s == '\'') {
        const char *qe = quoted_end(s, eol);
        if (qe && rest_blank(qe, eol)) return qe;
    }
    const int flow = *s == '[' || *s == '{';
    for (const char *q = s; q < eol; q++) {
        const char prev = q > s ? q[-1] : '\0';
        if (flow && (*q == '"' || *q == '\'')
            && (prev == '[' || prev == '{' || prev == ',' || prev == ':'
                || prev == ' ' || prev == '\t')) {
            const char *qe = quoted_end(q, eol);
            if (qe) { q = qe - 1; continue; }
        }
        if (*q == '#' && (prev == ' ' || prev == '\t')) { e = q; break; }
    }
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    return e;
}

/* 1 when the scalar s..e, plain or quoted, is the text `key`. */
static int scalar_is(const char *s, const char *e, const char *key, size_t klen) {
    const char q = strip_quotes(&s, &e);
    if (!q) return (size_t)(e - s) == klen && strncmp(s, key, klen) == 0;
    TkStrBuf b = TK_STRBUF_INIT;
    append_unquoted(&b, s, e, q);
    const int same = !b.oom && b.len == klen
                     && (klen == 0 || memcmp(b.buf, key, klen) == 0);
    strbuf_free(&b);
    return same;
}

/* When the line at line, ending at *eol, starts with the key `key`, plain or
 * quoted, the byte after its ':'; else NULL.  127.706: an explicit key
 * (`? key`, then `: value` on the next line) moves *eol to that line's end. */
static const char *match_key(const char *line, const char **eol,
                             const char *key, size_t klen) {
    if (*line == '?' && (line[1] == ' ' || line[1] == '\t')) {
        const char *k = skip_inline_ws(line + 1);
        const char *v = skip_inline_ws(skip_newline(*eol));
        if (*v != ':' || !ws_or_end(v[1])
            || !scalar_is(k, value_end(k, *eol), key, klen))
            return NULL;
        *eol = find_eol(v);
        return v + 1;
    }
    if (*line != '"' && *line != '\'') {
        if ((size_t)(*eol - line) >= klen + 1 && strncmp(line, key, klen) == 0
            && line[klen] == ':')
            return line + klen + 1;
        return NULL;
    }
    const char *qe = quoted_end(line, *eol);
    if (!qe) return NULL;
    const char *colon = skip_inline_ws(qe);
    if (colon >= *eol || *colon != ':') return NULL;
    return scalar_is(line, qe, key, klen) ? colon + 1 : NULL;
}

/*
 * Find a key in YAML mapping.
 * Scans for "key: value" lines at the top indentation level.
 * Sets *val_start to the first char of value, *val_end past it, and *quote to
 * the quote character stripped from around it (0: a plain value or a block).
 */
static int find_yaml_key(const char *raw, const char *key,
                         const char **val_start, const char **val_end,
                         char *quote) {
    size_t klen = tk_strlen(key);
    *quote = 0;
    const char *p = raw;

    while (*p) {
        const char *line = skip_inline_ws(p);
        const char *eol = find_eol(line);

        /* Check if this line starts with "key:" */
        const char *after = match_key(line, &eol, key, klen);
        if (after) {
            const char *vs = skip_inline_ws(after);

            /* Handle inline value */
            if (!rest_blank(after, eol)) {
                /* Without a trailing comment and blanks (127.704) */
                const char *ve = value_end(vs, eol);
                /* Strip surrounding quotes if present */
                *quote = strip_quotes(&vs, &ve);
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
    char quote;
    if (!find_yaml_key(y.raw, key, &vs, &ve, &quote)) {
        r.is_err = 1; r.err = make_err(YAML_ERR_MISSING, key); return r;
    }
    char *buf;
    if (quote) {                       /* 127.640: the text it stands for */
        TkStrBuf b = TK_STRBUF_INIT;
        append_unquoted(&b, vs, ve, quote);
        buf = b.oom ? NULL : tks_dup(strbuf_cstr(&b), b.len);
        strbuf_free(&b);
    } else {
        buf = tks_dup(vs, (size_t)(ve - vs));
    }
    if (!buf) { r.is_err = 1; r.err = make_err(YAML_ERR_PARSE, "oom"); return r; }
    r.is_err = 0; r.ok = buf; return r;
}

/* yaml_i64 — extract an integer value for key */
I64YamlResult yaml_i64(Yaml y, const char *key) {
    I64YamlResult r = {0};
    const char *vs, *ve;
    char quote;
    if (!find_yaml_key(y.raw, key, &vs, &ve, &quote)) {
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
    char quote;
    if (!find_yaml_key(y.raw, key, &vs, &ve, &quote)) {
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
    char quote;
    if (!find_yaml_key(y.raw, key, &vs, &ve, &quote)) {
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
    char quote;
    if (!find_yaml_key(y.raw, key, &vs, &ve, &quote)) {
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
            /* Without a trailing comment and blanks (127.704) */
            eol = eol <= item || rest_blank(line + 1, eol) ? item
                                                          : value_end(item, eol);
            const char q = strip_quotes(&item, &eol);
            TkStrBuf b = TK_STRBUF_INIT;
            append_unquoted(&b, item, eol, q);
            char *val = strbuf_take(&b);
            if (!val) {
                /* 121.41: this was unchecked -- memcpy through NULL. */
                for (uint64_t i = 0; i < idx; i++) free((char *)arr[i].raw);
                free(arr);
                r.is_err = 1; r.err = make_err(YAML_ERR_PARSE, "oom"); return r;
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
static const char YAML_JSON_REPEATED[] =
    "yaml.fromjson: YAML cannot hold an object with two members of the same name";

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

/*
 * The keys of the mappings being converted (127.704).  YAML wants the keys of a
 * mapping to be unique, and a JSON reader keeps one of two equal names, so a
 * repeated key is refused both ways.  A converter adds each key as it writes
 * it, and calls keys_repeated when the mapping ends, which takes that mapping's
 * keys off again.  Keys are compared as written to the output, where equal
 * strings have equal text, whatever escapes or quotes the input used.  Sorting
 * keeps a hostile document at O(n log n).
 */
typedef struct {
    size_t      off, len;  /* the key's text in the output buffer */
    const char *s;         /* the same as a pointer, set to sort */
    const char *at;        /* the key in the input */
} YKey;

typedef struct { YKey *v; size_t n, cap; } YKeys;

/* 0 when out of memory. */
static int keys_add(YKeys *ks, size_t off, size_t len, const char *at) {
    if (ks->n == ks->cap) {
        const size_t cap = ks->cap ? ks->cap * 2 : 16;
        if (cap > SIZE_MAX / sizeof *ks->v) return 0;
        YKey *v = realloc(ks->v, cap * sizeof *v);
        if (!v) return 0;
        ks->v = v;
        ks->cap = cap;
    }
    ks->v[ks->n++] = (YKey){ off, len, NULL, at };
    return 1;
}

static int key_cmp(const void *pa, const void *pb) {
    const YKey *a = pa, *b = pb;
    if (a->len != b->len) return a->len < b->len ? -1 : 1;
    const int c = memcmp(a->s, b->s, a->len);
    return c ? c : a->off < b->off ? -1 : a->off > b->off;
}

/* Take off the keys from `first` on, one mapping's; returns where the input
 * first repeats one of them, or NULL. */
static const char *keys_repeated(YKeys *ks, size_t first, const TkStrBuf *ob) {
    const size_t n = ks->n - first;
    ks->n = first;
    if (n < 2 || ob->oom) return NULL;
    YKey *v = ks->v + first;
    const char *at = NULL;
    for (size_t i = 0; i < n; i++) v[i].s = ob->buf + v[i].off;
    qsort(v, n, sizeof *v, key_cmp);
    for (size_t i = 1; i < n; i++)
        if (v[i].len == v[i - 1].len && memcmp(v[i].s, v[i - 1].s, v[i].len) == 0
            && (!at || v[i].at < at))
            at = v[i].at;
    return at;
}

/* Why the converter stopped (YSink.code). */
enum { YJ_OK = 0, YJ_NOPROGRESS = 1, YJ_TOODEEP = 2, YJ_TOOLARGE = 3,
       YJ_REPEATED = 4, YJ_NOMEM = 5 };

/* Where json_to_yaml_r writes: b NULL only counts. */
typedef struct {
    TkStrBuf *b;
    size_t    n;       /* bytes produced so far */
    size_t    chars;   /* the same in characters (127.706) */
    size_t    limit;   /* yaml_json_bound of the input, + 1 (see below) */
    int       code;    /* YJ_*: nonzero stops every frame */
    int       lead;    /* the first byte produced is the newline that
                          yaml_from_json_r trims */
    YKeys    *keys;    /* NULL: keys are not compared (the measuring pass) */
    const char *at;    /* YJ_REPEATED: the second key, in the input */
} YSink;

static void ys_put(YSink *o, const char *s, size_t n) {
    if (o->code) return;
    if (n > o->limit - o->n) { o->code = YJ_TOOLARGE; return; }
    if (o->n == 0 && n > 0) o->lead = s[0] == '\n';
    o->n += n;
    for (size_t i = 0; i < n; i++)
        o->chars += ((unsigned char)s[i] & 0xC0) != 0x80;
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

/*
 * 127.640: a JSON string as a YAML scalar.  json_to_yaml_r copied the bytes
 * between the quotes: escapes stayed as escape text ("\u00e9" gave \u00e9 in
 * a plain scalar, where YAML has no escapes), a key's \" ended the key scan and
 * lost the rest of the document, and the strings "true", "42", "" and "#x"
 * were written plain, where YAML reads a bool, a number, null and a comment.
 *
 * The string is walked as code points, twice, with no allocation: js_plain
 * decides whether the text can stand as a plain scalar, and ys_string writes
 * it, plain or double-quoted.  Every escape written (\" \\ \b \f \n \r \t
 * \uXXXX) means the same in YAML and in JSON.
 */

/* What the walk reads: the body of a JSON string, up to its closing quote and
 * with its escapes decoded, or (127.703, yaml.enc) a str as it is. */
typedef enum { SRC_JSON, SRC_STR } StrSrc;

static int js_end(const char *p, StrSrc src) {
    return *p == '\0' || (src == SRC_JSON && *p == '"');
}

/* The next code point at *pp (not at the end), a JSON string's escapes decoded
 * and a surrogate pair joined; *pp moves past it.  A byte that is not part of
 * well-formed UTF-8 is returned as 0x110000 + byte: it is passed through. */
#define JS_RAW 0x110000u

static uint32_t js_next(const char **pp, StrSrc src) {
    const unsigned char *p = (const unsigned char *)*pp;
    if (*p == '\\' && src == SRC_JSON) {
        const char c = (char)p[1];
        *pp += c ? 2 : 1;
        switch (c) {
        case 'b': return '\b';
        case 'f': return '\f';
        case 'n': return '\n';
        case 'r': return '\r';
        case 't': return '\t';
        case 'u': break;
        case 0:   return '\\';
        default:  return (unsigned char)c;       /* \" \\ \/ */
        }
        long cp = strbuf_hex4_(*pp);
        if (cp < 0) return 'u';                 /* refused by yaml_json_check */
        *pp += 4;
        if (cp >= 0xD800 && cp <= 0xDBFF && (*pp)[0] == '\\' && (*pp)[1] == 'u') {
            const long lo = strbuf_hex4_(*pp + 2);
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                *pp += 6;
            }
        }
        return (uint32_t)cp;
    }
    if (*p < 0x80) { (*pp)++; return *p; }
    int n = *p >= 0xF0 && *p <= 0xF4 ? 3 : *p >= 0xE0 && *p < 0xF0 ? 2
          : *p >= 0xC2 && *p < 0xE0 ? 1 : 0;
    uint32_t cp = n == 3 ? *p & 0x07u : n == 2 ? *p & 0x0Fu : *p & 0x1Fu;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) { n = 0; break; }
        cp = cp << 6 | (p[i] & 0x3Fu);
    }
    if (n == 0 || (n == 2 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)))
        || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF))) {
        (*pp)++;
        return JS_RAW + *p;
    }
    *pp += n + 1;
    return cp;
}

/* 1 when YAML does not allow the code point as it is (5.1), or one of its
 * versions reads it as a line break (NEL, LS, PS) or a byte order mark. */
static int js_must_escape(uint32_t cp) {
    return cp < 0x20 || (cp >= 0x7F && cp <= 0x9F) || (cp >= 0xD800 && cp <= 0xDFFF)
        || cp == 0x2028 || cp == 0x2029 || cp == 0xFEFF
        || cp == 0xFFFE || cp == 0xFFFF;
}

/* 1 when the string at p, written as a plain scalar, reads back as
 * the same string in YAML 1.1 and 1.2 and in this file's own readers.  The
 * test errs towards 0: a string quoted needlessly is still that string.
 * Refused: the empty string; a character that must be escaped; a first
 * character that is an indicator, a digit or a sign (numbers, dates and
 * times, .inf, ~, <<, =); ": ", " #", a leading or trailing space, a trailing
 * ':'; and the words YAML 1.1 or 1.2 reads as null or a bool.  A key holding
 * any ':' is refused too, since find_yaml_key ends a plain key at its first
 * ':'. */
static int js_plain(const char *p, StrSrc src, int key) {
    static const char *const words[] = {
        "true", "false", "null", "yes", "no", "on", "off", "y", "n"
    };
    char w[6];                       /* the text, lower-cased, while short */
    size_t n = 0;
    uint32_t prev = 0;
    while (!js_end(p, src)) {
        const uint32_t cp = js_next(&p, src);
        if (js_must_escape(cp)) return 0;
        if (n == 0 && cp < 0x80 && strchr("-?:,[]{}#&*!|>'\"%@`=~<+. 0123456789", (int)cp))
            return 0;
        if (cp == ':' && key) return 0;
        if ((prev == ':' && cp == ' ') || (prev == ' ' && cp == '#')) return 0;
        if (n < sizeof w) w[n] = cp < 0x80 ? (char)tolower((int)cp) : '?';
        n++;
        prev = cp;
    }
    if (n == 0 || prev == ' ' || prev == ':') return 0;
    if (n < sizeof w) {
        w[n] = '\0';
        for (size_t i = 0; i < sizeof words / sizeof *words; i++)
            if (strcmp(w, words[i]) == 0) return 0;
    }
    return 1;
}

/* Write the string at p, plain or double-quoted; returns its end. */
static const char *ys_scalar(YSink *o, const char *p, StrSrc src, int plain) {
    if (!plain) ys_put(o, "\"", 1);
    while (!js_end(p, src)) {
        const char *at = p;
        const uint32_t cp = js_next(&p, src);
        char u[8];
        const char *esc = plain ? NULL
            : cp == '"' ? "\\\"" : cp == '\\' ? "\\\\" : cp == '\n' ? "\\n"
            : cp == '\r' ? "\\r" : cp == '\t' ? "\\t" : cp == '\b' ? "\\b"
            : cp == '\f' ? "\\f" : NULL;
        if (!esc && js_must_escape(cp)) {
            snprintf(u, sizeof u, "\\u%04x", (unsigned)(cp & 0xFFFFu));
            esc = u;
        }
        if (esc) { ys_put(o, esc, tk_strlen(esc)); continue; }
        if (*at != '\\') { ys_put(o, at, (size_t)(p - at)); continue; }
        /* a JSON escape whose character stands for itself in YAML, or a
         * backslash in plain text */
        char enc[8];
        TkStrBuf b = { enc, 0, sizeof enc, 0 };
        strbuf_append_utf8(&b, cp);
        ys_put(o, enc, b.len);
    }
    if (!plain) ys_put(o, "\"", 1);
    return p;
}

/* Write the JSON string whose opening quote is at *pp; *pp moves past it. */
static void ys_string(YSink *o, const char **pp, int key) {
    const char *p = *pp + 1;
    p = ys_scalar(o, p, SRC_JSON, js_plain(p, SRC_JSON, key));
    *pp = *p == '"' ? p + 1 : p;
}

/*
 * 127.706: write the key whose opening quote is at *pp, with its ':'.  YAML
 * allows `key: value` only when the key as written, quotes and escapes
 * included, is at most 1,024 characters; until then a longer one was written
 * that way all the same, and a YAML parser refused the document.  It is now an
 * explicit key, `? key`, with `: value` on the next line.
 */
#define YAML_MAX_IMPLICIT_KEY 1024u

static void ys_key(YSink *o, const char **pp, int indent) {
    const char *k = *pp;
    YSink probe = { NULL, 0, 0, SIZE_MAX, YJ_OK, 0, NULL, NULL };
    ys_string(&probe, &k, 1);
    const int explicit_key = probe.chars > YAML_MAX_IMPLICIT_KEY;
    if (explicit_key) ys_put(o, "? ", 2);
    const size_t off = o->n;
    k = *pp;
    ys_string(o, pp, 1);
    if (o->keys && !o->code && !keys_add(o->keys, off, o->n - off, k))
        o->code = YJ_NOMEM;
    if (explicit_key) ys_line(o, indent);
    ys_put(o, ": ", 2);
}

/*
 * yaml_enc — a string as a YAML scalar that reads back as the same string.
 *
 * 127.703: it put quotes round a value and escaped nothing inside them, so a
 * quoted C:\new\table came back from yaml_str with a line break and a tab once
 * yaml_str decoded escapes (127.640); and true, 42 and "- x" were left plain.
 * It now writes with yaml_from_json's writer.  The caller pastes the text
 * where it likes, so it must be good as a key and inside [...] or {...} too:
 * a value holding any of the characters below is quoted, as it always was,
 * where yaml_from_json writes http://x plain.
 */
const char *yaml_enc(const char *v) {
    if (!v) return "null";
    const int plain = !strpbrk(v, ":#[]{},&*!|>'\"%@\n")
                      && js_plain(v, SRC_STR, 1);
    TkStrBuf ob = TK_STRBUF_INIT;
    YSink o = { &ob, 0, 0, SIZE_MAX, YJ_OK, 0, NULL, NULL };
    ys_scalar(&o, v, SRC_STR, plain);
    return seal_buf(&ob, 0, "\"\"");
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
        const size_t first = o->keys ? o->keys->n : 0;
        while (*p && *p != '}') {
            /* Key */
            p = json_skip_ws(p);
            if (*p != '"') break;
            ys_line(o, indent);
            ys_key(o, &p, indent);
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
        if (!o->code && o->keys) {
            o->at = keys_repeated(o->keys, first, o->b);
            if (o->at) o->code = YJ_REPEATED;
        }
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
        ys_string(o, &p, 0);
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
 *   - an object has two members of one name (127.704): YAML_ERR_PARSE, *err_at
 *     the second, because a YAML mapping cannot hold both;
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
    YSink m = { NULL, 0, 0, bound + 1, YJ_OK, 0, NULL, NULL };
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
    YKeys keys = { NULL, 0, 0 };
    YSink w = { &ob, 0, 0, m.limit, YJ_OK, 0, &keys, NULL };
    p = json;
    json_to_yaml_r(&p, &w, 0);
    free(keys.v);
    if (w.code) {
        strbuf_free(&ob);
        if (w.code != YJ_REPEATED) return res;   /* YJ_NOMEM */
        if (err_at) *err_at = (size_t)(w.at - json);
        return yaml_json_err(YAML_ERR_PARSE, YAML_JSON_REPEATED);
    }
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

/* ------------------------------------------------------------------ */
/* YAML -> JSON (127.704)                                               */
/*                                                                      */
/* Until 127.704 yaml_to_json read lines, not YAML: indentation was     */
/* skipped, so `a:\n  b: 1` became {"a":"","b":1}; {} and [] became     */
/* strings, and a comment became part of the value.  It had no error to */
/* return, so every document it did not understand was a silent wrong   */
/* answer.  It now parses the subset below as YAML 1.2.2 defines it,    */
/* and refuses anything else with YAML_ERR_PARSE and the byte offset.   */
/*                                                                      */
/* Read: block mappings and sequences to any shape, `- a: 1` and        */
/* `- - 1` included; `? key` / `: value`; flow collections, plain and   */
/* quoted scalars that end on the line they start on; comments; one     */
/* leading `---` line, a trailing `...`, a byte order mark.  Plain      */
/* scalars follow the 1.2 core schema (tj_plain).                       */
/* Refused: anchors, aliases, tags, merge keys, directives, block       */
/* scalars (| >), scalars and flow collections over several lines, a    */
/* second document, keys that are collections, tabs as indentation, and */
/* .inf and .nan, which JSON has no form for, and a mapping with two    */
/* keys of the same name.                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    TkStrBuf   *ob;
    const char *line;    /* the current line, */
    const char *txt;     /* its first character that is no space */
    const char *eol;     /* and its end */
    ptrdiff_t   ind;     /* txt - line; -1 past the last line */
    int         started; /* a `---` or some content has been read */
    const char *at;      /* the byte that was refused */
    const char *why;     /* NULL: nothing refused so far */
    int         deep;    /* 1: refused by the depth limit */
    YKeys       keys;    /* of the mappings being read */
} TjRead;

#define TJ_BAD(w) "yaml.tojson: cannot read this YAML: " w

static const char YAML_TOJSON_TOODEEP[] =
    "yaml.tojson: the YAML nests more than 256 levels deep";
static const char YAML_TOJSON_NOMEM[] = "yaml.tojson: out of memory";

static int tj_fail(TjRead *t, const char *at, const char *why) {
    if (!t->why) { t->at = at; t->why = why; }
    return 0;
}

static int tj_enter(TjRead *t, const char *at, int depth) {
    if (depth <= YAML_JSON_MAX_DEPTH) return 1;
    t->deep = 1;
    return tj_fail(t, at, YAML_TOJSON_TOODEEP);
}

/* 1 when p starts the block indicator c (`- `, `? `, `: `). */
static int tj_ind(const char *p, char c) {
    return *p == c && ws_or_end(p[1]);
}

/* Move to the first line at or after p (a line start) that has content. */
static int tj_next(TjRead *t, const char *p) {
    for (;; p = skip_newline(t->eol)) {
        t->line = t->txt = t->eol = p;
        t->ind = -1;
        if (!*p) return 1;
        while (*t->txt == ' ') t->txt++;
        const char *c = skip_inline_ws(t->txt);
        t->eol = find_eol(c);
        if (c == t->eol || *c == '#') continue;
        if (c != t->txt)
            return tj_fail(t, t->txt, TJ_BAD("a tab in the indentation"));
        const int dashes = strncmp(p, "---", 3) == 0 && ws_or_end(p[3]);
        const int dots = strncmp(p, "...", 3) == 0 && ws_or_end(p[3]);
        if (!dashes && !dots) {
            t->started = 1;
            t->ind = t->txt - p;
            return 1;
        }
        if (!rest_blank(p + 3, t->eol))
            return tj_fail(t, p, TJ_BAD("text on the line of a document marker"));
        if (dashes) {
            if (t->started)
                return tj_fail(t, p, TJ_BAD("more than one document"));
            t->started = 1;
            continue;
        }
        /* `...`: only blank lines and comments may follow */
        while (*(p = skip_newline(t->eol))) {
            c = skip_inline_ws(p);
            t->eol = find_eol(c);
            if (c != t->eol && *c != '#')
                return tj_fail(t, c, TJ_BAD("text after the end of the document"));
        }
        return 1;
    }
}

/* Append the code point cp to a JSON string.  U+0000 and a lone surrogate,
 * which a str cannot hold, are escapes in JSON too, so neither is lost. */
static void tj_putcp(TkStrBuf *ob, uint32_t cp) {
    if (cp == 0 || (cp >= 0xD800 && cp <= 0xDFFF)) {
        strbuf_appendf(ob, "\\u%04x", (unsigned)cp);
    } else if (cp < 0x80) {
        const char one[2] = { (char)cp, '\0' };
        strbuf_append_json(ob, one);
    } else {
        strbuf_append_utf8(ob, cp);
    }
}

/* Append s..e, the text of a scalar whose quote is q (0: plain), as a JSON
 * string. */
static int tj_string(TjRead *t, const char *s, const char *e, char q) {
    strbuf_putc(t->ob, '"');
    while (s < e) {
        if (q == '"' && *s == '\\') {
            const int64_t cp = yaml_escape(&s, e);
            if (cp < 0) return tj_fail(t, s, TJ_BAD("invalid escape"));
            tj_putcp(t->ob, (uint32_t)cp);
            continue;
        }
        if (q == '\'' && *s == '\'') s++;                    /* '' is ' */
        if ((unsigned char)*s < 0x80) tj_putcp(t->ob, (uint32_t)*s);
        else strbuf_putc(t->ob, *s);
        s++;
    }
    strbuf_putc(t->ob, '"');
    return 1;
}

static int tj_word(const char *s, size_t n, const char *lower) {
    /* lower, Lower or LOWER: the three spellings the core schema takes */
    if (tk_strlen(lower) != n) return 0;
    int up = 0, low = 0;
    for (size_t i = 0; i < n; i++) {
        if (tolower((unsigned char)s[i]) != lower[i]) return 0;
        if (i == 0) continue;
        if (s[i] == lower[i]) low = 1; else up = 1;
    }
    return up ? !low && s[0] != lower[0] : 1;
}

/* Append the plain scalar s..e by the YAML 1.2.2 core schema (10.3.2): null,
 * ~, true, false, integers (0o and 0x included), floats; else a string. */
static int tj_plain(TjRead *t, const char *s, const char *e) {
    const size_t n = (size_t)(e - s);
    if ((n == 1 && *s == '~') || tj_word(s, n, "null")) {
        strbuf_append(t->ob, "null"); return 1;
    }
    if (tj_word(s, n, "true"))  { strbuf_append(t->ob, "true");  return 1; }
    if (tj_word(s, n, "false")) { strbuf_append(t->ob, "false"); return 1; }

    if (n > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'o')) {
        const unsigned shift = s[1] == 'x' ? 4 : 3;
        uint64_t v = 0;
        int big = 0;
        const char *p = s + 2;
        for (; p < e; p++) {
            const int64_t d = hex_n(p, e, 1);
            if (d < 0 || d >= (1 << shift)) break;
            if (v >> (64 - shift)) big = 1;
            v = v << shift | (uint64_t)d;
        }
        if (p == e) {
            if (big) return tj_fail(t, s, TJ_BAD("an integer of more than 64 bits"));
            strbuf_appendf(t->ob, "%llu", (unsigned long long)v);
            return 1;
        }
    }

    const char *p = s;
    const int neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if (e - p == 4 && *p == '.'
        && (tj_word(p + 1, 3, "inf")
            || (p == s && (tj_word(p + 1, 3, "nan") || strncmp(p, ".NaN", 4) == 0)
                && strncmp(p, ".Nan", 4) != 0)))
        return tj_fail(t, s, TJ_BAD("JSON has no infinity or NaN"));

    /* JSON's spelling: no '+', no leading zeros, digits on both sides of '.' */
    const char *i0 = p;
    yc_digits(&p);
    const char *i1 = p, *f0 = NULL, *f1 = NULL;
    if (*p == '.') { f0 = ++p; yc_digits(&p); f1 = p; }
    int number = i1 > i0 || f1 > f0;
    const char *x = p;
    if (number && (*p == 'e' || *p == 'E')) {
        p++;
        if (*p == '+' || *p == '-') p++;
        number = yc_digits(&p);
    }
    if (!number || p != e) return tj_string(t, s, e, 0);
    if (neg) strbuf_putc(t->ob, '-');
    while (i0 + 1 < i1 && *i0 == '0') i0++;
    if (i0 == i1) strbuf_putc(t->ob, '0');
    strbuf_appendn(t->ob, i0, (size_t)(i1 - i0));
    if (f0) {
        strbuf_putc(t->ob, '.');
        if (f0 == f1) strbuf_putc(t->ob, '0');
        strbuf_appendn(t->ob, f0, (size_t)(f1 - f0));
    }
    strbuf_appendn(t->ob, x, (size_t)(e - x));
    return 1;
}

/* 1 when a plain scalar may start at p; else the reason is recorded. */
static int tj_plain_start(TjRead *t, const char *p, int flow) {
    switch (*p) {
    case '&': return tj_fail(t, p, TJ_BAD("anchors are not supported"));
    case '*': return tj_fail(t, p, TJ_BAD("aliases are not supported"));
    case '!': return tj_fail(t, p, TJ_BAD("tags are not supported"));
    case '|': case '>':
        return tj_fail(t, p, TJ_BAD("block scalars are not supported"));
    case '%': return tj_fail(t, p, TJ_BAD("directives are not supported"));
    case '@': case '`': case ',': case '[': case ']': case '{': case '}': case '#':
        return tj_fail(t, p, TJ_BAD("a value cannot start with this character"));
    case '-': case '?': case ':':
        if (ws_or_end(p[1]) || (flow && strchr(",[]{}", p[1])))
            return tj_fail(t, p, TJ_BAD("a value cannot start with this character"));
        break;
    default:
        if (ws_or_end(*p)) return tj_fail(t, p, TJ_BAD("expected a value"));
    }
    return 1;
}

/* Where the plain scalar at p stops: at `: `, a comment, the line's end and,
 * in a flow collection, one of , [ ] { }.  Trailing blanks are not trimmed. */
static const char *tj_plain_stop(const TjRead *t, const char *p, int flow) {
    for (const char *q = p; q < t->eol; q++) {
        if (*q == ':' && (ws_or_end(q[1]) || (flow && strchr(",[]{}", q[1]))))
            return q;
        if (*q == '#' && q > p && ws_or_end(q[-1])) return q;
        if (flow && strchr(",[]{}", *q)) return q;
    }
    return t->eol;
}

static const char *tj_trim(const char *s, const char *e) {
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    return e;
}

/* Append the scalar key at *pp as a JSON string; *pp moves past it (and past
 * the blanks after a plain one).  A JSON key is a string, so a plain key is its
 * text as written: `1: x` is {"1":"x"}. */
static int tj_key(TjRead *t, const char **pp, int flow) {
    const char *p = *pp;
    if (*p == '"' || *p == '\'') {
        const char *qe = quoted_end(p, t->eol);
        if (!qe) return tj_fail(t, p, TJ_BAD("a quoted scalar that does not end on its line"));
        *pp = qe;
        return tj_string(t, p + 1, qe - 1, *p);
    }
    if (!tj_plain_start(t, p, flow)) return 0;
    *pp = tj_plain_stop(t, p, flow);
    const char *e = tj_trim(p, *pp);
    if (e - p == 2 && p[0] == '<' && p[1] == '<')
        return tj_fail(t, p, TJ_BAD("merge keys are not supported"));
    return tj_string(t, p, e, 0);
}

/* The same for the key of a mapping, which is kept for tj_map_end. */
static int tj_map_key(TjRead *t, const char **pp, int flow) {
    const char *at = *pp;
    const size_t off = t->ob->len;
    if (!tj_key(t, pp, flow)) return 0;
    return keys_add(&t->keys, off, t->ob->len - off, at)
        || tj_fail(t, at, YAML_TOJSON_NOMEM);
}

/* The end of the mapping whose keys start at `first` in t->keys. */
static int tj_map_end(TjRead *t, size_t first) {
    const char *at = keys_repeated(&t->keys, first, t->ob);
    return at ? tj_fail(t, at, TJ_BAD("a mapping with two keys of the same name")) : 1;
}

/* 1 when only a comment is left on the line after the scalar or collection
 * that ends at p.  A plain scalar stops at its comment's '#', past the blank
 * that makes it one. */
static int tj_done(const TjRead *t, const char *p) {
    return *p == '#' ? ws_or_end(p[-1]) : rest_blank(p, t->eol);
}

static int tj_flow(TjRead *t, const char **pp, int depth);

/* The scalar or flow collection at *pp; *pp moves past it. */
static int tj_atom(TjRead *t, const char **pp, int flow, int depth) {
    const char *p = *pp;
    if (*p == '[' || *p == '{') return tj_flow(t, pp, depth + 1);
    if (*p == '"' || *p == '\'') return tj_key(t, pp, flow);
    if (!tj_plain_start(t, p, flow)) return 0;
    *pp = tj_plain_stop(t, p, flow);
    return tj_plain(t, p, tj_trim(p, *pp));
}

static int tj_flow(TjRead *t, const char **pp, int depth) {
    const char *p = *pp;
    const char open = *p, close = open == '[' ? ']' : '}';
    if (!tj_enter(t, p, depth)) return 0;
    const size_t keys = t->keys.n;
    strbuf_putc(t->ob, open);
    p = skip_inline_ws(p + 1);
    for (int first = 1; *p != close; first = 0) {
        if (p >= t->eol)
            return tj_fail(t, *pp, TJ_BAD("a flow collection that does not end on its line"));
        if (!first) strbuf_putc(t->ob, ',');
        int empty = 0;
        if (open == '{') {
            if (!tj_map_key(t, &p, 1)) return 0;
            p = skip_inline_ws(p);
            if (*p != ':')
                return tj_fail(t, p, TJ_BAD("expected ': ' after a key in {...}"));
            strbuf_putc(t->ob, ':');
            p = skip_inline_ws(p + 1);
            empty = *p == ',' || *p == '}';
        }
        if (empty) strbuf_append(t->ob, "null");
        else if (!tj_atom(t, &p, 1, depth)) return 0;
        p = skip_inline_ws(p);
        if (*p == ',') p = skip_inline_ws(p + 1);
        else if (*p != close)
            return tj_fail(t, p, open == '['
                ? TJ_BAD("expected ',' or ']' on the line of a flow sequence")
                : TJ_BAD("expected ',' or '}' on the line of a flow mapping"));
    }
    strbuf_putc(t->ob, close);
    *pp = p + 1;
    return tj_map_end(t, keys);
}

/* The ':' of the `key: ` that starts at p on the current line, or NULL. */
static const char *tj_colon(const TjRead *t, const char *p) {
    const char *c;
    if (*p == '"' || *p == '\'') {
        c = quoted_end(p, t->eol);
        if (!c) return NULL;
        c = skip_inline_ws(c);
    } else if (*p == '[' || *p == '{') {
        return NULL;
    } else {
        c = tj_plain_stop(t, p, 0);
    }
    return tj_ind(c, ':') ? c : NULL;
}

static int tj_node(TjRead *t, const char *p, int depth);
static int tj_seq(TjRead *t, const char *p, int depth);

/* The value after an indicator: `after` is the byte past the '-' or ':' of
 * the collection at column col.  It is on this line, or it is the block on the
 * following lines that is indented further, or it is null.  A mapping's value
 * may also be a sequence at the mapping's own column. */
static int tj_value(TjRead *t, const char *after, ptrdiff_t col, int in_map, int depth) {
    if (rest_blank(after, t->eol)) {
        if (!tj_next(t, skip_newline(t->eol))) return 0;
        if (t->ind > col) return tj_node(t, t->txt, depth);
        if (in_map && t->ind == col && tj_ind(t->txt, '-'))
            return tj_seq(t, t->txt, depth + 1);
        strbuf_append(t->ob, "null");
        return 1;
    }
    const char *v = skip_inline_ws(after);
    if (tj_ind(v, '-') || tj_ind(v, '?') || tj_colon(t, v)) {
        if (in_map)
            return tj_fail(t, v, TJ_BAD("a block collection on the line of its key"));
        for (const char *g = after; g < v; g++)
            if (*g == '\t') return tj_fail(t, g, TJ_BAD("a tab in the indentation"));
    }
    return tj_node(t, v, depth);
}

/* The block sequence whose first '-' is at p. */
static int tj_seq(TjRead *t, const char *p, int depth) {
    const ptrdiff_t col = p - t->line;
    if (!tj_enter(t, p, depth)) return 0;
    strbuf_putc(t->ob, '[');
    for (;;) {
        if (!tj_value(t, p + 1, col, 0, depth)) return 0;
        /* At this column, a line that is no item belongs to the mapping this
         * sequence is a value of, or to nothing: the caller decides. */
        if (t->ind != col || !tj_ind(t->txt, '-')) break;
        strbuf_putc(t->ob, ',');
        p = t->txt;
    }
    if (t->ind > col) return tj_fail(t, t->txt, TJ_BAD("unexpected indentation"));
    strbuf_putc(t->ob, ']');
    return 1;
}

/* The block mapping whose first key is at p. */
static int tj_map(TjRead *t, const char *p, int depth) {
    const ptrdiff_t col = p - t->line;
    if (!tj_enter(t, p, depth)) return 0;
    const size_t keys = t->keys.n;
    strbuf_putc(t->ob, '{');
    for (;;) {
        const char *colon;
        if (tj_ind(p, '?')) {                     /* 127.706: an explicit key */
            const char *k = skip_inline_ws(p + 1);
            if (tj_ind(k, '-') || tj_ind(k, '?') || tj_colon(t, k)
                || *k == '[' || *k == '{' || rest_blank(p + 1, t->eol))
                return tj_fail(t, k, TJ_BAD("a key must be a scalar on the line of its '?'"));
            if (!tj_map_key(t, &k, 0)) return 0;
            if (!tj_done(t, k))
                return tj_fail(t, k, TJ_BAD("text after a key"));
            if (!tj_next(t, skip_newline(t->eol))) return 0;
            colon = t->txt;
            if (t->ind != col || !tj_ind(colon, ':'))
                return tj_fail(t, colon, TJ_BAD("expected ': ' on the line after a '? ' key"));
        } else {
            colon = tj_ind(p, '-') ? NULL : tj_colon(t, p);
            if (!colon) return tj_fail(t, p, TJ_BAD("expected 'key: value'"));
            if (!tj_map_key(t, &p, 0)) return 0;
        }
        strbuf_putc(t->ob, ':');
        if (!tj_value(t, colon + 1, col, 1, depth)) return 0;
        if (t->ind != col) break;
        strbuf_putc(t->ob, ',');
        p = t->txt;
    }
    if (t->ind > col) return tj_fail(t, t->txt, TJ_BAD("unexpected indentation"));
    strbuf_putc(t->ob, '}');
    return tj_map_end(t, keys);
}

/* The node at p on the current line; afterwards the current line is the first
 * one that is not part of it. */
static int tj_node(TjRead *t, const char *p, int depth) {
    if (tj_ind(p, '-')) return tj_seq(t, p, depth + 1);
    if (tj_ind(p, '?') || tj_colon(t, p)) return tj_map(t, p, depth + 1);
    if (!tj_atom(t, &p, 0, depth)) return 0;
    if (!tj_done(t, p))
        return tj_fail(t, p, TJ_BAD("text after a value"));
    return tj_next(t, skip_newline(t->eol));
}

/*
 * yaml_to_json_at — convert YAML to JSON.
 *
 * .ok is a sealed string that is always JSON.  .is_err, with no document, when
 * the text is not in the subset described above (YAML_ERR_PARSE; *err_at, when
 * err_at is not NULL, is the byte offset of what was refused) or nests more
 * than 256 collections (YAML_ERR_TOOLARGE).  Text with no document in it is
 * refused, as yaml_dec refuses the empty string, and so is a mapping with two
 * keys that are one JSON name (`a` twice, or `1` and `"1"`).  The output is linear in the input (at
 * most 6 bytes for one), so it needs no bound of its own.
 */
StrYamlResult yaml_to_json_at(const char *yaml, size_t *err_at) {
    if (err_at) *err_at = 0;
    if (!yaml) return yaml_json_err(YAML_ERR_PARSE, TJ_BAD("null input"));

    TkStrBuf ob = TK_STRBUF_INIT;
    TjRead t = { &ob, NULL, NULL, NULL, -1, 0, NULL, NULL, 0, { NULL, 0, 0 } };
    const char *p = yaml;
    while (*p && !t.why) {
        const char *at = p;
        const uint32_t cp = js_next(&p, SRC_STR);
        if (cp >= JS_RAW) (void)tj_fail(&t, at, TJ_BAD("not UTF-8"));
        else if ((cp < 0x20 && cp != '\t' && cp != '\n' && cp != '\r')
                 || (cp >= 0x7F && cp <= 0x9F && cp != 0x85)
                 || cp == 0xFFFE || cp == 0xFFFF)
            (void)tj_fail(&t, at, TJ_BAD("a control character"));
    }
    p = strncmp(yaml, "\xEF\xBB\xBF", 3) == 0 ? yaml + 3 : yaml;
    if (!t.why && tj_next(&t, p)) {
        if (t.ind < 0) (void)tj_fail(&t, t.txt, TJ_BAD("no document"));
        else if (tj_node(&t, t.txt, 0) && t.ind >= 0)
            (void)tj_fail(&t, t.txt, TJ_BAD("text after the document's value"));
    }
    free(t.keys.v);
    if (t.why) {
        strbuf_free(&ob);
        if (err_at) *err_at = (size_t)(t.at - yaml);
        return yaml_json_err(t.deep ? YAML_ERR_TOOLARGE : YAML_ERR_PARSE, t.why);
    }
    StrYamlResult r; r.is_err = 0; r.err = make_err(YAML_ERR_PARSE, NULL);
    r.ok = seal_buf(&ob, 0, NULL);
    return r.ok ? r : yaml_json_err(YAML_ERR_PARSE, YAML_TOJSON_NOMEM);
}

/* yaml_to_json — yaml_to_json_at's document, or NULL when it is refused. */
const char *yaml_to_json(const char *yaml) {
    return yaml_to_json_at(yaml, NULL).ok;
}
