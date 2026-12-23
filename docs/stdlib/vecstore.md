---
title: std.vecstore
slug: vecstore
section: reference/stdlib
order: 51
---

**Status: Implemented** -- C runtime backing. The glue was a façade until story 136.4; `test/stdlib/vecstore_roundtrip.tk` now writes in one process and reads in another, so a pass proves the data reached disk.

## Overview

The `std.vecstore` module provides an embedded, file-backed vector store with
cosine similarity search.  It is designed for local semantic search, retrieval-
augmented generation (RAG) pipelines, and any workload that needs to persist
and query dense embeddings without an external database.

Key properties:

- **No external dependencies** — pure C99, no third-party libraries required.
- **Brute-force flat index** — exact nearest-neighbour search via cosine
  similarity.  Suitable for collections up to tens of thousands of entries.
- **File persistence** — each collection is saved to a binary `.vecs` file in
  the configured data directory by `vecstore.flush` or `vecstore.close`, and
  at no other time.
- **Dimension-agnostic** — a collection accepts embeddings of any fixed
  dimension (e.g. 384 or 768).  The dimension is locked in on the first
  upsert and validated on every subsequent upsert.
- **TTL sweeps** — `vecstore.deletebefore` removes entries older than a
  given Unix timestamp, enabling time-based expiry.
- **Thread-safe** — a store or collection handle may be shared between `sc`
  tasks (127.595).  The store's lock serialises its collection list, flush and
  close; each collection's own lock serialises `vecstore.upsert`,
  `vecstore.delete`, `vecstore.deletebefore`, `vecstore.search`,
  `vecstore.count` and that collection's save.  Each call sees and leaves one
  whole state; the order of calls from different tasks is unspecified.

---

## Types

### $vecstorehandle

An opaque handle representing an open vector store rooted at a directory on
disk.  Returned by `vecstore.open`.  A single process may hold multiple
`$vecstorehandle` handles pointing at different directories.

### $veccollection

An opaque handle representing a named collection within a `$vecstorehandle`.
Collections are independent: each has its own entries, dimension, and backing
file.  Returned by `vecstore.collection`.

### $vecentry

Represents a single stored embedding.

| Field        | Type     | Description                                 |
|--------------|----------|---------------------------------------------|
| `id`         | `str`    | Application-defined unique identifier       |
| `embedding`  | `@(f64)` | Raw embedding vector (before normalisation) |
| `payload`    | `str`    | Arbitrary string payload (JSON, text, etc.) |
| `createdat`  | `i64`    | Unix timestamp (seconds) set on upsert      |

### $searchresult

Represents one result from a similarity search.

| Field     | Type  | Description                                    |
|-----------|-------|------------------------------------------------|
| `id`      | `str` | Entry identifier                               |
| `score`   | `f64` | Cosine similarity score in the range [−1, 1]   |
| `payload` | `str` | The payload string stored with the entry       |

### $vecerr

A sum type for errors returned by `vecstore.open` and `vecstore.collection`.

| Variant        | Field Type | Meaning                                          |
|----------------|------------|--------------------------------------------------|
| `$ioerr`       | `str`      | File or directory could not be read or written   |
| `$dimmismatch` | `str`      | Upsert dimension differs from collection's first |
| `$notfound`    | `str`      | Requested entry or resource does not exist       |

`vecstore.open` and `vecstore.collection` bind the variant in the `$err` arm (127.588): an empty path, an invalid collection name (empty, or holding `/` or `\`), a closed store, an unreadable collection file or an allocation failure is `$ioerr`, with a message naming the call and the value (`vecstore.collection: invalid collection name: a/b`).

---

## Store Lifecycle

### vecstore.open(data_dir: str): $vecstorehandle!$vecerr

Opens (or creates) a vector store rooted at `data_dir`.  The directory must
already exist and be writable.  Collections are loaded lazily — their backing
files are read from disk when `vecstore.collection` is first called.

Returns `$vecerr.$ioerr` if `data_dir` does not exist or cannot be accessed.

**Example:**
```toke
let vs=vecstore.open("/var/data/embeddings");
```

### vecstore.close(vs: $vecstorehandle): void

Flushes all dirty collections to disk and releases the store's entries and
collection data.  Each collection is written to `{data_dir}/{name}.vecs` in
binary format.  After `vecstore.close` the `$vecstorehandle` and every
`$veccollection` it opened are answered as the null handle (`vecstore.flush`
`false`, `vecstore.count` 0, `vecstore.upsert` `false`, `vecstore.collection`
`$err`, ...), and a second `vecstore.close` does nothing (138.61).  This holds
for the life of the process, also after the same directory is opened again:
the closed store and collection records themselves stay allocated (a few
dozen bytes each, plus their `.path` / `.name`, which still read), so a later
`vecstore.open` or `vecstore.collection` never reuses their addresses and an
old handle never comes to name a new store (138.64).  A handle
`vecstore.open` or `vecstore.collection` did not make -- a record literal or a
value cast with `as` -- is the null handle too.

**Example:**
```toke
vecstore.close(vs);
```

### vecstore.flush(vs: $vecstorehandle): bool

Writes every collection with unsaved changes to disk **now**, and keeps the
store and its collections open.  Each file is written to a temporary unique
to that save (`{data_dir}/{name}.vecs.tmp.{pid}.{n}`, created exclusively),
synced to storage, and renamed over `{data_dir}/{name}.vecs`, so a process
that dies during the write leaves the previous complete file rather than a
truncated one, and concurrent saves of one file (two flushes, or two stores
opened on one directory) leave one save's whole content, never a mix
(127.595).

Returns `true` when every changed collection was written (and when nothing had
changed).  Returns `false` if any write failed; that collection keeps its
unsaved changes, and the next `vecstore.flush` or `vecstore.close` tries again.

**Example:**
```toke
let saved=vecstore.flush(vs);
```

## Durability: flush or close is required

**Writes are not durable until `vecstore.flush` or `vecstore.close` returns.**
`upsert`, `delete` and `deletebefore` change memory only.  There is no
background writer, no write threshold and no timer: a process that crashes, is
killed, or exits without closing loses every change made since its last
`flush` or `close`.  That is deliberate (story 136.15) — durability happens at
a call you can see in your own source, never at a moment you cannot predict.

So: call `vecstore.flush` at each point where the writes so far must survive a
crash, and call `vecstore.close` before the process ends.  Both write under the
`fs.write` capability (`--allow-write`): `flush` always takes it, and `close`
takes it only when there are unsaved changes, so a read-only consumer closes
without the grant.
`test/conform/C435_vecstore_flush_durable.sh` kills a writer with `SIGKILL`
after a flush and reads the store back in a new process: the flushed entry is
there, and the entries written after the flush — or to a store never flushed —
are not.

---

## Collection Operations

### vecstore.collection(vs: $vecstorehandle; name: str): $veccollection!$vecerr

Returns a handle for the named collection within `vs`.  If a backing file
`{data_dir}/{name}.vecs` exists it is loaded into memory.  If the file does
not exist an empty collection is created in memory (it is written to disk by
the next `vecstore.flush` or `vecstore.close` after a change).  Needs the
`fs.read` capability (`--allow-read`) on every call, whether or not the file
exists yet.

Returns `$vecerr.$ioerr` if the backing file exists but cannot be parsed.

Collection names must be non-empty and must not contain path separators.

**Example:**
```toke
let col=vecstore.collection(vs;"documents");
```

### vecstore.upsert(col: $veccollection; id: str; embedding: @(f64); payload: str): bool

Inserts a new entry or replaces an existing entry with the given `id`.
`embedding` is an `f64` array; toke arrays carry their own length, so the
dimension is taken from the array and is **not** a parameter.  `payload` is an
arbitrary string stored alongside the vector (typically serialised JSON).

Entries are held in memory until `vecstore.flush` or `vecstore.close` writes
them out — see Durability above.  A consumer that calls neither loses
everything it wrote.

The embedding is normalised to unit length on storage.  Cosine similarity
queries therefore reduce to a dot product, keeping search fast.

Returns `true` on success.  Returns `false` if:
- the embedding's length does not match the collection's established dimension
  (the first upsert locks the dimension).
- the embedding is empty.
- `embedding` is the zero vector (cannot be normalised).

The creation timestamp is set to the current Unix time (seconds) on every upsert,
whether inserting or replacing.

**Example:**
```toke
let emb=@(0.1;0.9;0.4);
let ok=vecstore.upsert(col;"doc-1";emb;"{\"title\":\"hello\"}");
```

### vecstore.search(col: $veccollection; query: @(f64); topk: i32; minscore: f64): @($searchresult)

Performs a brute-force cosine similarity search over all entries in `col`.
`query` is an `f64` array whose length must match the collection's dimension;
it is normalised before comparison.

Returns up to `topk` `$searchresult` values with score >= `minscore`, sorted by
descending score.  Returns a zero-length array — never a null — if the
dimension mismatches, the collection is empty, or no entry clears `minscore`.

**Example:**
```toke
let results=vecstore.search(col;queryemb;5;0.7);
lp(let i=0;i<results.len();i=i+1){
  let r=results.get(i);
  io.println(str.concat(r.id;str.concat(" score=";str.fromfloat(r.score))))
};
```

### vecstore.delete(col: $veccollection; id: str): bool

Removes the entry with the given `id` from the collection.  Returns `true` if
the entry existed and was removed, `false` if no entry with that `id` was
found.

**Example:**
```toke
let removed=vecstore.delete(col;"doc-1");
```

### vecstore.deletebefore(col: $veccollection; beforets: i64): i32

Removes all entries whose creation timestamp (Unix seconds) is strictly less
than `beforets`.  Returns the number of entries removed.

Useful for TTL sweeps: pass `time.now() / 1000 - ttl_seconds` to expire
entries older than `ttl_seconds`.

**Example:**
```toke
(* Expire entries older than 7 days *)
let cutoff=(time.now()/1000)-(7*86400);
let removed=vecstore.deletebefore(col;cutoff);
io.println(str.concat("expired ";str.concat(str.fromint(removed);" entries")));
```

### vecstore.count(col: $veccollection): i32

Returns the number of entries currently in the collection.

**Example:**
```toke
let n=vecstore.count(col);
io.println(str.concat("collection has ";str.concat(str.fromint(n);" entries")));
```

---

## Persistence Format

Each collection is persisted to `{data_dir}/{name}.vecs` by `vecstore.flush`
and `vecstore.close` (written to a unique `{name}.vecs.tmp.{pid}.{n}`, synced, then renamed).  The binary file layout is:

```
Header (24 bytes):
  magic    u32   0x544B5643  ("TKVC")
  version  u32   1
  count    u32   number of entries
  dim      u32   vector dimension
  _pad     u64   reserved (zero)

Per-entry (variable length):
  id_len   u32
  id       u8[id_len]   (not null-terminated in file)
  pay_len  u32
  payload  u8[pay_len]  (not null-terminated in file)
  ts       i64          created_at (Unix seconds)
  floats   f32[dim]     normalised embedding
```

All multi-byte integers are written in the host's native byte order.  Files
are not portable across architectures of differing endianness.

---

## Patterns

### Ingest, query, persist

The two orthogonal unit vectors make the scores exact: the query matches
`doc-1` at 1.0 and `doc-2` at 0.0, so a floor of 0.5 must return exactly one
hit. That is the same property `test/stdlib/vecstore_roundtrip.tk` asserts, and
it is what a stub cannot fake.

```toke
m=vecstoredemo;
i=vs:std.vecstore;
i=io:std.io;
i=str:std.str;

f=main():i64{
  let s=mt vs.open("/tmp/tokevecdemo"){$ok:v v;$err:e <1};
  let col=mt vs.collection(s;"chunks"){$ok:c c;$err:e <1};

  vs.upsert(col;"doc-1";@(1.0;0.0;0.0);"{\"text\":\"the quick brown fox\"}");
  vs.upsert(col;"doc-2";@(0.0;1.0;0.0);"{\"text\":\"unrelated\"}");
  io.println(str.concat("count=";str.fromint(vs.count(col))));

  let hits=vs.search(col;@(1.0;0.0;0.0);5;0.5);
  io.println(str.concat("above 0.5: ";str.fromint(hits.len())));
  lp(let i=0;i<hits.len();i=i+1){
    let r=hits.get(i);
    io.println(str.concat(r.id;str.concat(" score=";str.fromfloat(r.score))))
  };

  (* Nothing above is on disk until this flush returns true. *)
  let saved=vs.flush(s);
  io.println(str.concat("saved=";str.fromint(saved)));

  vs.close(s);
  <0
};
```

### TTL sweep on startup

```toke
m=vecstorettl;
i=vs:std.vecstore;
i=tm:std.time;
i=io:std.io;
i=str:std.str;

f=main():i64{
  let s=mt vs.open("/tmp/tokevecdemo"){$ok:v v;$err:e <1};
  let col=mt vs.collection(s;"sessioncontext"){$ok:c c;$err:e <1};

  (* remove anything created more than an hour ago *)
  let cutoff=(tm.now()/1000)-3600;
  let n=vs.deletebefore(col;cutoff);
  io.println(str.concat("evicted ";str.concat(str.fromint(n);" stale entries")));

  vs.close(s);
  <0
};
```

## See Also

- `std.llm` -- the usual source of the embeddings stored here.
- `std.db` -- when the collection outgrows a brute-force flat index.
