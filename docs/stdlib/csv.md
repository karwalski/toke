---
title: std.csv
slug: csv
section: reference/stdlib
order: 8
---

**Status: Implemented** -- C runtime backing.

The `std.csv` module provides RFC 4180 compliant CSV parsing and serialisation. For small files that fit comfortably in memory, `csv.parse` loads all rows at once. For large files where row-by-row processing avoids holding everything in memory, use the `csv.reader` / `csv.next` streaming pattern instead.

## Types

### $csvrow

A single parsed row. Each element of `fields` corresponds to one delimited column in the source data; quoted fields have their quotes stripped and embedded double-quotes unescaped.

| Field | Type | Meaning |
|-------|------|---------|
| fields | @($str) | Ordered field values for one row |

### $csvreader

An opaque streaming reader handle created by `csv.reader` or `csv.readeropts`. It holds a reference to the source byte buffer, the current read position, the configured separator, and a line counter. The handle must not be used after the source buffer is freed. It has no readable fields: reading one is a compile error, E4034 (138.65; until then `r.pos` read the handle's token as a record and died with SIGSEGV). After `csv.close` it is no reader: `csv.next` and `csv.header` return `$err` with kind `badarg`, `csv.atend` is true, and a second `csv.close` does nothing; so is any value `csv.reader` did not return, such as `5 as $csvreader` (138.63).

### $csvwriter

An opaque writer handle created by `csv.writer`. It accumulates rows in an internal byte buffer. Fields containing the separator, a double-quote, or a newline are automatically quoted and escaped according to RFC 4180. Call `csv.flush` to retrieve the accumulated bytes. It has no readable fields: the interface declares `buf`, `sep` and `pos`, but reading one is a compile error, E4034 (138.65; until then `w.sep` printed 0 whatever the separator). A value `csv.writer` did not return is no writer: `csv.writerow` ignores it and `csv.flush` returns no bytes (138.63).

### $csverr

Returned by functions that may encounter malformed input, and bound by the `$err` arm of every fallible `csv.*` call.

| Field | Type | Meaning |
|-------|------|---------|
| msg | $str | Human-readable description of the refusal; it names the line where there is one. The wording is not an interface |
| line | u64 | 1-based physical line where the refusal was detected, or 0 when none applies |
| kind | $str | The stable token to branch on: `eof`, `opts`, `empty`, `bom`, `encoding`, `delimiter`, `quote`, `ragged`, `toolarge`, `badarg` or `nomem` |

`eof` is not a refusal: it is how `csv.next` reports that the rows ran out. Every other kind is. `csv.lasterr()`, `csv.lasterrkind()` and `csv.lasterrline()` used to carry these three facts, because the error ABI once bound no payload; it now does, and all three were retired by 127.102a — read `e.msg`, `e.kind` and `e.line` instead.

## Functions

### csv.parse(data: @(byte)): @($csvrow)!$csverr

Parses an entire CSV buffer at once and returns all rows as an array. The first row is included as a normal `csvrow` and is not treated as a header automatically -- if your data has a header row, discard or use `fields` from `rows.get(0)` directly. Returns `$csverr` if any row is malformed. Use this function for files small enough to hold in memory; prefer `csv.reader` / `csv.next` for large inputs.

```toke
m=example;
i=csv:std.csv;
i=str:std.str;

f=parsedemo():i64{
  let raw=str.bytes("name,score\nAlice,95\nBob,87");
  <mt csv.parse(raw) {
    $ok:rows 0;
    $err:e   1
  }
};
```

### csv.reader(data: @(byte); sep: u8): $csvreader

Creates a streaming reader over the byte buffer `data` using `sep` as the field delimiter. The buffer is not copied; it must remain valid for the lifetime of the reader. Pass `44` for comma (`,`) or `9` for tab (`\t`).

```toke
m=example;
i=csv:std.csv;
i=str:std.str;

f=readerdemo():i64{
  let data=str.bytes("a,b,c\n1,2,3\n");
  let r=csv.reader(data;44);
  < 0
};
```

### csv.header(r: $csvreader): @($str)!$csverr

Reads and returns the first row of the reader as a header row. If called before any `csv.next` calls, it consumes the first row and caches it so that subsequent `csv.next` calls begin at the second row. Returns `$csverr` if the first row is malformed.

```toke
m=example;
i=csv:std.csv;
i=str:std.str;

f=headerdemo():i64{
  let data=str.bytes("name,age\nAlice,30\nBob,25");
  let r=csv.reader(data;44);
  <mt csv.header(r) {
    $ok:hdr 0;
    $err:e  1
  }
};
```

### csv.next(r: $csvreader): $csvrow!$csverr

Reads and returns the next row from the reader. Returns `$csverr` with `kind` equal to `"eof"` to signal clean end-of-file; any other `kind` is a refusal, and `line` says where. Advance through all rows by calling `csv.next` in a loop until the error path is taken.

```toke
m=example;
i=csv:std.csv;
i=str:std.str;

f=nextdemo():i64{
  let data=str.bytes("1,2\n3,4\n");
  let r=csv.reader(data;44);
  <mt csv.next(r) {
    $ok:row 0;
    $err:e  (if(e.kind=="eof"){1}el{2})
  }
};
```

### csv.writer(sep: u8): $csvwriter

Creates an empty CSV writer that uses `sep` as the field delimiter. Pass `44` for comma (`,`) or `9` for tab. Write rows with `csv.writerow` and retrieve the accumulated output with `csv.flush`.

```toke
m=example;
i=csv:std.csv;

f=writerdemo():i64{
  let w=csv.writer(44);
  < 0
};
```

### csv.writerow(w: $csvwriter; fields: @($str)): void

Appends one row to the writer's internal buffer. Fields that contain the separator character, a double-quote, or a newline are automatically wrapped in double-quotes and any embedded double-quotes are doubled per RFC 4180.

```toke
m=example;
i=csv:std.csv;

f=writerowdemo():i64{
  let w=csv.writer(44);
  csv.writerow(w;@("name";"score"));
  csv.writerow(w;@("Alice";"95"));
  csv.writerow(w;@("Bob, Jr.";"87"));
  < 0
};
```

### csv.flush(w: $csvwriter): @(byte)

Returns the full accumulated CSV content as a byte array. The writer's internal buffer is not cleared; successive calls to `csv.flush` return all rows written so far. Convert to a string with `str.frombytes` or write directly to a file.

```toke
m=example;
i=csv:std.csv;

f=flushdemo():i64{
  let w=csv.writer(44);
  csv.writerow(w;@("x";"y"));
  csv.writerow(w;@("1";"2"));
  let out=csv.flush(w);
  < 0
};
```

### csv.serialize(rows: @(@($str))): $str

Writes every row at once and returns the CSV text: the same bytes as a `csv.writer(44)`, one `csv.writerow` per row and a `csv.flush`. Fields are comma-separated and quoted per RFC 4180 (a field with a comma, a double-quote or a line break is wrapped in double-quotes, and its double-quotes are doubled), rows are separated by CRLF, and there is no line break after the last row. No rows gives `""`; an empty row is an empty line. Rows may have different lengths. (127.354: until this release the parameter was an ABI placeholder that no toke value matched.)

```toke
m=example;
i=csv:std.csv;

f=serializedemo():$str{
  let rows=@(@("name";"score");@("Bob, Jr.";"87"));
  < csv.serialize(rows)
};
```

### csv.readeropts(data: @(byte); o: $csvopts): $csvreader!$csverr

Opens the strict reader: the options are checked, the bytes validated in the declared encoding, and a byte-order mark handled by policy, so a malformed export is refused with its line instead of read as content. Build the options with `csv.opts(delim; quote; encoding; bom; ragged; hasheader)`. `ragged` says what happens to a row whose field count differs from the first row's:

| `ragged` | A short row | A long row |
|---|---|---|
| `"error"` (default) | refused, kind `ragged` | refused, kind `ragged` |
| `"pad"` | lengthened with `""` fields to the first row's width | refused, kind `ragged` (fields are never discarded) |
| `"report"` | returned as it stands, and recorded for `csv.raggedreport` | the same |

**The `"pad"` bound** (127.578). Padding writes a field for every missing column of every short row, so its fields grow with width x rows while the input grows with width + rows: a 64 KiB input of a 10,000-column header and 22,768 rows of one value would be 227 million fields. Over a reader's life `"pad"` therefore adds at most **1 Mi (1,048,576) + 8 empty fields per byte of input**, and never more than **32 Mi (33,554,432)** whatever the input. The row that would pass the bound is refused with kind `toolarge` and its line, and the reader ends, as after every other refusal: `csv.next` returns the error, never a half-padded row, and the rows read before it were complete rows. Every CSV in the toke repositories pads under 0.01 fields per byte; a reader that pads fewer than 1 Mi fields is never refused.

```toke
m=example;
i=csv:std.csv;
i=str:std.str;

f=padded(r:$csvreader):i64{
  let hdr=csv.header(r);
  <mt csv.next(r) {$ok:row row.fields.len;$err:e 0}
};

f=paddemo():i64{
  let o=csv.opts(",";"\"";"utf-8";"strip";"pad";true);
  <mt csv.readeropts(str.bytes("id,name,amount\n1,alice\n");o) {
    $ok:r  padded(r);
    $err:e 0
  }
};
```

**Concurrent tasks.** Each failure's message, line and kind travel with that
call's result: two `sc` tasks that call `std.csv` at once each get their own
`$csverr`, never the other task's. Until 127.598 the C runtime kept one
process-wide last-error record that every call cleared and every refusal
wrote, so a concurrent task's refusal could replace the line and message an
`$err` arm bound. The record now belongs to the calling thread.

## Usage Examples

Read a CSV file, filter rows where score is above a threshold, write the filtered subset to a new file:

```toke
m=csvfilter;
i=csv:std.csv;
i=str:std.str;
i=file:std.file;

f=filterscores(inpath:$str;outpath:$str;threshold:$str):i64{
  let raw=mt file.read(inpath) {
    $ok:s  str.bytes(s);
    $err:e @()
  };

  let rows=mt csv.parse(raw) {
    $ok:r  r;
    $err:e @()
  };

  let w=csv.writer(44);

  let hdr=mt rows.get(0) {
    $ok:r  r;
    $err:e $csvrow{fields:@()}
  };
  csv.writerow(w;hdr.fields);

  lp(let i=1;i<rows.len;i=i+1){
    let row=mt rows.get(i) {
      $ok:r  r;
      $err:e $csvrow{fields:@()}
    };
    let score=mt row.fields.get(1) {
      $ok:s  s;
      $err:e "0"
    };
    if(!(score<threshold)){
      csv.writerow(w;row.fields)
    }el{}
  };

  let out=csv.flush(w);
  let txt=mt str.frombytes(out) {
    $ok:t  t;
    $err:e <1
  };
  <mt file.write(outpath;txt) {
    $ok:ok 0;
    $err:e 1
  }
};
```

## Dependencies

None.
