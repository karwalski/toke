---
title: std.yaml
slug: yaml
section: reference/stdlib
order: 41
---

**Status: Implemented** -- C runtime backing.

The `std.yaml` module provides functions for parsing and emitting YAML, one of toke's secondary serialization formats. It handles flat key-value mappings, simple sequences, and scalar types. YAML is particularly suited for nested configuration data where its indentation-based structure provides natural readability.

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
| $parse | $str | The input string is not valid YAML |
| $type | $str | The value exists but is not the expected type |
| $missing | $str | The requested key does not exist in the mapping |
| $toolarge | $str | `yaml.fromjson`: the YAML would exceed the output bound, or the JSON nests more than 256 levels deep (see below) |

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

Encodes a value as a YAML string, adding quotes if the value contains special characters (`:`, `#`, `[`, `]`, etc.).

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

Parses a YAML string into a `$yamlval` value. Returns `$yamlerr.$parse` if the input is empty or invalid.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let y=mt yaml.dec("name: Alice\nage: 30\n") {$ok:v v;$err:e yaml.empty()};
  < 0
};
```

### yaml.str(y: $yamlval; key: $str): $str!$yamlerr

Extracts a string value by key. Automatically strips surrounding quotes.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):i64{
  let name=mt yaml.str(y;"name") {$ok:s s;$err:e "unknown"};
  < 0
};
```

### yaml.i64(y: $yamlval; key: $str): i64!$yamlerr

Extracts a signed 64-bit integer by key.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):i64{
  let age=mt yaml.i64(y;"age") {$ok:n n;$err:e 0};
  < age
};
```

### yaml.f64(y: $yamlval; key: $str): f64!$yamlerr

Extracts a 64-bit float by key.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):f64{
  let pi=mt yaml.f64(y;"pi") {$ok:f f;$err:e 0.0};
  < pi
};
```

### yaml.bool(y: $yamlval; key: $str): bool!$yamlerr

Extracts a boolean by key. Accepts `true`/`false` and YAML-style `yes`/`no`.

```toke
m=app;
i=yaml:std.yaml;
f=demo(y:$yamlval):bool{
  let active=mt yaml.bool(y;"active") {$ok:b b;$err:e false};
  < active
};
```

### yaml.arr(y: $yamlval; key: $str): @($yamlval)!$yamlerr

Extracts a YAML sequence as an array of `$yamlval` values.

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
arrays block sequences, each level indented two columns further.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let j="{\"name\":\"Alice\",\"age\":30}";
  let y=mt yaml.fromjson(j) {$ok:s s;$err:e ""};
  < 0
};
```

**Output bound.** Every element is indented two columns per level of
nesting, so the YAML can be far longer than the JSON: a 60 KB array nested
256 deep around 30,000 one-byte elements would be 15.5 MB of YAML, and the
growth is linear in the input, so a 4 MiB request body would be about 1 GB.
`yaml.fromjson` therefore returns `$yamlerr.$toolarge` when the YAML would be
longer than **1 MiB + 64 bytes per byte of input**, and never longer than
**256 MiB** whatever the input. The length is measured before any output is
allocated, so an input past the bound costs no more memory than its own size.

**Depth limit.** A value inside more than **256** nested arrays or objects is
refused with `$yamlerr.$toolarge` as well (its message says the JSON nests
too deep). Either way the call returns the error instead of a document: never
a truncated or partial one, since a cut YAML document would be a silent wrong
answer. Before 127.577 a document past the depth limit came back with its
deeper levels missing.

The bound is far from ordinary data. Every JSON document in the toke
repositories, pretty-printed or minified, converts at about 2.1 bytes of YAML
per byte of JSON or less and nests at most 9 levels deep; minified arrays of
one-byte values convert at any size up to 63 levels deep; and any
document whose YAML is under 1 MiB and nests at most 256 levels always
converts.

A malformed element still ends the conversion with the document written
before it, as before.

### yaml.tojson(y: $str): $str

Converts YAML format back to JSON.

```toke
m=app;
i=yaml:std.yaml;
f=demo():i64{
  let y="name: Alice\nage: 30\n";
  let j=yaml.tojson(y);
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
  let jsondata=yaml.tojson("key: value\ncount: 42\n");
  log.info(jsondata;@());
  <0
};
```
