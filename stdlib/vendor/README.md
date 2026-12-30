# Vendored third-party sources

These sources are **tracked in this repository on purpose**. They are not
submodules and there is no fetch step: a plain `git clone` of toke must be able
to build a program that imports `std.toml`, `std.md` or `std.zip` with no extra
command.

## Why they are tracked in-tree

`tkc --out` does not link against a prebuilt library. It passes these `.c` files
straight to `clang` on every compile of a program that imports the corresponding
module (see `append_vendor_sources()` in `src/stdlib_deps.c` and
`find_stdlib_sources()` in `src/llvm.c`). So the sources must be present in
*every* checkout, unconditionally, at a path relative to the stdlib directory.

Two alternatives were considered and rejected for story 127.85:

- **Git submodules.** `git clone` without `--recursive` produces empty
  directories and reintroduces exactly the failure this replaces, silently. It
  also cannot reproduce the tree: `src/cmark_export.h` and `src/cmark_version.h`
  below are written by this project to replace CMake-generated files that
  upstream does not ship, so a bare submodule pin would need a patch step on top.
- **A build step that downloads them.** That puts a network fetch between a
  clone and a working compiler, breaks offline and sandboxed builds, and is a
  step that can be skipped — the same failure mode again, one level removed.

The cost is repository size and slightly more friction when updating upstream.
The tracked set is ~1.2 MB across 43 files (build inputs and licences only —
upstream tests, docs, benchmarks and build systems are ignored), which is a
price worth paying to make `git clone && make` sufficient.

## What is here

| Directory | Upstream | Pinned commit | Backs |
|---|---|---|---|
| `cmark/` | https://github.com/commonmark/cmark | `64efa3b3b3d35f2ffb604b57a8a9c89047cb420b` (2026-03-01, version 0.31.2) | `src/stdlib/md.c` → `std.md` |
| `tomlc17/` | https://github.com/cktan/tomlc17 | `bfc5b9cd953daa07d095dc7e893954b2115ee8e0` (tag `R261116`, 2026-11-16) | `src/stdlib/toml.c` → `std.toml` |
| `miniz/` | https://github.com/richgel999/miniz | `77d0dce8627735138c51770d1799a1ef48f2117d` (tag `3.1.2`, 2026-07-01) | `src/stdlib/zip.c` → `std.zip` |

Licences: cmark is BSD-2-Clause (`cmark/COPYING`), tomlc17 is MIT
(`tomlc17/LICENSE`), miniz is MIT (`miniz/LICENSE`). All three are reproduced
verbatim and tracked.

> **miniz is MIT, not public domain.** The original miniz 1.x releases were
> dedicated to the public domain (Unlicense), and the vendored files still say
> so: the banner at the top of `miniz.h` reads "public domain" and `miniz.c`
> still ends with the Unlicense text. But upstream has shipped an MIT
> `LICENSE` since 2.0.0 (verified at tags 2.0.0, 2.1.0 and 2.2.0 as well as
> the 3.1.2 pinned here), naming RAD Game Tools, Valve Software, Rich
> Geldreich and Tenacious Software. Attribution is therefore required:
> `miniz/LICENSE` is tracked and the top-level `NOTICE` carries it alongside
> cmark and tomlc17 (story 132.35).

Tracked files, and only these (enforced by the whitelist block in the top-level
`.gitignore`):

- `cmark/COPYING`, `cmark/src/*.c`, `cmark/src/*.h`, `cmark/src/*.inc` —
  excluding `cmark/src/main.c`, which defines its own `main()` and is filtered
  out of the build.
- `tomlc17/LICENSE`, `tomlc17/tomlc17.c`, `tomlc17/tomlc17.h` — unmodified.
  sha256: `tomlc17.c` `41cedef3c1214a5bbfac750bd2017ac7ba2952429b436af50f2582decf6e29cf`,
  `tomlc17.h` `29c0909092f4b23c7edce705167064f4a90548db5334b4aa2cd95d7ad801adb9`,
  `LICENSE` `f949d0976f85076c96fc5122f0632b5a1b806d8b2badbe968c42c97230e6e79e`.
- `miniz/LICENSE`, `miniz/miniz.c`, `miniz/miniz.h` — the **amalgamated**
  release artefact, not the split sources in the upstream repository tree (see
  the miniz note under *Updating* below), unmodified.
  sha256: `miniz.c` `e2c1aeb66eef9191d8c3feb164db2def2335a61d039bf04ed849f6b042433b30`,
  `miniz.h` `b53b62ed122e559b8f679e3cb787a0b0035fe87a58f909da0e44931678f4e85f`.

### How each one reaches the compiler

`cmark` and `tomlc17` are handed to `clang` as **separate source files**, listed
by `append_vendor_sources()` in `src/stdlib_deps.c` and by
`find_stdlib_sources()` in `src/llvm.c`. cmark also needs the `-I` flag from
`find_stdlib_vendor_includes()`; tomlc17 finds its header beside its source and
`src/stdlib/toml.c` includes that header by relative path, so it needs none.

`miniz` is **`#include`d by `src/stdlib/zip.c`** into that one translation unit,
and is therefore *not* listed as a separate source. The reason is configuration,
not taste: miniz needs four compile-time switches
(`MINIZ_NO_STDIO`, `MINIZ_NO_TIME`, `MINIZ_NO_DEFLATE_APIS`,
`MINIZ_NO_ZLIB_COMPATIBLE_NAMES`) and there is no single place to put them —
`tkc --out` assembles cflags in `src/llvm.c`, while `stdlib_deps.c` contributes
only *linker* flags, and the `link_all` fallback path ignores per-module flags
altogether. A `-D` that is set on one path and missing on another is an ODR
hazard that surfaces as an unreadable link error. Putting the switches at the
top of `zip.c` makes every build path identical and needs no `-I` either.
`MINIZ_NO_ZLIB_COMPATIBLE_NAMES` in particular is load-bearing: without it miniz
defines `compress`, `uncompress`, `crc32`, `adler32` and `ZLIB_VERSION` at file
scope, and toke links `-lz`.

The probe in `append_vendor_sources()` still covers miniz even though it appends
nothing, so a checkout missing `stdlib/vendor/miniz` is named rather than
failing as a clang "file not found" inside E9003.

### Local modifications

The `.c` sources are **unmodified upstream**. The only additions are two headers
in `cmark/src/` that stand in for files CMake would otherwise generate, so that
cmark can be compiled by a plain `clang` invocation with no CMake run:

- `cmark_export.h` — replaces CMake `GenerateExportHeader` output. Defines
  `CMARK_EXPORT` / `CMARK_DEPRECATED` as empty; no shared-library visibility
  annotations are needed for static linking.
- `cmark_version.h` — replaces the file CMake generates from
  `cmark_version.h.in`. **Must be updated by hand when cmark is updated.**

## Updating a vendored dependency

1. Clone upstream somewhere outside this repository and check out the commit or
   tag you want:
   `git clone https://github.com/commonmark/cmark /tmp/cmark && git -C /tmp/cmark checkout <ref>`
2. Copy only the tracked paths over the existing directory, e.g. for cmark:
   `cp /tmp/cmark/COPYING stdlib/vendor/cmark/` and
   `cp /tmp/cmark/src/*.c /tmp/cmark/src/*.h /tmp/cmark/src/*.inc stdlib/vendor/cmark/src/`
   Untracked upstream extras that land alongside are harmless — `.gitignore`
   keeps them out of the commit.
2a. **miniz only:** do *not* copy from the repository tree. Upstream keeps miniz
   split across `miniz.c`, `miniz_tdef.c`, `miniz_tinfl.c`, `miniz_zip.c` and
   their headers, and amalgamates them into the single `miniz.c` / `miniz.h`
   pair as part of cutting a release. Take those two files from the release
   asset for the tag you are pinning:
   `curl -L -o /tmp/miniz.zip https://github.com/richgel999/miniz/releases/download/<tag>/miniz-<tag>.zip`
   then copy `miniz.c`, `miniz.h` and `LICENSE` into `stdlib/vendor/miniz/`.
   Record the commit the tag points at (`gh api repos/richgel999/miniz/git/ref/tags/<tag>`)
   in the table above, since the release asset itself is not in the tree.
   Then `make fuzz-smoke test-stdlib-zip`, and read the upstream reports that
   are still open: a release does not mean there are none.
2b. **tomlc17 only:** choose the tag by its date, not its name (`R20260515` is
   older than `R261116`), and read the commits since the pinned one. Its limits
   (16384 entries per array and table, 10 key parts, 30 levels) and the texts
   of its messages are repeated in `src/stdlib/toml.c` and
   `docs/stdlib/toml.md`; `test/conform/C2781` fails if they moved.
3. **cmark only:** re-apply the two generated headers. `cp` in step 2 will not
   overwrite `cmark_export.h` (upstream has no such file), but
   `cmark_version.h` must be edited by hand to match the new version, and
   `cmark_version.h.in` must not be copied over it.
4. If upstream added, removed or renamed a `.c` file, update the three places
   that enumerate them: `CMARK_SRCS` in the top-level `Makefile`, and the
   `cmark_files[]` arrays in `src/stdlib_deps.c` and `src/llvm.c`. The Makefile
   globs, but the two C arrays are explicit lists.
5. `make clean && make && make test-stdlib-md test-stdlib-toml test-stdlib-zip`.
6. Update the pinned commit in the table above, then
   `git add stdlib/vendor && git status` — confirm the file list matches the
   tracked set above and contains no test suites or build systems.
7. Verify from a fresh clone, not from your working tree:
   `git clone . /tmp/toke-check && cd /tmp/toke-check && make && ./tkc some-toml-program.tk --out /tmp/x`.

## If these sources go missing

The build fails early and by name rather than as an opaque `clang` error:
`make` runs a `vendor-check` preflight, and `tkc --out` checks for the file
before invoking clang. Both name the missing dependency and point here. See
story 127.85.

## Libraries considered and rejected for vendoring

Read this before proposing a new vendored dependency. The governing constraint is
**[ADR-0015](../../docs/decisions/ADR-0015.md) — the toke toolchain is C99 only**:
`CFLAGS` is `-std=c99`, there is no `CXX` and no C++ link step, and every tracked
source in the build is C. **A C++ library cannot be vendored here**, because doing so
would add a C++ toolchain requirement to every build of toke on every platform,
permanently — for every user, including those who never use the capability.

That is a rejection of *vendoring*, not of the capability. ADR-0015 names the routes
that remain open: a **C shim** around an out-of-tree C++ library, a **separate
optional component** outside the default build, or a **platform binding** to an API
the OS already exposes through C.

| Library | For | Rejected because | Where the capability goes instead |
|---|---|---|---|
| **Tesseract** | OCR | **C++** (ADR-0015) — decisive. Plus: needs **Leptonica**, so it is two large dependencies, not one; ships **language model files of tens of megabytes each** that must be located, versioned and distributed; and its accuracy is highly sensitive to image preprocessing. | **135.6** platform OCR binding; **135.8** standalone `toke-ocr` repository |
| **pdfium** | PDF text extraction | **C++** (ADR-0015). Also very large, and carries its own build system. | **135.3** — route chosen there, from the options ADR-0015 leaves open |
| **podofo** | PDF text extraction | **C++** (ADR-0015). | **135.3**, as above |

### Tesseract (story 135.7) — the long form

Recorded explicitly so it is not re-proposed.

**The decisive reason is that Tesseract is C++ and toke is C99 with zero C++ files.**
Vendoring it is not a dependency choice, it is an architectural decision about what
toke *is* — and it should not be made in order to read a bank statement. That alone
settles it under ADR-0015; the reasons below are supporting, and none of them would
be sufficient on its own.

- **It is two dependencies, not one.** Tesseract requires **Leptonica** for image
  handling. Both are substantial C++ codebases with their own build systems.
- **It ships model files.** Tesseract needs trained data of **tens of megabytes per
  language**, which must be located at runtime, versioned against the library, and
  distributed somehow. Vendoring the code does not vendor the models, so the
  distribution problem survives the vendoring.
- **It does not remove the pipeline work.** Tesseract's accuracy depends heavily on
  preprocessing — deskew, denoise, binarisation, DPI normalisation. Vendoring it
  removes the *classifier* but **not** the pipeline that 135.5 and 135.8 have to
  build regardless. The saving is smaller than it first appears.

**This is a routing decision, not a refusal.** OCR is still wanted. It arrives by two
routes that cost the build nothing:

- **135.6 — platform OCR binding.** Use the OCR the operating system already provides
  through its C interface (Vision on macOS, and the per-platform equivalent
  elsewhere). No dependency, no models to ship, and generally better accuracy than a
  default-configured Tesseract.
- **135.8 — standalone `toke-ocr`.** A separate repository and binary, invoked as a
  subprocess, for platforms and cases the platform binding does not cover. It may use
  whatever implementation suits it — **including Tesseract** — precisely because it is
  outside the toke build. Nothing in this rejection prevents `toke-ocr` from linking
  Tesseract; the constraint is on the toke toolchain, not on separate components.

Reopening this requires amending ADR-0015 first.
