/* SPDX-License-Identifier: MIT */
#ifndef TK_STDLIB_TEMPLATE_H
#define TK_STDLIB_TEMPLATE_H

/*
 * template.h — C interface for the std.template standard library module.
 *
 * Provides {{IDENT}} slot-based string templating with optional HTML escaping.
 *
 * Type mappings:
 *   Str     = const char *  (null-terminated UTF-8)
 *
 * Implementation is self-contained (no external dependencies beyond libc).
 *
 * malloc is permitted; callers own returned strings.
 *
 * Story: 15.1.4
 */

#include <stdint.h>

/* Opaque compiled template handle. */
typedef struct TkTmpl TkTmpl;

/*
 * The records toke sees (135.30).  tkc reads `x.f` as 8-byte slot <index of
 * f in stdlib/template.tki>.  tpl.compile hands out a TkTmplRec {id; src}
 * (it handed out the compiled TkTmpl *, so `t.src` read its internals and
 * tpl.render then compiled that pointer AS SOURCE TEXT); tpl.render
 * compiles the record's src, so a `$tmpl{...}` literal renders too.
 * tpl.vars hands out a TkTmplVarsRec whose entries is the toke map (it
 * returned the map itself, so `v.entries` read the map's internals).
 * `make check-tki-layout` keeps both in step with the .tki.
 */
/* tki-record: template.tmpl */
typedef struct {
    int64_t     id;         /* u64, 1-based, unique per process */
    const char *src;        /* the template source, as compiled */
} TkTmplRec;

/* tki-record: template.tmplvars */
typedef struct {
    int64_t     entries;    /* [str:str]: a toke map handle */
} TkTmplVarsRec;

/* A single key/value variable binding. */
typedef struct {
    const char *key;
    const char *value;
} TkTmplVar;

/* tmpl_compile — parse source for {{IDENT}} slots and return a compiled
 * template handle.  Returns NULL on allocation failure.
 * Caller must free with tmpl_free(). */
TkTmpl     *tmpl_compile(const char *source);

/* 127.579: why a render returned NULL.  A render's output may be at most
 * 1 MiB + 64 bytes per byte of input (the template, the registered partials,
 * and every var's key and value), and never more than 256 MiB; its steps
 * (nodes rendered and {{#each}} items visited) are held to the same number.
 * Past either every render function returns NULL -- never a truncated
 * result -- and the _st forms say TMPL_ST_TOOLARGE. */
typedef enum {
    TMPL_ST_OK       = 0,
    TMPL_ST_FAILED   = 1,   /* missing/uncompilable template, unreadable
                             * file, render depth, allocation failure */
    TMPL_ST_TOOLARGE = 2    /* past the bound above */
} TkTmplStatus;

/* tmpl_free — release all resources owned by a compiled template. */
void        tmpl_free(TkTmpl *t);

/* tmpl_render — render template t substituting {{name}} with the matching
 * value from vars[0..nvar-1].  Missing keys are replaced with "".
 * Returns a sealed string (127.295, runtime-abi §3.1): a toke string, which a
 * C caller reads but must never free, write or realloc (free() aborts). */
const char *tmpl_render(TkTmpl *t, const TkTmplVar *vars, uint64_t nvar);

/* tmpl_renderhtml — same as tmpl_render but escapes each variable value for
 * the HTML context its slot lands in (text, attribute, URL, JavaScript, CSS,
 * tag/attribute name -- 121.37; see "Contextual auto-escaping" in
 * template.c).  {{key|raw}} values and literal text are NOT escaped.
 * tpl.render, tpl.renderfile and tmpl_renderpage all render with this
 * escaping.
 * Returns a sealed string (127.295, runtime-abi §3.1): a toke string, which a
 * C caller reads but must never free, write or realloc (free() aborts). */
const char *tmpl_renderhtml(TkTmpl *t, const TkTmplVar *vars, uint64_t nvar);
/* tmpl_renderhtml, and *st (when not NULL) says why a NULL came back. */
const char *tmpl_renderhtml_st(TkTmpl *t, const TkTmplVar *vars, uint64_t nvar,
                               TkTmplStatus *st);

/* tmpl_escape — HTML-escape a string:
 *   & -> &amp;   < -> &lt;   > -> &gt;   " -> &quot;   ' -> &#39;
 * Returns a sealed string (127.295, runtime-abi §3.1): a toke string, which a
 * C caller reads but must never free, write or realloc (free() aborts). */
const char *tmpl_escape(const char *s);

/* tmpl_vars — construct a TkTmplVar array from parallel key/value arrays.
 * nvar is the number of entries.  The returned array is heap-allocated;
 * caller owns it and must free() it.  The key/value pointers are borrowed
 * from the caller's arrays and must remain valid while the result is in use.
 * Returns NULL on allocation failure. */
TkTmplVar  *tmpl_vars(const char *const *keys, const char *const *values,
                       uint64_t nvar);

/* tmpl_html — construct an HTML element string.
 * tag is the element name (e.g. "div").
 * attr_keys/attr_values are parallel arrays of attribute name/value pairs
 * with nattr entries.  children is an array of nchild already-rendered
 * child strings that are concatenated inside the element.
 * Returns a sealed string (127.295, runtime-abi §3.1): a toke string, which a
 * C caller reads but must never free, write or realloc (free() aborts).
 * Returns NULL on allocation failure. */
const char *tmpl_html(const char *tag,
                      const char *const *attr_keys,
                      const char *const *attr_values,
                      uint64_t nattr,
                      const char *const *children,
                      uint64_t nchild);

/* tmpl_renderfile — load a template from the file at path, compile it,
 * render with the given variable bindings, and return the result.
 * Returns a sealed string (127.295, runtime-abi §3.1): a toke string, which a
 * C caller reads but must never free, write or realloc (free() aborts).
 * Returns NULL if the file cannot be read or compilation/rendering fails. */
const char *tmpl_renderfile(const char *path, const TkTmplVar *vars,
                            uint64_t nvar);
/* tmpl_renderfile, and *st (when not NULL) says why a NULL came back. */
const char *tmpl_renderfile_st(const char *path, const TkTmplVar *vars,
                               uint64_t nvar, TkTmplStatus *st);

/* -----------------------------------------------------------------------
 * Partials — Story 33.1.2
 * ----------------------------------------------------------------------- */

/* tmpl_register_partial — compile source and store it in the global partial
 * registry under name.  A subsequent call with the same name replaces the
 * previous entry.  At most 64 partials may be registered. */
void tmpl_register_partial(const char *name, const char *source);

/* -----------------------------------------------------------------------
 * Helpers — Story 33.1.2
 * ----------------------------------------------------------------------- */

/* Helper function type: receives a variable value string and returns a
 * transformed string.  The returned pointer must remain valid until the
 * render call that produced it completes; returning a heap-allocated string
 * is the safe choice.  Returning the same pointer (no transform) is also
 * valid.  A result that differs from value is free()d by the engine, so it
 * must be malloc'd -- never a sealed string such as tmpl_escape's (127.295). */
typedef const char *(*TkTmplHelperFn)(const char *value);

/* tmpl_register_helper — register a helper function under name.
 * A subsequent call with the same name replaces the previous entry.
 * At most 64 helpers may be registered. */
void tmpl_register_helper(const char *name, TkTmplHelperFn fn);

/* -----------------------------------------------------------------------
 * Page rendering with layout/block/yield — Story 95.2
 *
 * Processes {! !} directives used in .tkt page templates:
 *   {! layout("name") !}     — inherit from templates/name.tkt
 *   {! block("name") !}...{! end !} — define a named content block
 *   {! yield("name") !}      — placeholder in layout for named block
 *
 * tmpl_renderpage reads a page file, extracts layout and block directives,
 * loads the layout from templates_dir, substitutes yield placeholders with
 * block content, then performs {{var}} rendering on the result.
 *
 * Returns a malloc'd string on success; the caller owns it and frees it
 * (NOT sealed, 127.295: tk_page_dispatch renders one per request and frees
 * it, and a sealed string is never freed).  Returns NULL on failure.
 * ----------------------------------------------------------------------- */
const char *tmpl_renderpage(const char *page_path, const char *templates_dir,
                            const TkTmplVar *vars, uint64_t nvar);

/* tmpl_set_page_path_check — 138.19 (round 3): tmpl_renderpage reads the
 * page and its layout only when ok(path) returns nonzero (NULL: no check).
 * http.servepages installs the fs.read scope check here. */
void tmpl_set_page_path_check(int (*ok)(const char *path));

/* .tki compatibility aliases (tpl.* → tpl_*) */
#define tpl_compile            tmpl_compile
#define tpl_free               tmpl_free
#define tpl_render             tmpl_render
#define tpl_renderhtml         tmpl_renderhtml
#define tpl_vars               tmpl_vars
#define tpl_html               tmpl_html
#define tpl_escape             tmpl_escape
#define tpl_renderfile         tmpl_renderfile
#define tpl_register_partial   tmpl_register_partial
#define tpl_register_helper    tmpl_register_helper

#endif /* TK_STDLIB_TEMPLATE_H */
