/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_YAML_H
#define TK_STDLIB_YAML_H

/*
 * yaml.h — C interface for the std.yaml standard library module.
 *
 * Minimal YAML parser/emitter for toke.  yaml_dec, the accessors and
 * yaml_to_json read nested block and one-line flow YAML.  No anchors, aliases,
 * tags, block scalars or multi-document streams.
 *
 * Type mappings:
 *   Yaml           = struct { const char *raw; }
 *   YamlErr        = struct { YamlErrKind kind; const char *msg; int64_t at; }
 *   Yaml!YamlErr   = YamlResult
 *
 * Story: 6.3.3
 */

#include <stddef.h>
#include <stdint.h>

typedef struct { const char *raw; } Yaml;
typedef struct { Yaml *data; uint64_t len; } YamlArray;

typedef enum {
    YAML_ERR_PARSE   = 0,
    YAML_ERR_TYPE    = 1,
    YAML_ERR_MISSING = 2,
    YAML_ERR_TOOLARGE = 3   /* 127.577: yaml_from_json_r's output bound / depth cap */
} YamlErrKind;

/* at: the byte the text was refused at, or -1 */
typedef struct { YamlErrKind kind; const char *msg; int64_t at; } YamlErr;

typedef struct { Yaml       ok; int is_err; YamlErr err; } YamlResult;
typedef struct { const char *ok; int is_err; YamlErr err; } StrYamlResult;
typedef struct { int64_t    ok; int is_err; YamlErr err; } I64YamlResult;
typedef struct { double     ok; int is_err; YamlErr err; } F64YamlResult;
typedef struct { int        ok; int is_err; YamlErr err; } BoolYamlResult;
typedef struct { YamlArray  ok; int is_err; YamlErr err; } YamlArrayResult;

/* Core API.  127.737: an accessor reads a key of the document's own mapping.
 * yaml_str and yaml_arr give a scalar as its text and a collection as YAML
 * that yaml_dec reads. */
const char      *yaml_enc(const char *v);
YamlResult       yaml_dec(const char *s);
StrYamlResult    yaml_str(Yaml y, const char *key);
I64YamlResult    yaml_i64(Yaml y, const char *key);
F64YamlResult    yaml_f64(Yaml y, const char *key);
BoolYamlResult   yaml_bool(Yaml y, const char *key);
YamlArrayResult  yaml_arr(Yaml y, const char *key);

/* Conversion */
/* 127.577: the YAML may be at most 1 MiB + 64 bytes per input byte, and never
 * more than 256 MiB, and the JSON may nest at most 256 arrays or objects;
 * past either yaml_from_json_r returns YAML_ERR_TOOLARGE and no document, and
 * yaml_from_json returns NULL.  127.600: an input that is not JSON (RFC 8259)
 * is YAML_ERR_PARSE, with no document, and so is an object with two members of
 * the same name (127.704); yaml_from_json_at also stores the byte
 * offset of the first byte that is not JSON (or of the 257th level, or of the
 * second of two equal names) in
 * *err_at when err_at is not NULL. */
StrYamlResult yaml_from_json_at(const char *json, size_t *err_at);
StrYamlResult yaml_from_json_r(const char *json);
const char *yaml_from_json(const char *json);
/* 127.704: YAML -> JSON for nested block and one-line flow YAML (the subset is
 * described in yaml.c).  Anything else, two keys of one mapping with the same
 * name included, is YAML_ERR_PARSE, never a guess, with
 * the byte offset of what was refused in *err_at when err_at is not NULL; more
 * than 256 nested collections is YAML_ERR_TOOLARGE.  yaml_to_json returns NULL
 * for either. */
StrYamlResult yaml_to_json_at(const char *yaml, size_t *err_at);
const char *yaml_to_json(const char *yaml);

#endif /* TK_STDLIB_YAML_H */
