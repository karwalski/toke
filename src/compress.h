/*
 * compress.h — `tkc --compress` / `--decompress`: a lossless form of JSON
 * records that gives the keys once (131.168, 127.710, 127.711).
 *
 * INPUT.  JSON records: one JSON array (RFC 8259, UTF-8) of one or more
 * objects, where
 *   - every object has at least one key, and no key twice (two spellings of
 *     one string, "a" and "\u0061", are the same key);
 *   - every object has the first one's keys, in the same order and spelled
 *     the same way;
 *   - every value is a string, a number, true, false or null.
 * Nothing else is accepted: not a lone object, an empty array, an empty
 * object, a nested array or object, a scalar, JSON lines, CSV or prose.  There
 * is no limit on the number or length of keys, values or records, only one on
 * the input as a whole: COMPRESS_JSON_MAX bytes.
 *
 * FORM.  Every line ends in one '\n', the last one included:
 *
 *     TK:JSON:<number of records>
 *     <key>,<key>,...
 *     <value>,<value>,...            one line per record
 *
 * Keys and values are the input's own JSON text, byte for byte, quotes and
 * escapes included.  A JSON string cannot hold a raw control character, so a
 * line break always ends a line, and a comma outside quotes always separates.
 *
 * ROUND TRIP.  decompress(compress(x)) is x without its insignificant
 * whitespace: number spelling, string escapes, value types and key order are
 * kept, and x itself comes back when it had no such whitespace.  Decompress
 * accepts exactly the texts compress can write.
 *
 * SIZE.  For m records of n keys, whose key texts take K bytes and whose
 * record count has d digits, the form is (m-1)K + mn + 2m - n - 8 - d bytes
 * shorter than compact JSON.  One record is therefore always 7 bytes longer;
 * two are longer only when they have a single key of at most one byte; three
 * or more are always shorter.  Tokens do not follow bytes: a form that is
 * shorter can take more of them, whatever the number of records.  Input that
 * grows is still written: what is accepted depends on its shape, not on its
 * size.
 */

#ifndef TK_COMPRESS_H
#define TK_COMPRESS_H

#include <limits.h>
#include <stddef.h>
#include <stdio.h>

/* Largest form decompress_records takes: a diagnostic's byte offset is an int. */
#define COMPRESS_FORM_MAX ((size_t)INT_MAX)
/* Largest JSON compress_records takes: a form is at most 7 bytes longer (SIZE),
 * so whatever is compressed can be restored.  Also the largest JSON
 * decompress_records restores: compressing never makes the JSON longer, so a
 * form that stands for more was not written by compress_records. */
#define COMPRESS_JSON_MAX (COMPRESS_FORM_MAX - 7)

typedef enum {
    COMPRESS_OK = 0,
    COMPRESS_REFUSED,   /* the input is not what the function accepts */
    COMPRESS_TOO_BIG,   /* it is over the function's limit above      */
    COMPRESS_NOMEM      /* out of memory                              */
} CompressStatus;

/* Why, and at which byte of the input, it was refused. */
typedef struct {
    size_t      at;
    const char *why;
} CompressRefusal;

/*
 * Write `in` to `out` in the other form.  The whole input is checked before
 * the first byte is written, so unless the result is COMPRESS_OK nothing was
 * written; on COMPRESS_REFUSED *refusal is set.  A failed write is for the
 * caller to find (ferror, fflush).
 *
 * Time is linear in input plus output, apart from a sort of one record's keys;
 * memory is one entry per key, whatever the number of records.
 */
CompressStatus compress_records(const char *in, size_t len, FILE *out,
                                CompressRefusal *refusal);
CompressStatus decompress_records(const char *in, size_t len, FILE *out,
                                  CompressRefusal *refusal);

#endif /* TK_COMPRESS_H */
