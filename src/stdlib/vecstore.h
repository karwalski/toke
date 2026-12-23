/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_VECSTORE_H
#define TK_STDLIB_VECSTORE_H

/*
 * vecstore.h — C interface for the std.vecstore standard library module.
 *
 * Embedded flat-index vector store with cosine similarity search.
 * Vectors are normalised to unit length on upsert; search is a dot product.
 *
 * Type mappings:
 *   str           = const char *  (null-terminated UTF-8)
 *   @(f32) / float* = const float *
 *   i32           = int32_t
 *   i64           = int64_t
 *   f64           = double
 *   bool          = int  (0 = false, 1 = true)
 *
 * Ownership rules:
 *   - vecstore_open     — caller owns the returned TkVecStore* and must call
 *                         vecstore_close to release it.
 *   - vecstore_collection — caller owns the returned TkVecCollection*.
 *                           The collection's lifetime must not exceed that of
 *                           the parent TkVecStore.
 *   - vecstore_search   — caller owns the returned TkSearchResultArray and
 *                         must call vecstore_free_results to release it.
 *   - All other functions return scalar values; no cleanup required.
 *
 * Thread safety (127.595): a store's mutex serialises its collection list,
 * flush and close; each collection's own lock serialises upsert, delete,
 * deletebefore, search, count and the save of that collection.  So a store
 * or collection handle may be shared between threads (`sc` tasks), and each
 * call sees and leaves one whole state.  A save writes a uniquely named
 * temporary and renames it over the collection file, so concurrent saves of
 * one file -- even through two stores opened on one directory -- leave one
 * save's whole content.  vecstore_close (the C API's release) must not race
 * other calls on the same store; the toke glue uses vecstore_retire, which
 * may.
 *
 * No external dependencies beyond libc and pthreads.
 *
 * Story: 72.5.3
 */

#include <stdint.h>

/* -------------------------------------------------------------------------
 * Opaque handle types
 * ------------------------------------------------------------------------- */

typedef struct TkVecStore      TkVecStore;
typedef struct TkVecCollection TkVecCollection;

/* -------------------------------------------------------------------------
 * Result types
 * ------------------------------------------------------------------------- */

/* One result from vecstore_search. */
typedef struct {
    char  *id;       /* heap-allocated, owned by TkSearchResultArray */
    double score;    /* cosine similarity in [-1, 1] */
    char  *payload;  /* heap-allocated, owned by TkSearchResultArray */
} TkSearchResult;

/* Array of search results returned by vecstore_search.
 * Free with vecstore_free_results(). */
typedef struct {
    TkSearchResult *items;
    int32_t         count;
} TkSearchResultArray;

/* -------------------------------------------------------------------------
 * Store lifecycle
 * ------------------------------------------------------------------------- */

/* vecstore.open(data_dir:str) -> VecStore!VecErr
 *
 * Opens (or initialises) a vector store rooted at data_dir.  The directory
 * must already exist.  Returns NULL on failure (e.g. directory not found). */
TkVecStore *vecstore_open(const char *data_dir);

/* vecstore.close(vs:VecStore) -> void
 *
 * Flushes all dirty collections to disk (as vecstore_flush) and frees all
 * resources.  Each
 * collection is written to {data_dir}/{name}.vecs.  After this call the
 * TkVecStore pointer and all TkVecCollection pointers derived from it are
 * invalid. */
void vecstore_close(TkVecStore *vs);

/* 138.64: as vecstore_close, but the store and collection structs (and their
 * data_dir / name strings) are kept allocated, never freed, so their
 * addresses are never reused.  For the toke glue, whose handles are those
 * addresses; C callers use vecstore_close. */
void vecstore_retire(TkVecStore *vs);

/* vecstore.flush(vs:VecStore) -> bool
 *
 * 136.15: writes every dirty collection to disk now, without closing.  Each
 * file is written to {path}.tmp, fsynced and renamed over {path}, so a crash
 * during the write leaves the previous complete file.  Returns 1 when every
 * dirty collection was written (or none was dirty), 0 if any write failed;
 * a failed collection stays dirty and is retried by the next flush or close.
 * Nothing else writes to disk: between a write and the next flush or close,
 * a process that dies loses that write. */
int vecstore_flush(TkVecStore *vs);

/* 1 if any collection of vs has changes not yet on disk, else 0 -- i.e.
 * whether vecstore_flush / vecstore_close would write. */
int vecstore_dirty(TkVecStore *vs);

/* 138.19: the directory the store keeps its collection files in
 * ({data_dir}/{name}.vecs), for the capability gates. */
const char *vecstore_datadir(const TkVecStore *vs);

/* -------------------------------------------------------------------------
 * Collection operations
 * ------------------------------------------------------------------------- */

/* vecstore.collection(vs:VecStore, name:str) -> VecCollection!VecErr
 *
 * Returns a handle for the named collection.  If a backing file
 * {data_dir}/{name}.vecs exists it is loaded; otherwise an empty collection
 * is created.  Returns NULL on I/O error.
 *
 * The returned pointer is owned by the caller but must not outlive the
 * parent TkVecStore. */
TkVecCollection *vecstore_collection(TkVecStore *vs, const char *name);

/* vecstore.upsert(col, id, embedding, dim, payload) -> bool
 *
 * Inserts or replaces an entry.  The embedding is normalised to unit length.
 * Returns 1 on success, 0 on failure (dim mismatch, zero vector, etc.). */
int vecstore_upsert(TkVecCollection *col,
                    const char      *id,
                    const float     *embedding,
                    int32_t          dim,
                    const char      *payload);

/* vecstore.search(col, query, dim, top_k, min_score) -> [SearchResult]
 *
 * Brute-force cosine similarity search.  Returns up to top_k results with
 * score >= min_score, sorted by descending score.
 * Caller must free the result with vecstore_free_results(). */
TkSearchResultArray vecstore_search(TkVecCollection *col,
                                    const float     *query,
                                    int32_t          dim,
                                    int32_t          top_k,
                                    double           min_score);

/* vecstore.delete(col, id) -> bool
 *
 * Removes the entry with the given id.  Returns 1 if found and removed,
 * 0 if not found. */
int vecstore_delete(TkVecCollection *col, const char *id);

/* vecstore.delete_before(col, before_ts) -> i32
 *
 * Removes all entries with created_at < before_ts (Unix seconds).
 * Returns the number of entries removed. */
int32_t vecstore_delete_before(TkVecCollection *col, int64_t before_ts);

/* vecstore.count(col) -> i32
 *
 * Returns the number of entries in the collection. */
int32_t vecstore_count(TkVecCollection *col);

/* -------------------------------------------------------------------------
 * Memory management
 * ------------------------------------------------------------------------- */

/* Free a TkSearchResultArray returned by vecstore_search. */
void vecstore_free_results(TkSearchResultArray *results);

#endif /* TK_STDLIB_VECSTORE_H */
