---
title: std.yaml
slug: yaml
section: reference/stdlib
order: 41
---

**Status: Implemented** -- C runtime backing.

The `std.yaml` module provides functions for parsing and emitting YAML, one of toke's secondary serialization formats. The accessors (`yaml.str`, `yaml.i64`, ...) read one key of a document's mapping, and a nested value can be read in turn; `yaml.fromjson` and `yaml.tojson` convert whole documents. YAML is particularly suited for nested configuration data where its indentation-based structure provides natural readability.

YAML is a **secondary format** in toke's serialization hierarchy: TOON (default) > YAML (secondary) > JSON (secondary). See [Data Formats](/docs/reference/data-formats) for the full strategy.

## Types

### $yamlval

An opaque wrapper around a raw YAML string. Obtained by calling `yaml.dec` on valid YAML input.

| Field | Type | Meaning |
|-------|------|---------|
| raw | $str | The underlying YAML string |

### $yamlerr

A sum type representing YAML operation failures.

| Variant | Field Type | Meaning |
|---------|------------|---------|
| $parse | $str | The input string is not valid YAML (for `yaml.fromjson`, not valid JSON; for `yaml.dec`, the accessors and `yaml.tojson`, not YAML they read: see [`yaml.tojson`](#yamltojsony-str-stryamlerr)) |
| $type | $str | The value exists but is not the expected type |
| $missing | $str | The requested key does not exist in the mapping |
| $toolarge | $str | `yaml.fromjson`: the YAML would exceed the output bound, or the JSON nests more than 256 arrays or objects deep; `yaml.dec`, the accessors and `yaml.tojson`: the YAML does |

Every `!$yamlerr` function binds its variant in the `$err` arm, and the
variant's message names the call and, for an accessor, the key:
`yaml.dec: empty input`, `yaml.str: missing key: host`,
`yaml.i64: not an i64: port`, `yaml.bool: not a bool: debug`.

```toke
m=app;
i=io:std.io;
i=yaml:std.yaml;
f=demo():i64{
  let y=mt yaml.dec("port: abc\n") {$ok:v v;$err:e yaml.empty()};
  let port=mt yaml.i64(y;"port") {$ok:n n;$err:e mt e {
    $parse:m 0;
    $type:m 0;
    $missing:m 8080;
    $toolarge:m 0
  }};
  io.println("\(port)");
  < 0
};
```

## Functions

### yaml.enc(v: $str): $str

Writes a string as a YAML scalar that reads back as the same string: `yaml.str`,
`yaml.arr` and the key lookup return `v`, and so does a YAML parser. The text
is double-quoted, with YAML's escapes, when it holds one of
``: # [ ] { } , & * ! | > ' " % @`` or a line break, and in every case where
`yaml.fromjson` quotes a key (see **Strings** there). Anything else is
returned as it is. So the result can stand as a value, as a key, or inside
`[...]` and `{...}`.

| `v` | `yaml.enc(v)` |
|-----|---------------|
| `hello`, `a\b` | `hello`, `a\b` |
| `key: value` | `"key: value"` |
| `C:\new` | `"C:\\new"` |
| `true`, `42`, `- x` | `"true"`, `"42"`, `"- x"` |

The argument is always a string: to write a number or a bool, put its text in
the document without `yaml.enc`. Until 127.703 the text between the quotes was
not escaped, and `true`, `42` and `- x` were written plain.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let y=yaml.enc("hello");
  let q=yaml.enc("key: value");
  < 0
};
```

### yaml.empty(): $yamlval

Returns the empty YAML document. Use it as the `$err` arm of a `mt` over
`yaml.dec`, where the match has to produce a `$yamlval` and the only other
constructor is the call that has just failed.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let empty=yaml.empty();
  < 0
};
```

### yaml.dec(s: $str): $yamlval!$yamlerr

Checks a YAML string and returns it as a `$yamlval`. It reads what `yaml.tojson`
reads (see **Read** and **Refused** there; `.inf`, `.nan` and long hexadecimal
integers, which only JSON cannot hold, are allowed). Anything else is
`$yamlerr.$parse` with the byte offset, and the empty string is `$parse` too:

```text
yaml.dec: cannot read this YAML: block scalars are not supported at byte 3
```

Until 127.737 only the empty string was refused.

**Keys and nesting.** An accessor finds a key of the document's own mapping, not
one nested in it. To go deeper, read the nested value with `yaml.str`, pass it to
`yaml.dec`, and read from that; an item of `yaml.arr` is a `$yamlval` already.
Until 127.737 the accessors read lines: the first line starting with the key
won, whatever mapping it was in.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let y=mt yaml.dec("name: Alice\nage: 30\n") {$ok:v v;$err:e yaml.empty()};
  < 0
};
```

### yaml.str(y: $yamlval; key: $str): $str!$yamlerr

Extracts the text of a key's value: a plain scalar as written (`1`, `null`), an
empty value as `""`, and a mapping or sequence as YAML that `yaml.dec` reads.
The quotes of a quoted scalar are stripped, and the
escapes of a quoted value are decoded: `msg: "a\nb"` is `a`, a newline, `b`
(127.640; the escapes came back as text before). Every accessor finds a quoted
key by the text it stands for: `yaml.str(y;"a: b")` reads `"a: b": x`. A comment
after the value (a blank, then `#`) is not part of it, for every accessor
(127.704).

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):i64{
  let name=mt yaml.str(y;"name") {$ok:s s;$err:e "unknown"};
  < 0
};
```

### yaml.i64(y: $yamlval; key: $str): i64!$yamlerr

Extracts a signed 64-bit integer by key: a plain decimal, `0x` or `0o` integer in
range. Anything else is `$type`: `12abc`, `1.9` and the string `"42"`, which gave
12, 1 and 42 until 127.737.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):i64{
  let age=mt yaml.i64(y;"age") {$ok:n n;$err:e 0};
  < age
};
```

### yaml.f64(y: $yamlval; key: $str): f64!$yamlerr

Extracts a 64-bit float by key: a plain integer or float, `.inf` or `.nan`. A
number too large for an f64, a quoted one and text after a number are `$type`.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):f64{
  let pi=mt yaml.f64(y;"pi") {$ok:f f;$err:e 0.0};
  < pi
};
```

### yaml.bool(y: $yamlval; key: $str): bool!$yamlerr

Extracts a boolean by key. Accepts `true`/`false` and YAML-style `yes`/`no`, plain, in lower case, upper
case or with a capital. `"true"` is a string, so `$type`.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):bool{
  let active=mt yaml.bool(y;"active") {$ok:b b;$err:e false};
  < active
};
```

### yaml.arr(y: $yamlval; key: $str): @($yamlval)!$yamlerr

Extracts a YAML sequence, block or `[...]`, as an array of `$yamlval` values. An
item's `.raw` is its text as `yaml.str` gives a value's, so an item that is a
mapping can be passed to the accessors. A value that is no sequence, an empty one
included, is `$type`; `[]` has no items. Until 127.737 nested sequences were
flattened, and `[1, 2]` and a sequence at its key's own column had no items.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):i64{
  let items=mt yaml.arr(y;"items") {$ok:a a;$err:e @()};
  < 0
};
```

### yaml.fromjson(json: $str): $str!$yamlerr

Converts a JSON string to YAML format: objects become block mappings and
arrays block sequences, each level indented two columns further. The input
must be JSON; anything else is `$yamlerr.$parse` (see **Input** below).

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let j="{\"name\":\"Alice\",\"age\":30}";
  let y=mt yaml.fromjson(j) {$ok:s s;$err:e ""};
  < 0
};
```

**Strings.** YAML reads back the same string. The JSON escapes are decoded,
and the text is written as a plain scalar when that reads back as itself, else
double-quoted with YAML's escapes; keys follow the same rule.

| JSON | YAML |
|------|------|
| `{"name":"Alice","note":"it's"}` | `name: Alice`, `note: it's` |
| `["\u00e9"]` | `- é` |
| `["line\nbreak"]` | `- "line\nbreak"` |
| `{"t":"true","n":"42","e":""}` | `t: "true"`, `"n": "42"`, `e: ""` |
| `{"k":"a: b","h":"#x"}` | `k: "a: b"`, `h: "#x"` |

Quoted are: the empty string; text that starts with a digit, a sign, a `.` or a
YAML indicator (so every number, date and time); text holding `: `, ` #` or a
character YAML does not take as it is (control characters, line separators, a
byte order mark); text with a space at either end or a `:` at the end; the
words `true`, `false`, `null`, `yes`, `no`, `on`, `off`, `y` and `n` in any
case, which YAML 1.1 reads as a bool or null; and a key holding any `:`.
`\u0000` and an unpaired surrogate keep their escape.

YAML allows a `key: value` key at most 1,024 characters, its quotes and escapes
included. A longer key is written as an explicit key, `? key` with `: value` on
the next line, which the accessors and `yaml.tojson` read too (127.706; until
then it was written on one line, which a YAML parser refuses). `yaml.enc`
cannot know that its result will be used as a key: write one longer than that
in the `? ` form yourself.

Until 127.640 the bytes between the quotes were copied as they were, so `"true"`
became a bool, an escape stayed as text, and a key holding `\"` lost the rest of the document.

**Output bound.** Every element is indented two columns per level of
nesting, so the YAML can be far longer than the JSON: a 60 KB array nested
256 deep around 30,000 one-byte elements would be 15.5 MB of YAML, and the
growth is linear in the input, so a 4 MiB request body would be about 1 GB.
`yaml.fromjson` therefore returns `$yamlerr.$toolarge` when the YAML would be
longer than **1 MiB + 64 bytes per byte of input**, and never longer than
**256 MiB** whatever the input. The length is measured before any output is
allocated, so an input past the bound costs no more memory than its own size.

**Depth limit.** JSON that nests more than **256** arrays or objects is
refused with `$yamlerr.$toolarge` as well (its message says the JSON nests
too deep). Every level counts, an empty innermost `[]` or `{}` included:
256 nested arrays convert whatever they hold, and 257 are refused. Either
way the call returns the error instead of a document: never a truncated or
partial one, since a cut YAML document would be a silent wrong answer.
Before 127.577 a document past the depth limit came back with its deeper
levels missing, and before 127.600 257 levels converted when the innermost
was empty.

The bound is far from ordinary data. Every JSON document in the toke
repositories, pretty-printed or minified, converts at about 2.1 bytes of YAML
per byte of JSON or less and nests at most 9 levels deep; minified arrays of
one-byte values convert at any size up to 63 levels deep; and any JSON
document whose YAML is under 1 MiB and nests at most 256 levels always
converts.

**Input.** The string must be one JSON value (RFC 8259), with optional
whitespace around it: an object, an array, a string, a number, `true`,
`false` or `null`. Anything else is `$yamlerr.$parse`, and no document is
returned: an element that is no JSON value (`[1@]`), an elided or missing
element or value (`[1,,2]`, `{"a":,"b":1}`), a trailing comma (`[1,2,]`), a
truncated literal (`[t`), bytes after the value (`{"a":1} x`), a raw
control character or an unknown escape in a string, a number such as `01`
or `1.`, and the empty string. The message says what is wrong and gives the
byte offset of the first byte that is not JSON, counted from 0:

```text
yaml.fromjson: not valid JSON: expected ',' or ']' at byte 2
```

for `[1@]`. Until 127.600 such an input converted as far as it could and
returned that text as `$ok` (`[1@]` gave `- 1` and a dangling `- `, and
`[1,,2]` an empty middle element), which a caller could not tell from a real
conversion. The input is checked before anything is converted, so the
check also decides the depth limit above; bytes of 0x80 and above are not
checked as UTF-8 and pass through.

An object with two members of the same name (`{"a":1,"a":2}`, or `"a"` and
`"\u0061"`) is `$yamlerr.$parse` too, with the byte offset of the second one: the
keys of a YAML mapping must be unique, so no YAML holds both (127.704; until then
the key was written twice, which a YAML parser refuses or reads as one value).

```toke
m=app;
i=io:std.io;
i=yaml:std.yaml;
f=demo():i64{
  let y=mt yaml.fromjson("[1,,2]") {$ok:s s;$err:e mt e {
    $parse:m m;
    $type:m m;
    $missing:m m;
    $toolarge:m m
  }};
  io.println(y);
  < 0
};
```

### yaml.tojson(y: $str): $str!$yamlerr

Converts YAML to the JSON it means, nested as deep as the YAML is, or returns
an error. It never guesses: what it does not read is `$yamlerr.$parse`, with the
reason and the byte offset, counted from 0.

```text
yaml.tojson: cannot read this YAML: anchors are not supported at byte 3
```

| YAML | JSON |
|------|------|
| `a:`, then `b: 1` indented under it, then `c: []` | `{"a":{"b":1},"c":[]}` |
| `a: 1 # note` | `{"a":1}` |
| `- a: 1`, then `b: x` under the `a` | `[{"a":1,"b":"x"}]` |
| `a: [1, "x, y", {b: c}]` | `{"a":[1,"x, y",{"b":"c"}]}` |

**Read.** Block mappings and sequences in any combination, `- a: 1` and
`- - 1` included, and a sequence at the same column as its key; an explicit key
(`? key`, then `: value` on the next line); flow collections, quoted and plain
scalars that end on the line they start on; comments; one `---` line before the
document and a `...` after it.

**Plain scalars** follow the YAML 1.2 core schema:

| Written plain | JSON |
|------|------|
| nothing, `~`, `null`, `Null`, `NULL` | `null` |
| `true`, `True`, `TRUE`, and `false` likewise | `true`, `false` |
| `12`, `+1`, `007`, `0x1F`, `0o17` | `12`, `1`, `7`, `31`, `15` |
| `1.5`, `.5`, `1.`, `1e5` | `1.5`, `0.5`, `1.0`, `1e5` |
| anything else: `yes`, `1.2.3`, `2001-12-14`, `1:30` | a string |

A quoted scalar is always a string, its escapes decoded. A key is always a
string, its text as written: `1: x` is `{"1":"x"}`.

**Refused** with `$parse`: anchors, aliases, tags, `<<` merge keys and
directives; block scalars (`|`, `>`); a scalar or a flow collection that goes
over several lines; a collection as a key, `[a: 1]`, and `{a}` or `{a:1}` (YAML
reads `a:1` as one word); a second document; a tab in the indentation; `.inf`
and `.nan`, which JSON cannot hold; two keys of one mapping with the same name,
which YAML does not allow (`a` twice) or JSON cannot tell apart (`1` and `"1"`); a `0x` or `0o` integer of more than 64
bits; control characters, text that is not UTF-8, and text with no document in
it. More than **256** nested collections is `$toolarge`, as in `yaml.fromjson`.

So `yaml.tojson` of `yaml.fromjson`'s output is the same document, whatever
its shape. Until 127.704 the function returned a plain `$str` and read lines, not
structure: `a:` over an indented `b: 1` gave `{"a":"","b":1}`, `[]` became the
string `"[]"`, and a comment became part of the value.

```toke
m=app;
i=io:std.io;
i=yaml:std.yaml;
f=demo():i64{
  let y="name: Alice\ntags:\n  - a\n  - b\n";
  let j=mt yaml.tojson(y) {$ok:s s;$err:e mt e {
    $parse:m m;
    $type:m m;
    $missing:m m;
    $toolarge:m m
  }};
  io.println(j);
  < 0
};
```

## Usage Examples

```toke
m=app;
i=yaml:std.yaml;
i=file:std.file;
i=log:std.log;

f=main():i64{
  let raw=mt file.read("config.yaml") {$ok:s s;$err:e ""};
  let config=mt yaml.dec(raw) {$ok:c c;$err:e yaml.empty()};
  let host=mt yaml.str(config;"host") {$ok:s s;$err:e "localhost"};
  let port=mt yaml.i64(config;"port") {$ok:n n;$err:e 8080};
  let debug=mt yaml.bool(config;"debug") {$ok:b b;$err:e false};
  log.info(host;@());
  let jsondata=mt yaml.tojson("key: value\ncount: 42\n") {$ok:s s;$err:e "{}"};
  log.info(jsondata;@());
  <0
};
```
