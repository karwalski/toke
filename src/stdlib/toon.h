/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_TOON_H
#define TK_STDLIB_TOON_H

/*
 * toon.h — C interface for the std.toon standard library module.
 *
 * TOON (Token-Oriented Object Notation) parser/emitter for toke.
 * Optimised for uniform tabular data — 30-60% fewer tokens than JSON.
 *
 * TOON format:
 *   Schema declaration:  name[count]{field1,field2,...}:
 *   Value rows:          val1|val2|...
 *
 * Type mappings:
 *   Toon           = struct { const char *raw; }
 *   ToonErr        = struct { ToonErrKind kind; const char *msg; }
 *   Toon!ToonErr   = ToonResult
 *
 * Ownership (127.295): the strs toon_enc, toon_str (.ok), toon_from_json and
 * toon_to_json return are sealed strings (tk_strhdr.h) or the literals ""
 * and "[]": never free them (toon_to_json also returns NULL, 127.546).  A ToonArray's element raws (toon_arr) and its
 * data block stay malloc'd and belong to the caller.
 *
 * Story: 6.3.2
 */

#include <stdint.h>

typedef struct { const char *raw; } Toon;
typedef struct { Toon *data; uint64_t len; } ToonArray;

typedef enum {
    TOON_ERR_PARSE   = 0,
    TOON_ERR_TYPE    = 1,
    TOON_ERR_MISSING = 2,
    TOON_ERR_TOOLARGE = 3   /* 127.546: toon_to_json_r's output bound */
} ToonErrKind;

typedef struct { ToonErrKind kind; const char *msg; } ToonErr;

typedef struct { Toon       ok; int is_err; ToonErr err; } ToonResult;
typedef struct { const char *ok; int is_err; ToonErr err; } StrToonResult;
typedef struct { int64_t    ok; int is_err; ToonErr err; } I64ToonResult;
typedef struct { double     ok; int is_err; ToonErr err; } F64ToonResult;
typedef struct { int        ok; int is_err; ToonErr err; } BoolToonResult;
typedef struct { ToonArray  ok; int is_err; ToonErr err; } ToonArrayResult;

/* Core API */
const char     *toon_enc(const char *v);
ToonResult      toon_dec(const char *s);
StrToonResult   toon_str(Toon t, const char *key);
I64ToonResult   toon_i64(Toon t, const char *key);
F64ToonResult   toon_f64(Toon t, const char *key);
BoolToonResult  toon_bool(Toon t, const char *key);
ToonArrayResult toon_arr(Toon t, const char *key);

/* Conversion */
const char *toon_from_json(const char *json);
/* 127.546: the JSON may be at most 1 MiB + 64 bytes per input byte, and
 * never more than 256 MiB; past that toon_to_json_r returns TOON_ERR_TOOLARGE
 * and no document, and toon_to_json returns NULL. */
StrToonResult toon_to_json_r(const char *toon);
const char *toon_to_json(const char *toon);

#endif /* TK_STDLIB_TOON_H */
