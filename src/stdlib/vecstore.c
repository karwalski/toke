/* SPDX-License-Identifier: MIT */
/*
 * vecstore.c — Implementation of the std.vecstore standard library module.
 *
 * Flat-index vector store with brute-force cosine similarity search.
 * Vectors are normalised to unit length on upsert; search reduces to a
 * dot product of normalised vectors.
 *
 * No external dependencies beyond libc and pthreads.
 * Does NOT include <math.h> to avoid shadowing by the local src/stdlib/math.h.
 * Square roots are computed via a Newton-Raphson inline helper (vs_sqrt).
 *
 * File format: {data_dir}/{name}.vecs — see vecstore.h documentation.
 *
 * Story: 72.5.3
 */

#include "tk_strhdr.h"   /* 127.295: tk_strlen */
#include "vecstore.h"

#include <stdlib.h>
#include <string.h>
#include "tk_c99_string.h" /* 127.439: C99 strchr & co. on glibc */
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <pthread.h>
#include <unistd.h>   /* 136.15: fsync */
#include <errno.h>    /* 127.595: EEXIST on the temp file */
#include <fcntl.h>    /* 127.595: open(O_CREAT|O_EXCL) */

/* -------------------------------------------------------------------------
 * Internal constants
 * ------------------------------------------------------------------------- */

#define VECS_MAGIC    0x544B5643u  /* "TKVC" little-endian */
#define VECS_VERSION  1u
#define INIT_CAPACITY 16
#define MAX_NAME_LEN  256
#define PATH_SEP      '/'

/* -------------------------------------------------------------------------
 * Inline sqrt via Newton-Raphson (avoids <math.h> dependency)
 * Accurate to machine epsilon for float/double.
 * Returns 0.0 for x <= 0.
 * ------------------------------------------------------------------------- */

static double vs_sqrt(double x)
{
    if (x <= 0.0) return 0.0;
    /* Initial estimate using bit-manipulation on double representation.
     * Relies on IEEE 754 layout: exponent bias 1023, mantissa 52 bits. */
    double r;
    {
        uint64_t bits;
        memcpy(&bits, &x, sizeof bits);
        bits = (uint64_t)((bits >> 1) + (UINT64_C(1023) << 51));
        memcpy(&r, &bits, sizeof r);
    }
    /* Four Newton-Raphson iterations: r = (r + x/r) / 2 */
    r = 0.5 * (r + x / r);
    r = 0.5 * (r + x / r);
    r = 0.5 * (r + x / r);
    r = 0.5 * (r + x / r);
    return r;
}

/* -------------------------------------------------------------------------
 * Internal data structures
 * ------------------------------------------------------------------------- */

/* One stored entry. */
typedef struct {
    char    *id;          /* heap-allocated, null-terminated */
    float   *embedding;   /* normalised unit vector, dim floats */
    int32_t  dim;
    char    *payload;     /* heap-allocated, null-terminated */
    int64_t  created_at;  /* Unix seconds */
} VecEntry;

/* One collection (dynamic array of VecEntry). */
struct TkVecCollection {
    char     *name;       /* heap-allocated */
    VecEntry *entries;    /* heap-allocated array */
    int32_t   count;
    int32_t   capacity;
    int32_t   dim;        /* locked in on first upsert; 0 = unset */
    int       dirty;      /* 1 if unsaved changes exist */
    char     *file_path;  /* heap-allocated full path */
    /* 127.595: every read and write of the fields above, and every save,
     * holds this lock.  A collection handle may be shared between `sc`
     * tasks (ADR-0017 confines task handles, not std handles), and until
     * 127.595 upsert / delete / search / count touched the entry array with
     * no lock at all -- a data race, and a realloc under a concurrent
     * search was a use-after-free.  Lock order: the store's mutex, then a
     * collection's lock; never the reverse. */
    pthread_mutex_t lock;
    int       retired;    /* 127.595: vecstore_retire ran; every call fails */
};

/* The store itself — holds a list of open collections. */
struct TkVecStore {
    char              *data_dir;      /* heap-allocated */
    TkVecCollection  **collections;   /* heap-allocated pointer array */
    int32_t            ncol;
    int32_t            col_cap;
    pthread_mutex_t    mutex;
    int                retired;   /* 127.595: vecstore_retire ran */
};

/* -------------------------------------------------------------------------
 * Internal helpers
 * ------------------------------------------------------------------------- */

/* Compute dot product of two float vectors of length dim. */
static double dot_product(const float *a, const float *b, int32_t dim)
{
    double sum = 0.0;
    for (int32_t i = 0; i < dim; i++) {
        sum += (double)a[i] * (double)b[i];
    }
    return sum;
}

/* Normalise src (length dim) into dst.
 * Returns 1 on success, 0 if the vector is the zero vector. */
static int normalise(float *dst, const float *src, int32_t dim)
{
    double sq = 0.0;
    for (int32_t i = 0; i < dim; i++) {
        sq += (double)src[i] * (double)src[i];
    }
    if (sq == 0.0) return 0;
    double inv_norm = 1.0 / vs_sqrt(sq);
    for (int32_t i = 0; i < dim; i++) {
        dst[i] = (float)((double)src[i] * inv_norm);
    }
    return 1;
}

/* Build the file path for a collection: {data_dir}/{name}.vecs */
static char *make_file_path(const char *data_dir, const char *name)
{
    size_t dlen = tk_strlen(data_dir);
    size_t nlen = tk_strlen(name);
    /* data_dir + "/" + name + ".vecs" + NUL */
    size_t total = dlen + 1 + nlen + 5 + 1;
    char *path = (char *)malloc(total);
    if (!path) return NULL;
    int need_sep = (dlen > 0 && data_dir[dlen - 1] != PATH_SEP) ? 1 : 0;
    if (need_sep) {
        snprintf(path, total, "%s/%s.vecs", data_dir, name);
    } else {
        snprintf(path, total, "%s%s.vecs", data_dir, name);
    }
    return path;
}

/* Free a single VecEntry's heap members (not the entry struct itself). */
static void entry_free_members(VecEntry *e)
{
    free(e->id);
    free(e->embedding);
    free(e->payload);
    e->id        = NULL;
    e->embedding = NULL;
    e->payload   = NULL;
}

/* Free a TkVecCollection and all its entries. */
static void collection_free(TkVecCollection *col)
{
    if (!col) return;
    for (int32_t i = 0; i < col->count; i++) {
        entry_free_members(&col->entries[i]);
    }
    free(col->entries);
    free(col->name);
    free(col->file_path);
    pthread_mutex_destroy(&col->lock);
    free(col);
}

/* -------------------------------------------------------------------------
 * File I/O: load and save
 * ------------------------------------------------------------------------- */

/*
 * File layout (native byte order):
 *
 *   Header (24 bytes):
 *     magic    u32   VECS_MAGIC
 *     version  u32   VECS_VERSION
 *     count    u32
 *     dim      u32
 *     _pad     u64   (zero)
 *
 *   Per-entry (variable):
 *     id_len   u32
 *     id       u8[id_len]    (no NUL)
 *     pay_len  u32
 *     payload  u8[pay_len]   (no NUL)
 *     ts       i64
 *     floats   f32[dim]
 */

static int collection_write(TkVecCollection *col, FILE *fp, const char *tmp);

/* 136.15: the save is atomic and synced.  It writes a temporary file beside
 * {path}, fsyncs it and renames it over {path}, so a process killed
 * part-way through a flush (or a close) leaves the previous complete file,
 * never a truncated one: fopen "wb" on the real path truncated it before the
 * first byte was written.  Every early return below goes through save_fail,
 * which removes the temporary.
 *
 * 127.595: the temporary's name is unique to this save.  It was the fixed
 * "{path}.tmp", so two saves of one collection file at once -- two flushes,
 * or two stores opened on one directory -- both fopen("wb")'d the same file
 * and the rename could install a mix of both.  Now each save creates its own
 * file with O_CREAT|O_EXCL ("{path}.tmp.{pid}.{n}", n a process-wide
 * counter; an existing name is skipped, so a file a crashed process left
 * behind is never written into), and rename(2) replaces {path} atomically:
 * the collection file is always one save's whole content.  Not mkstemp:
 * mkstemp creates the file 0600, the rename would give the collection file
 * that mode, and restoring the umask-governed mode fopen gave it needs
 * umask(2), which is process-wide and cannot be read without being set.
 * O_EXCL makes the same exclusive-create guarantee with the mode unchanged.
 * The caller holds col->lock, so a save of one collection through one store
 * also never overlaps an upsert or delete: it writes one consistent state. */
static int save_fail(FILE *fp, const char *tmp)
{
    if (fp) fclose(fp);
    remove(tmp);
    return 0;
}

static pthread_mutex_t tmp_seq_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long   tmp_seq;

/* A new, exclusively created temporary beside path, opened for writing; its
 * name in *out (malloc'd).  NULL on failure, with nothing created. */
static FILE *open_unique_tmp(const char *path, char **out)
{
    size_t plen = tk_strlen(path);
    size_t cap  = plen + 64;
    char *name = (char *)malloc(cap);
    if (!name) return NULL;
    for (int attempt = 0; attempt < 1000; attempt++) {
        pthread_mutex_lock(&tmp_seq_lock);
        unsigned long n = ++tmp_seq;
        pthread_mutex_unlock(&tmp_seq_lock);
        snprintf(name, cap, "%s.tmp.%ld.%lu", path, (long)getpid(), n);
        int fd = open(name, O_WRONLY | O_CREAT | O_EXCL, 0666);
        if (fd < 0) {
            if (errno == EEXIST) continue;
            break;
        }
        FILE *fp = fdopen(fd, "wb");
        if (!fp) { close(fd); remove(name); break; }
        *out = name;
        return fp;
    }
    free(name);
    return NULL;
}

/* Caller holds col->lock. */
static int collection_save(TkVecCollection *col)
{
    if (!col || !col->file_path) return 0;
    char *tmp = NULL;
    FILE *fp = open_unique_tmp(col->file_path, &tmp);
    if (!fp) return 0;
    int ok = collection_write(col, fp, tmp);
    if (ok && rename(tmp, col->file_path) != 0) ok = save_fail(NULL, tmp);
    free(tmp);
    return ok;
}

static int collection_write(TkVecCollection *col, FILE *fp, const char *tmp)
{
    uint32_t magic   = VECS_MAGIC;
    uint32_t version = VECS_VERSION;
    uint32_t count   = (uint32_t)col->count;
    uint32_t dim     = (uint32_t)(col->dim > 0 ? col->dim : 0);
    uint64_t pad     = 0;

    if (fwrite(&magic,   sizeof magic,   1, fp) != 1) return save_fail(fp, tmp);
    if (fwrite(&version, sizeof version, 1, fp) != 1) return save_fail(fp, tmp);
    if (fwrite(&count,   sizeof count,   1, fp) != 1) return save_fail(fp, tmp);
    if (fwrite(&dim,     sizeof dim,     1, fp) != 1) return save_fail(fp, tmp);
    if (fwrite(&pad,     sizeof pad,     1, fp) != 1) return save_fail(fp, tmp);

    for (int32_t i = 0; i < col->count; i++) {
        VecEntry *e = &col->entries[i];
        uint32_t id_len  = (uint32_t)tk_strlen(e->id);
        uint32_t pay_len = (uint32_t)tk_strlen(e->payload);

        if (fwrite(&id_len,     sizeof id_len,  1,        fp) != 1)         return save_fail(fp, tmp);
        if (fwrite(e->id,       1,              id_len,   fp) != id_len)    return save_fail(fp, tmp);
        if (fwrite(&pay_len,    sizeof pay_len, 1,        fp) != 1)         return save_fail(fp, tmp);
        if (fwrite(e->payload,  1,              pay_len,  fp) != pay_len)   return save_fail(fp, tmp);
        if (fwrite(&e->created_at, sizeof e->created_at, 1, fp) != 1)       return save_fail(fp, tmp);
        if (dim > 0) {
            if (fwrite(e->embedding, sizeof(float), (size_t)dim, fp) != (size_t)dim) return save_fail(fp, tmp);
        }
    }

    if (fflush(fp) != 0 || fsync(fileno(fp)) != 0) return save_fail(fp, tmp);
    if (fclose(fp) != 0) return save_fail(NULL, tmp);
    return 1;
}

static int collection_load(TkVecCollection *col)
{
    if (!col || !col->file_path) return 0;
    FILE *fp = fopen(col->file_path, "rb");
    if (!fp) return 1; /* no file yet is OK — empty collection */

    uint32_t magic   = 0;
    uint32_t version = 0;
    uint32_t count   = 0;
    uint32_t dim     = 0;
    uint64_t pad     = 0;

    if (fread(&magic,   sizeof magic,   1, fp) != 1) { fclose(fp); return 0; }
    if (fread(&version, sizeof version, 1, fp) != 1) { fclose(fp); return 0; }
    if (fread(&count,   sizeof count,   1, fp) != 1) { fclose(fp); return 0; }
    if (fread(&dim,     sizeof dim,     1, fp) != 1) { fclose(fp); return 0; }
    if (fread(&pad,     sizeof pad,     1, fp) != 1) { fclose(fp); return 0; }

    if (magic != VECS_MAGIC || version != VECS_VERSION) { fclose(fp); return 0; }

    if (count == 0) { fclose(fp); return 1; }

    /* 121.23 (INF-04): count, dim and every length below come from the
     * file.  They drove the allocations unchecked: a count above INT32_MAX
     * went negative as int32_t, was raised to INIT_CAPACITY, and the loop
     * then wrote up to `count` entries into a 16-entry array -- a heap
     * overflow on every target, not only 32-bit ones -- and any huge value
     * forced a huge calloc/malloc.  Each is now bounded by the bytes the
     * file actually has left: every record takes at least 16 bytes plus its
     * embedding, and a length cannot exceed what remains. */
    long hdr_end = ftell(fp);
    if (hdr_end < 0 || fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return 0; }
    long file_end = ftell(fp);
    if (file_end < hdr_end || fseek(fp, hdr_end, SEEK_SET) != 0) { fclose(fp); return 0; }
    uint64_t remain = (uint64_t)(file_end - hdr_end);
    if (dim > INT32_MAX || (uint64_t)dim * sizeof(float) > remain) { fclose(fp); return 0; }
    uint64_t min_rec = 4u + 4u + 8u + (uint64_t)dim * sizeof(float);
    if (count > INT32_MAX || (uint64_t)count > remain / min_rec) { fclose(fp); return 0; }

    col->dim = (int32_t)dim;

    /* Allocate entry array */
    int32_t new_cap = (int32_t)count;
    if (new_cap < INIT_CAPACITY) new_cap = INIT_CAPACITY;
    VecEntry *entries = (VecEntry *)calloc((size_t)new_cap, sizeof(VecEntry));
    if (!entries) { fclose(fp); return 0; }

    int32_t loaded = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t id_len  = 0;
        uint32_t pay_len = 0;

        if (fread(&id_len, sizeof id_len, 1, fp) != 1) goto load_err;
        if ((uint64_t)id_len > remain) goto load_err;           /* INF-04 */

        char *id = (char *)malloc((size_t)id_len + 1);
        if (!id) goto load_err;
        if (id_len > 0 && fread(id, 1, (size_t)id_len, fp) != (size_t)id_len) { free(id); goto load_err; }
        id[id_len] = '\0';

        if (fread(&pay_len, sizeof pay_len, 1, fp) != 1) { free(id); goto load_err; }
        if ((uint64_t)pay_len > remain) { free(id); goto load_err; }   /* INF-04 */

        char *payload = (char *)malloc((size_t)pay_len + 1);
        if (!payload) { free(id); goto load_err; }
        if (pay_len > 0 && fread(payload, 1, (size_t)pay_len, fp) != (size_t)pay_len) { free(id); free(payload); goto load_err; }
        payload[pay_len] = '\0';

        int64_t ts = 0;
        if (fread(&ts, sizeof ts, 1, fp) != 1) { free(id); free(payload); goto load_err; }

        float *emb = NULL;
        if (dim > 0) {
            emb = (float *)malloc(sizeof(float) * (size_t)dim);
            if (!emb) { free(id); free(payload); goto load_err; }
            if (fread(emb, sizeof(float), (size_t)dim, fp) != (size_t)dim) { free(id); free(payload); free(emb); goto load_err; }
        }

        entries[loaded].id         = id;
        entries[loaded].embedding  = emb;
        entries[loaded].dim        = (int32_t)dim;
        entries[loaded].payload    = payload;
        entries[loaded].created_at = ts;
        loaded++;
    }

    fclose(fp);
    col->entries  = entries;
    col->count    = loaded;
    col->capacity = new_cap;
    col->dirty    = 0;
    return 1;

load_err:
    for (int32_t j = 0; j < loaded; j++) {
        entry_free_members(&entries[j]);
    }
    free(entries);
    fclose(fp);
    return 0;
}

/* -------------------------------------------------------------------------
 * Store lifecycle
 * ------------------------------------------------------------------------- */

const char *vecstore_datadir(const TkVecStore *vs)
{
    return vs ? vs->data_dir : NULL;
}

TkVecStore *vecstore_open(const char *data_dir)
{
    if (!data_dir || data_dir[0] == '\0') return NULL;

    TkVecStore *vs = (TkVecStore *)calloc(1, sizeof(TkVecStore));
    if (!vs) return NULL;

    vs->data_dir = (char *)malloc(tk_strlen(data_dir) + 1);
    if (!vs->data_dir) { free(vs); return NULL; }
    strcpy(vs->data_dir, data_dir);

    vs->col_cap    = INIT_CAPACITY;
    vs->ncol       = 0;
    vs->collections = (TkVecCollection **)calloc((size_t)vs->col_cap,
                                                  sizeof(TkVecCollection *));
    if (!vs->collections) {
        free(vs->data_dir);
        free(vs);
        return NULL;
    }

    if (pthread_mutex_init(&vs->mutex, NULL) != 0) {
        free(vs->collections);
        free(vs->data_dir);
        free(vs);
        return NULL;
    }

    return vs;
}

/* 136.15 (owner decision 2026-09-22): the explicit durability point.  Writes
 * every dirty collection with collection_save (atomic + fsync) and clears its
 * dirty flag.  Returns 1 when every dirty collection reached disk (including
 * when none was dirty), 0 if any save failed; a failed collection stays dirty,
 * so a later flush or close retries it.  Nothing is written implicitly -- no
 * threshold, no timer -- so a caller can see exactly when its data is safe. */
int vecstore_flush(TkVecStore *vs)
{
    if (!vs) return 0;
    int ok = 1;
    pthread_mutex_lock(&vs->mutex);
    if (vs->retired) ok = 0;   /* 127.595: a flush that raced a close */
    for (int32_t i = 0; i < vs->ncol; i++) {
        TkVecCollection *col = vs->collections[i];
        if (!col) continue;
        pthread_mutex_lock(&col->lock);   /* 127.595 */
        if (col->dirty) {
            if (collection_save(col)) col->dirty = 0;
            else ok = 0;
        }
        pthread_mutex_unlock(&col->lock);
    }
    pthread_mutex_unlock(&vs->mutex);
    return ok;
}

int vecstore_dirty(TkVecStore *vs)
{
    if (!vs) return 0;
    int d = 0;
    pthread_mutex_lock(&vs->mutex);
    for (int32_t i = 0; i < vs->ncol && !d; i++) {
        TkVecCollection *col = vs->collections[i];
        if (!col) continue;
        pthread_mutex_lock(&col->lock);   /* 127.595 */
        d = col->dirty;
        pthread_mutex_unlock(&col->lock);
    }
    pthread_mutex_unlock(&vs->mutex);
    return d;
}

void vecstore_close(TkVecStore *vs)
{
    if (!vs) return;

    pthread_mutex_lock(&vs->mutex);

    for (int32_t i = 0; i < vs->ncol; i++) {
        TkVecCollection *col = vs->collections[i];
        if (col) {
            pthread_mutex_lock(&col->lock);   /* 127.595 */
            if (col->dirty) collection_save(col);
            pthread_mutex_unlock(&col->lock);
        }
        collection_free(col);
        vs->collections[i] = NULL;
    }

    free(vs->collections);
    free(vs->data_dir);

    pthread_mutex_unlock(&vs->mutex);
    pthread_mutex_destroy(&vs->mutex);

    free(vs);
}

/* 138.64: vecstore_close for the toke glue.  Saves and releases exactly what
 * vecstore_close does, except the store and collection structs themselves
 * and the strings toke reads from them (.path = data_dir, .name = name):
 * those shells stay allocated for the life of the process, so their
 * addresses are never handed out again and a handle the glue has forgotten
 * can never come to name a store or collection opened later. */
void vecstore_retire(TkVecStore *vs)
{
    if (!vs) return;

    pthread_mutex_lock(&vs->mutex);

    for (int32_t i = 0; i < vs->ncol; i++) {
        TkVecCollection *col = vs->collections[i];
        if (!col) continue;
        pthread_mutex_lock(&col->lock);   /* 127.595 */
        if (col->dirty) collection_save(col);
        for (int32_t j = 0; j < col->count; j++)
            entry_free_members(&col->entries[j]);
        free(col->entries);
        free(col->file_path);
        col->entries = NULL;
        col->file_path = NULL;
        col->count = col->capacity = 0;
        col->dirty = 0;
        col->retired = 1;
        pthread_mutex_unlock(&col->lock);
        vs->collections[i] = NULL;
    }

    free(vs->collections);
    vs->collections = NULL;
    vs->ncol = vs->col_cap = 0;
    vs->retired = 1;

    /* 127.595: the mutexes are NOT destroyed.  The shells live for the life
     * of the process, and a call that passed the handle registry just before
     * the close may still lock them: it then finds `retired` and fails,
     * instead of locking a destroyed mutex (undefined behaviour). */
    pthread_mutex_unlock(&vs->mutex);
}

/* -------------------------------------------------------------------------
 * Collection operations
 * ------------------------------------------------------------------------- */

TkVecCollection *vecstore_collection(TkVecStore *vs, const char *name)
{
    if (!vs || !name || name[0] == '\0') return NULL;

    /* Reject names with path separators */
    if (strchr(name, '/') || strchr(name, '\\')) return NULL;

    pthread_mutex_lock(&vs->mutex);
    if (vs->retired) { pthread_mutex_unlock(&vs->mutex); return NULL; }   /* 127.595 */

    /* Check if already open */
    for (int32_t i = 0; i < vs->ncol; i++) {
        if (vs->collections[i] && strcmp(vs->collections[i]->name, name) == 0) {
            TkVecCollection *found = vs->collections[i];
            pthread_mutex_unlock(&vs->mutex);
            return found;
        }
    }

    /* Create new collection */
    TkVecCollection *col = (TkVecCollection *)calloc(1, sizeof(TkVecCollection));
    if (!col) { pthread_mutex_unlock(&vs->mutex); return NULL; }

    col->name = (char *)malloc(tk_strlen(name) + 1);
    if (!col->name) { free(col); pthread_mutex_unlock(&vs->mutex); return NULL; }
    strcpy(col->name, name);

    col->file_path = make_file_path(vs->data_dir, name);
    if (!col->file_path) { free(col->name); free(col); pthread_mutex_unlock(&vs->mutex); return NULL; }

    col->capacity = INIT_CAPACITY;
    col->count    = 0;
    col->dim      = 0;
    col->dirty    = 0;
    col->entries  = (VecEntry *)calloc((size_t)col->capacity, sizeof(VecEntry));
    if (!col->entries || pthread_mutex_init(&col->lock, NULL) != 0) {
        free(col->entries);
        free(col->file_path);
        free(col->name);
        free(col);
        pthread_mutex_unlock(&vs->mutex);
        return NULL;
    }

    /* Load from file if it exists */
    if (!collection_load(col)) {
        collection_free(col);
        pthread_mutex_unlock(&vs->mutex);
        return NULL;
    }

    /* Register with store */
    if (vs->ncol == vs->col_cap) {
        int32_t new_cap = vs->col_cap * 2;
        TkVecCollection **tmp = (TkVecCollection **)realloc(
            vs->collections,
            (size_t)new_cap * sizeof(TkVecCollection *)
        );
        if (!tmp) {
            collection_free(col);
            pthread_mutex_unlock(&vs->mutex);
            return NULL;
        }
        vs->collections = tmp;
        vs->col_cap     = new_cap;
    }
    vs->collections[vs->ncol++] = col;

    pthread_mutex_unlock(&vs->mutex);
    return col;
}

/* 127.595: the five collection operations below run with col->lock held
 * (the public wrappers at the end of the collection section take it), so a
 * collection handle shared between tasks is defined: each call sees and
 * leaves one whole state, in an unspecified order (semantics.md 7.1.8). */
static int upsert_locked(TkVecCollection *col,
                         const char      *id,
                         const float     *embedding,
                         int32_t          dim,
                         const char      *payload)
{

    /* Validate / lock in dimension */
    if (col->dim == 0) {
        col->dim = dim;
    } else if (col->dim != dim) {
        return 0; /* dimension mismatch */
    }

    /* Normalise the embedding */
    float *normed = (float *)malloc(sizeof(float) * (size_t)dim);
    if (!normed) return 0;
    if (!normalise(normed, embedding, dim)) {
        free(normed); /* zero vector */
        return 0;
    }

    /* Check for existing entry with same id → replace */
    for (int32_t i = 0; i < col->count; i++) {
        if (strcmp(col->entries[i].id, id) == 0) {
            /* Replace in-place.  121.23 (INF-05): the old entry was freed
             * before the new payload was allocated; on OOM the entry was
             * left with a NULL embedding AND payload (normed leaked), and
             * the next save did strlen(NULL).  Allocate first; on failure
             * the entry is untouched. */
            char *np = (char *)malloc(tk_strlen(payload) + 1);
            if (!np) { free(normed); return 0; }
            strcpy(np, payload);
            free(col->entries[i].embedding);
            free(col->entries[i].payload);
            col->entries[i].embedding  = normed;
            col->entries[i].dim        = dim;
            col->entries[i].payload    = np;
            col->entries[i].created_at = (int64_t)time(NULL);
            col->dirty = 1;
            return 1;
        }
    }

    /* Grow if needed */
    if (col->count == col->capacity) {
        int32_t new_cap = col->capacity * 2;
        VecEntry *tmp = (VecEntry *)realloc(col->entries,
                                             (size_t)new_cap * sizeof(VecEntry));
        if (!tmp) { free(normed); return 0; }
        col->entries  = tmp;
        col->capacity = new_cap;
    }

    /* Insert */
    VecEntry *e   = &col->entries[col->count];
    e->id         = (char *)malloc(tk_strlen(id) + 1);
    e->payload    = (char *)malloc(tk_strlen(payload) + 1);
    if (!e->id || !e->payload) {
        free(e->id);
        free(e->payload);
        free(normed);
        return 0;
    }
    strcpy(e->id,      id);
    strcpy(e->payload, payload);
    e->embedding  = normed;
    e->dim        = dim;
    e->created_at = (int64_t)time(NULL);
    col->count++;
    col->dirty = 1;
    return 1;
}

/* Simple insertion sort used by search to keep top_k results. */
static void insert_sorted(TkSearchResult *arr, int32_t *n, int32_t cap,
                           double score, const char *id, const char *payload)
{
    /* Only insert if list is not full or score > minimum */
    if (*n < cap) {
        /* Append and bubble up */
        int32_t pos = *n;
        arr[pos].score   = score;
        arr[pos].id      = (char *)malloc(tk_strlen(id) + 1);
        arr[pos].payload = (char *)malloc(tk_strlen(payload) + 1);
        if (!arr[pos].id || !arr[pos].payload) {
            free(arr[pos].id);
            free(arr[pos].payload);
            return;
        }
        strcpy(arr[pos].id,      id);
        strcpy(arr[pos].payload, payload);
        (*n)++;
        /* Bubble up (insertion sort descending) */
        while (pos > 0 && arr[pos].score > arr[pos - 1].score) {
            TkSearchResult tmp = arr[pos];
            arr[pos]           = arr[pos - 1];
            arr[pos - 1]       = tmp;
            pos--;
        }
    } else if (*n > 0 && score > arr[*n - 1].score) {
        /* Replace last (lowest) entry */
        free(arr[*n - 1].id);
        free(arr[*n - 1].payload);
        arr[*n - 1].score   = score;
        arr[*n - 1].id      = (char *)malloc(tk_strlen(id) + 1);
        arr[*n - 1].payload = (char *)malloc(tk_strlen(payload) + 1);
        if (!arr[*n - 1].id || !arr[*n - 1].payload) {
            free(arr[*n - 1].id);
            free(arr[*n - 1].payload);
            arr[*n - 1].id      = NULL;
            arr[*n - 1].payload = NULL;
            return;
        }
        strcpy(arr[*n - 1].id,      id);
        strcpy(arr[*n - 1].payload, payload);
        /* Bubble up */
        int32_t pos = *n - 1;
        while (pos > 0 && arr[pos].score > arr[pos - 1].score) {
            TkSearchResult tmp = arr[pos];
            arr[pos]           = arr[pos - 1];
            arr[pos - 1]       = tmp;
            pos--;
        }
    }
}

static TkSearchResultArray search_locked(TkVecCollection *col,
                                         const float     *query,
                                         int32_t          dim,
                                         int32_t          top_k,
                                         double           min_score)
{
    TkSearchResultArray out = { NULL, 0 };
    if (col->count == 0) return out;
    if (col->dim != dim) return out;

    /* Normalise query */
    float *q_norm = (float *)malloc(sizeof(float) * (size_t)dim);
    if (!q_norm) return out;
    if (!normalise(q_norm, query, dim)) {
        free(q_norm);
        return out; /* zero query vector */
    }

    /* Allocate result buffer */
    TkSearchResult *results = (TkSearchResult *)calloc((size_t)top_k,
                                                        sizeof(TkSearchResult));
    if (!results) { free(q_norm); return out; }

    int32_t found = 0;

    for (int32_t i = 0; i < col->count; i++) {
        VecEntry *e = &col->entries[i];
        if (!e->embedding || e->dim != dim) continue;
        double score = dot_product(e->embedding, q_norm, dim);
        if (score < min_score) continue;
        insert_sorted(results, &found, top_k, score, e->id, e->payload);
    }

    free(q_norm);

    /* Trim array to actual count */
    if (found == 0) {
        free(results);
        return out;
    }

    out.items = results;
    out.count = found;
    return out;
}

static int delete_locked(TkVecCollection *col, const char *id)
{
    for (int32_t i = 0; i < col->count; i++) {
        if (strcmp(col->entries[i].id, id) == 0) {
            entry_free_members(&col->entries[i]);
            /* Shift remaining entries left */
            for (int32_t j = i; j < col->count - 1; j++) {
                col->entries[j] = col->entries[j + 1];
            }
            col->count--;
            col->dirty = 1;
            return 1;
        }
    }
    return 0;
}

static int32_t delete_before_locked(TkVecCollection *col, int64_t before_ts)
{
    int32_t removed = 0;
    int32_t i = 0;
    while (i < col->count) {
        if (col->entries[i].created_at < before_ts) {
            entry_free_members(&col->entries[i]);
            for (int32_t j = i; j < col->count - 1; j++) {
                col->entries[j] = col->entries[j + 1];
            }
            col->count--;
            removed++;
            col->dirty = 1;
            /* do not increment i — re-examine slot i */
        } else {
            i++;
        }
    }
    return removed;
}

/* The public collection operations: argument checks, then the lock.  A
 * retired collection (its store was closed while the call was on its way
 * in) answers as an empty one and changes nothing. */
int vecstore_upsert(TkVecCollection *col, const char *id,
                    const float *embedding, int32_t dim, const char *payload)
{
    if (!col || !id || !embedding || dim < 1 || !payload) return 0;
    pthread_mutex_lock(&col->lock);
    int ok = col->retired ? 0 : upsert_locked(col, id, embedding, dim, payload);
    pthread_mutex_unlock(&col->lock);
    return ok;
}

TkSearchResultArray vecstore_search(TkVecCollection *col, const float *query,
                                    int32_t dim, int32_t top_k, double min_score)
{
    TkSearchResultArray out = { NULL, 0 };
    if (!col || !query || dim < 1 || top_k < 1) return out;
    pthread_mutex_lock(&col->lock);
    if (!col->retired) out = search_locked(col, query, dim, top_k, min_score);
    pthread_mutex_unlock(&col->lock);
    return out;
}

int vecstore_delete(TkVecCollection *col, const char *id)
{
    if (!col || !id) return 0;
    pthread_mutex_lock(&col->lock);
    int ok = col->retired ? 0 : delete_locked(col, id);
    pthread_mutex_unlock(&col->lock);
    return ok;
}

int32_t vecstore_delete_before(TkVecCollection *col, int64_t before_ts)
{
    if (!col) return 0;
    pthread_mutex_lock(&col->lock);
    int32_t n = col->retired ? 0 : delete_before_locked(col, before_ts);
    pthread_mutex_unlock(&col->lock);
    return n;
}

int32_t vecstore_count(TkVecCollection *col)
{
    if (!col) return 0;
    pthread_mutex_lock(&col->lock);
    int32_t n = col->count;
    pthread_mutex_unlock(&col->lock);
    return n;
}

/* -------------------------------------------------------------------------
 * Memory management
 * ------------------------------------------------------------------------- */

void vecstore_free_results(TkSearchResultArray *results)
{
    if (!results || !results->items) return;
    for (int32_t i = 0; i < results->count; i++) {
        free(results->items[i].id);
        free(results->items[i].payload);
    }
    free(results->items);
    results->items = NULL;
    results->count = 0;
}
