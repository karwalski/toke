/*
 * typeid.c -- module-plus-name identity for named types (127.714; typeid.h
 * says what an identity is and why it exists).
 *
 * The table is per module compiled (tid_begin); the module numbers are for
 * the life of the process, so an identity means the same type in every pass.
 */
#include "typeid.h"
#include "stdlib/tk_c99_string.h"
#include "tki_scan.h"
#include "diag.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ── Modules ───────────────────────────────────────────────────────── */

static char **s_mods;
static int    s_mod_n, s_mod_cap;

static void *tid_grow(void *v, int *cap, int n, size_t esz) {
    if (n < *cap) return v;
    int nc = *cap ? *cap * 2 : 16;
    void *nv = realloc(v, (size_t)nc * esz);
    if (!nv) {   /* the compiler cannot continue without its type table */
        fputs("tkc: out of memory in the type table\n", stderr);
        exit(3);
    }
    *cap = nc;
    return nv;
}
static char *tid_dup(const char *s, size_t n) {
    char *p = (char *)malloc(n + 1);
    if (!p) {
        fputs("tkc: out of memory in the type table\n", stderr);
        exit(3);
    }
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}
static int mod_id(const char *path) {
    for (int i = 0; i < s_mod_n; i++)
        if (!strcmp(s_mods[i], path)) return i;
    s_mods = (char **)tid_grow(s_mods, &s_mod_cap, s_mod_n, sizeof *s_mods);
    s_mods[s_mod_n] = tid_dup(path, strlen(path));
    return s_mod_n++;
}
static int mod_is_std(int m) { return m >= 0 && !strncmp(s_mods[m], "std.", 4); }

/* ── The table ─────────────────────────────────────────────────────── */

enum { MOD_LOCAL = -1, MOD_NONE = -2 };

typedef struct {      /* module `mod` declares, or `via` mentions, `name` */
    char *name;
    int   mod;        /* the declaring module, or MOD_LOCAL */
    int   via;        /* a mention: the interface that spells it; else MOD_NONE */
    int   direct;     /* declared by a module this one imports by alias */
    char *layout;     /* declaration: its "fields" text without whitespace */
} TidEnt;
typedef struct { char *alias; int mod; int from; } TidAlias; /* from: MOD_LOCAL or the interface's module */
typedef struct { int mod; char *buf; } TidFace;

static TidEnt   *s_ent;  static int s_ent_n, s_ent_cap;
static TidAlias *s_ali;  static int s_ali_n, s_ali_cap;
static TidFace  *s_face; static int s_face_n, s_face_cap;
static int       s_clash;    /* some name has more than one declaring module */
static int       s_settled;

void tid_begin(void) {
    for (int i = 0; i < s_ent_n; i++) { free(s_ent[i].name); free(s_ent[i].layout); }
    for (int i = 0; i < s_ali_n; i++) free(s_ali[i].alias);
    for (int i = 0; i < s_face_n; i++) free(s_face[i].buf);
    s_ent_n = s_ali_n = s_face_n = 0;
    s_clash = s_settled = 0;
    diag_set_show(tid_display);
}

static int name_eq(const char *a, const char *b, int blen) {
    return (int)strlen(a) == blen && memcmp(a, b, (size_t)blen) == 0;
}
static const TidEnt *decl_of(int mod, const char *nm, int len) {
    for (int i = 0; i < s_ent_n; i++)
        if (s_ent[i].via == MOD_NONE && s_ent[i].mod == mod && name_eq(s_ent[i].name, nm, len))
            return &s_ent[i];
    return NULL;
}
static void ent_add(const char *nm, int len, int mod, int via, int direct, char *layout) {
    s_ent = (TidEnt *)tid_grow(s_ent, &s_ent_cap, s_ent_n, sizeof *s_ent);
    TidEnt e = { tid_dup(nm, (size_t)len), mod, via, direct, layout };
    s_ent[s_ent_n++] = e;
}
void tid_declare_local(const char *name, int len) {
    if (len > 0 && !decl_of(MOD_LOCAL, name, len))
        ent_add(name, len, MOD_LOCAL, MOD_NONE, 0, NULL);
}

static void alias_add(int from, const char *alias, int mod) {
    s_ali = (TidAlias *)tid_grow(s_ali, &s_ali_cap, s_ali_n, sizeof *s_ali);
    TidAlias a = { tid_dup(alias, strlen(alias)), mod, from };
    s_ali[s_ali_n++] = a;
}
static int alias_mod(int from, const char *alias, int len) {
    for (int i = 0; i < s_ali_n; i++)
        if (s_ali[i].from == from && name_eq(s_ali[i].alias, alias, len)) return s_ali[i].mod;
    return MOD_NONE;
}

/* The module an interface text states, else the path it was imported by. */
static int face_mod(const char *path, const char *buf) {
    char m[256];
    const char *end = buf + strlen(buf), *top = strchr(buf, '{');
    if (top && tki_str_value(tki_obj_key(top, end, "module"), end, m, (int)sizeof m) && m[0])
        return mod_id(m);
    return mod_id(path ? path : "?");
}

/* The layout text of a type record, for comparing two std declarations. */
static char *layout_text(const char *rec, const char *end) {
    const char *f = tki_obj_key(rec, end, "fields");
    const char *fe = f ? tki_scan_value(f, end) : NULL;
    if (!fe) return tid_dup("", 0);
    char *o = tid_dup(f, (size_t)(fe - f));
    size_t w = 0;
    for (size_t i = 0; o[i]; i++)
        if (o[i] != ' ' && o[i] != '\n' && o[i] != '\t' && o[i] != '\r') o[w++] = o[i];
    o[w] = '\0';
    return o;
}

/* An interface's "imports": objects {alias, module}, or bare module paths
 * whose alias is their last segment (std.auth, std.encrypt). */
static void face_imports(int mod, const char *buf) {
    const char *end = buf + strlen(buf), *top = strchr(buf, '{');
    const char *im = top ? tki_obj_key(top, end, "imports") : NULL;
    const char *ime = im && *im == '[' ? tki_scan_value(im, end) : NULL;
    if (!ime) return;
    for (const char *p = im + 1; p < ime; ) {
        if (*p != '{' && *p != '"') { p++; continue; }
        const char *e = tki_scan_value(p, ime);
        if (!e) return;
        char al[128] = "", md[256] = "";
        if (*p == '{') {
            (void)tki_str_value(tki_obj_key(p, e, "alias"), e, al, (int)sizeof al);
            (void)tki_str_value(tki_obj_key(p, e, "module"), e, md, (int)sizeof md);
        } else (void)tki_str_value(p, e, md, (int)sizeof md);
        if (!al[0]) {
            const char *dot = strrchr(md, '.');
            snprintf(al, sizeof al, "%.127s", dot ? dot + 1 : md);
        }
        if (md[0]) alias_add(mod, al, mod_id(md));
        p = e;
    }
}

void tid_add_interface(const char *alias, const char *path, const char *buf) {
    if (!buf) return;
    int m = face_mod(path, buf);
    if (alias) alias_add(MOD_LOCAL, alias, m);
    for (int i = 0; i < s_face_n; i++)
        if (s_face[i].mod == m) return;   /* imported twice: one module */
    s_face = (TidFace *)tid_grow(s_face, &s_face_cap, s_face_n, sizeof *s_face);
    TidFace f = { m, tid_dup(buf, strlen(buf)) };
    s_face[s_face_n++] = f;
    face_imports(m, buf);
    const char *cur = NULL, *rec, *rend; char kind[32], nm[128];
    while (tki_next_record(buf, &cur, &rec, &rend, kind, (int)sizeof kind)) {
        if (strcmp(kind, "type") != 0
            || !tki_str_value(tki_obj_key(rec, rend, "name"), rend, nm, (int)sizeof nm)
            || !nm[0]) continue;
        int len = (int)strlen(nm);
        if (decl_of(m, nm, len)) continue;
        char *lay = layout_text(rec, rend);
        /* The standard library is one namespace of modules written together:
         * a name two of them declare with the same fields (std.str's and
         * std.encoding's encodingerr) is one type, stated twice. */
        int owner = m;
        if (mod_is_std(m))
            for (int i = 0; i < s_ent_n; i++)
                if (s_ent[i].via == MOD_NONE && s_ent[i].layout && mod_is_std(s_ent[i].mod)
                    && name_eq(s_ent[i].name, nm, len) && !strcmp(s_ent[i].layout, lay)) {
                    owner = s_ent[i].mod;
                    if (alias) s_ent[i].direct = 1;
                    break;
                }
        if (owner != m) ent_add(nm, len, owner, m, 0, lay);
        else            ent_add(nm, len, m, MOD_NONE, alias != NULL, lay);
    }
}

/* The declaring module `via`'s interface means by `nm`, when settled. */
static int mention_of(int via, const char *nm, int len) {
    for (int i = 0; i < s_ent_n; i++)
        if (s_ent[i].via == via && name_eq(s_ent[i].name, nm, len)) return s_ent[i].mod;
    return MOD_NONE;
}

/* The declaring module of `[alias.]nm` written in module m's interface. */
static int ref_owner(int m, const char *al, int allen, const char *nm, int len) {
    if (al) {
        int a = alias_mod(m, al, allen);
        if (a != MOD_NONE) {
            int o = mention_of(a, nm, len);
            return o != MOD_NONE ? o : a;
        }
    }
    if (decl_of(m, nm, len)) return m;
    int o = mention_of(m, nm, len);
    if (o != MOD_NONE) return o;
    /* Not m's own: an interface that does not say whose it is (written before
     * 127.714, or by hand).  One of its imports, else the only declaration in
     * reach; a std interface never means a user type.  With several answers it
     * stays m's own, a type with no layout, rather than a guess. */
    for (int i = 0; i < s_ali_n; i++)
        if (s_ali[i].from == m && decl_of(s_ali[i].mod, nm, len)) return s_ali[i].mod;
    int found = MOD_NONE, n = 0;
    for (int i = 0; i < s_ent_n; i++) {
        const TidEnt *e = &s_ent[i];
        if (e->via != MOD_NONE || !name_eq(e->name, nm, len)) continue;
        if (mod_is_std(m) ? !mod_is_std(e->mod) : (e->mod != MOD_LOCAL && !e->direct)) continue;
        found = e->mod; n++;
    }
    return n == 1 && found != MOD_LOCAL ? found : m;
}

/* The identity of module `o`'s type `nm`. */
static void ident_out(int o, const char *nm, int len, char *out, size_t sz) {
    int others = 0, directs = 0, o_direct = 0, local = 0;
    if (s_clash && o != MOD_LOCAL)
        for (int i = 0; i < s_ent_n; i++) {
            const TidEnt *e = &s_ent[i];
            if (!name_eq(e->name, nm, len)) continue;
            if (e->mod == MOD_LOCAL) local = 1;
            else if (e->mod != o) others = 1;
            if (e->direct) { directs++; if (e->mod == o) o_direct = 1; }
        }
    if (local || (others && !(o_direct && directs == 1)))
        snprintf(out, sz, "%.*s%c%d", len, nm, TID_SEP, o);
    else
        snprintf(out, sz, "%.*s", len, nm);
}

/* ── Type spellings ────────────────────────────────────────────────── */

static int id_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static int id_char(char c)  { return id_start(c) || (c >= '0' && c <= '9'); }

static int scalar_name(const char *s, int len) {
    static const char *const k[] = { "i8","i16","i32","i64","u8","u16","u32","u64",
        "f32","f64","bool","str","void","byte","Byte","none","sc" };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (name_eq(k[i], s, len)) return 1;
    return 0;
}

typedef struct { char *p; size_t n, cap; } TidOut;
static void out_put(TidOut *o, const char *s, size_t n) {
    if (!o->p || o->n + n + 1 > o->cap) {
        size_t nc = (o->n + n + 1) * 2;
        char *np = (char *)realloc(o->p, nc);
        if (!np) {
            fputs("tkc: out of memory in the type table\n", stderr);
            exit(3);
        }
        o->p = np; o->cap = nc;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = '\0';
}

/* Copy the spelling [s, e) of module m's interface to `o`, each type name by
 * its identity.  With o NULL, record the names it mentions instead. */
static void spell_walk(int m, const char *s, const char *e, TidOut *o) {
    while (s < e) {
        if (!id_start(*s)) { if (o) out_put(o, s, 1); s++; continue; }
        const char *a = s, *al = NULL; int allen = 0;
        while (s < e && id_char(*s)) s++;
        const char *nm = a; int len = (int)(s - a);
        if (s + 1 < e && *s == '.' && (id_start(s[1]) || (s[1] == '$' && s + 2 < e && id_start(s[2])))) {
            al = a; allen = len;
            nm = s + 1 + (s[1] == '$');
            s = nm;
            while (s < e && id_char(*s)) s++;
            len = (int)(s - nm);
        }
        if (!al && scalar_name(nm, len)) { if (o) out_put(o, a, (size_t)(s - a)); continue; }
        int own = ref_owner(m, al, allen, nm, len);
        if (!o) {
            if (own != m && mention_of(m, nm, len) == MOD_NONE)
                ent_add(nm, len, own, m, 0, NULL);
            continue;
        }
        char id[TID_NAME_SZ];
        ident_out(own, nm, len, id, sizeof id);
        /* A std interface keeps its own `llm.llmerr` while that name is
         * unique: its readers know the spelling (127.588, 127.631). */
        if (al && mod_is_std(m) && !strchr(id, TID_SEP)) out_put(o, a, (size_t)(s - a));
        else out_put(o, id, strlen(id));
    }
}

/* Copy (or, with o NULL, scan) one record, its type spellings by identity. */
static void value_walk(int m, const char *p, const char *e, TidOut *o, int spelled) {
    /* p is at a JSON value.  `spelled`: its strings are type spellings. */
    if (p >= e) return;
    if (*p == '"') {
        const char *q = tki_str_close(p, e);
        if (!q || !spelled) { if (o) out_put(o, p, (size_t)(e - p)); return; }
        if (o) out_put(o, "\"", 1);
        spell_walk(m, p + 1, q, o);
        if (o) out_put(o, q, (size_t)(e - q));
        return;
    }
    if (*p == '[') {
        const char *c = p;
        while (c < e) {
            if (*c != '"' && *c != '{') { if (o) out_put(o, c, 1); c++; continue; }
            const char *ve = tki_scan_value(c, e);
            if (!ve) { if (o) out_put(o, c, (size_t)(e - c)); return; }
            value_walk(m, c, ve, o, spelled);
            c = ve;
        }
        return;
    }
    if (*p != '{') { if (o) out_put(o, p, (size_t)(e - p)); return; }
    const char *c = p;
    while (c < e) {
        if (*c != '"') { if (o) out_put(o, c, 1); c++; continue; }
        const char *kq = tki_str_close(c, e);
        const char *v = kq ? kq + 1 : NULL;
        while (v && v < e && (*v == ' ' || *v == '\t' || *v == '\n' || *v == '\r' || *v == ':')) v++;
        const char *ve = v ? tki_scan_value(v, e) : NULL;
        if (!ve) { if (o) out_put(o, c, (size_t)(e - c)); return; }
        if (o) out_put(o, c, (size_t)(v - c));
        int kl = (int)(kq - c - 1);
        int sp = name_eq("type", c + 1, kl) || name_eq("return", c + 1, kl) ||
                 name_eq("error", c + 1, kl) || name_eq("params", c + 1, kl) ||
                 name_eq("fields", c + 1, kl);
        /* params and fields hold spellings, or objects whose own "type" is
         * one; a string elsewhere in such an object is not. */
        value_walk(m, v, ve, o, *v == '"' ? sp && !name_eq("fields", c + 1, kl)
                                          : name_eq("params", c + 1, kl));
        c = ve;
    }
}

void tid_settle(void) {
    for (int i = 0; i < s_face_n; i++) {
        const char *cur = NULL, *rec, *rend; char kind[32];
        while (tki_next_record(s_face[i].buf, &cur, &rec, &rend, kind, (int)sizeof kind))
            value_walk(s_face[i].mod, rec, rend, NULL, 0);
    }
    for (int i = 0; i < s_ent_n && !s_clash; i++)
        for (int j = i + 1; j < s_ent_n; j++)
            if (s_ent[i].mod != s_ent[j].mod && !strcmp(s_ent[i].name, s_ent[j].name)) {
                s_clash = 1;
                break;
            }
    s_settled = 1;
}

/* 1 when module m's interface qualifies a type with an import alias. */
static int face_has_user_qual(int m) {
    if (mod_is_std(m)) return 0;
    for (int i = 0; i < s_ali_n; i++) if (s_ali[i].from == m) return 1;
    return 0;
}

char *tid_rewrite(const char *path, const char *buf) {
    if (!buf || !s_settled) return NULL;
    int m = face_mod(path, buf);
    if (!s_clash && !face_has_user_qual(m)) return NULL;
    TidOut o = { NULL, 0, 0 };
    const char *cur = NULL, *rec, *rend, *done = buf; char kind[32];
    while (tki_next_record(buf, &cur, &rec, &rend, kind, (int)sizeof kind)) {
        out_put(&o, done, (size_t)(rec - done));
        const char *nv = !strcmp(kind, "type") ? tki_obj_key(rec, rend, "name") : NULL;
        char nm[128], id[TID_NAME_SZ];
        if (nv && *nv == '"' && tki_str_value(nv, rend, nm, (int)sizeof nm)) {
            int own = decl_of(m, nm, (int)strlen(nm)) ? m : mention_of(m, nm, (int)strlen(nm));
            ident_out(own == MOD_NONE ? m : own, nm, (int)strlen(nm), id, sizeof id);
            if (strcmp(id, nm) != 0) {
                /* the record, its own name replaced, then its fields */
                const char *ne = tki_str_close(nv, rend);
                TidOut r = { NULL, 0, 0 };
                out_put(&r, rec, (size_t)(nv + 1 - rec));
                out_put(&r, id, strlen(id));
                out_put(&r, ne, (size_t)(rend - ne));
                value_walk(m, r.p, r.p + r.n, &o, 0);
                free(r.p);
                done = rend;
                continue;
            }
        }
        value_walk(m, rec, rend, &o, 0);
        done = rend;
    }
    out_put(&o, done, strlen(done));
    if (!o.p || !strcmp(o.p, buf)) { free(o.p); return NULL; }
    return o.p;
}

size_t tid_rewrite_buf(const char *path, char **buf) {
    if (!*buf) return 0;
    char *r = tid_rewrite(path, *buf);
    if (r) { free(*buf); *buf = r; }
    return strlen(*buf);
}

void tid_spelling(const char *path, const char *spell, char *out, size_t outsz) {
    if (!s_clash) { snprintf(out, outsz, "%s", spell); return; }
    TidOut o = { NULL, 0, 0 };
    out_put(&o, "", 0);
    spell_walk(mod_id(path), spell, spell + strlen(spell), &o);
    snprintf(out, outsz, "%s", o.p);
    free(o.p);
}

void tid_of(const char *path, const char *name, char *out, size_t outsz) {
    ident_out(ref_owner(mod_id(path), NULL, 0, name, (int)strlen(name)),
              name, (int)strlen(name), out, outsz);
}

/* ── References in the source ──────────────────────────────────────── */

static int reachable(const char *nm, int len) {
    for (int i = 0; i < s_ent_n; i++)
        if (name_eq(s_ent[i].name, nm, len)) return 1;
    return 0;
}

TidStatus tid_node_type(const char *src, const Node *n, char *out, size_t outsz,
                        char *hint, size_t hintsz) {
    const char *nm = src + n->tok_start; int len = n->tok_len;
    snprintf(out, outsz, "%.*s", len, nm);
    if (hint && hintsz) hint[0] = '\0';
    if (n->op == TK_DOT && n->qual_len > 0) {
        int a = alias_mod(MOD_LOCAL, src + n->qual_start, n->qual_len);
        if (a == MOD_NONE) return TID_OK;
        int own = decl_of(a, nm, len) ? a : mention_of(a, nm, len);
        if (own == MOD_NONE) return reachable(nm, len) ? TID_NOT_EXPORTED : TID_OK;
        ident_out(own, nm, len, out, outsz);
        return TID_OK;
    }
    if (!s_clash || decl_of(MOD_LOCAL, nm, len)) return TID_OK;
    int k = 0;
    for (int i = 0; i < s_ent_n; i++)
        if (s_ent[i].direct && name_eq(s_ent[i].name, nm, len)) k++;
    if (k < 2) return TID_OK;
    size_t w = 0; int shown = 0;
    for (int i = 0; hint && i < s_ent_n; i++) {
        if (!s_ent[i].direct || !name_eq(s_ent[i].name, nm, len)) continue;
        for (int j = 0; j < s_ali_n; j++) {
            if (s_ali[j].from != MOD_LOCAL || s_ali[j].mod != s_ent[i].mod || w >= hintsz) continue;
            int r = snprintf(hint + w, hintsz - w, "%s'%s.$%.*s'", shown ? " or " : "",
                             s_ali[j].alias, len, nm);
            if (r > 0) w += (size_t)r;
            shown++;
            break;
        }
    }
    return TID_AMBIGUOUS;
}

int tid_node_renamed(const char *src, const Node *n, char *out, size_t outsz) {
    if (!s_clash || n->kind != NODE_TYPE_IDENT || n->op != TK_DOT) return 0;
    return tid_node_type(src, n, out, outsz, NULL, 0) == TID_OK && strchr(out, TID_SEP) != NULL;
}

const char *tid_owner(const char *id, const char **alias) {
    int own = MOD_NONE;
    if (alias) *alias = NULL;
    const char *sep = strchr(id, TID_SEP);
    if (sep) own = atoi(sep + 1);
    else {
        int len = (int)strlen(id);
        if (decl_of(MOD_LOCAL, id, len)) return NULL;
        for (int i = 0; i < s_ent_n && own == MOD_NONE; i++)
            if (s_ent[i].direct && name_eq(s_ent[i].name, id, len)) own = s_ent[i].mod;
        for (int i = 0; i < s_ent_n && own == MOD_NONE; i++)
            if (name_eq(s_ent[i].name, id, len)) own = s_ent[i].mod;
    }
    if (own < 0 || own >= s_mod_n) return NULL;
    for (int i = 0; alias && i < s_ali_n; i++)
        if (s_ali[i].from == MOD_LOCAL && s_ali[i].mod == own) { *alias = s_ali[i].alias; break; }
    return s_mods[own];
}

/* ── Showing an identity ───────────────────────────────────────────── */

void tid_base(const char *id, char *out, size_t outsz) {
    const char *sep = strchr(id, TID_SEP);   /* `out` may be `id` */
    size_t len = sep ? (size_t)(sep - id) : strlen(id);
    if (!outsz) return;
    if (len >= outsz) len = outsz - 1;
    memmove(out, id, len);
    out[len] = '\0';
}

int tid_label_is(const char *label, const char *id) {
    const char *sep = strchr(id, TID_SEP);
    return sep ? name_eq(label, id, (int)(sep - id)) : !strcmp(label, id);
}

char *tid_display(const char *s) {
    if (!s || !strchr(s, TID_SEP)) return (char *)s;
    TidOut o = { NULL, 0, 0 };
    out_put(&o, "", 0);
    while (*s) {
        if (!id_start(*s)) { out_put(&o, s, 1); s++; continue; }
        const char *a = s;
        while (id_char(*s)) s++;
        size_t len = (size_t)(s - a);
        if (*s != TID_SEP) { out_put(&o, a, len); continue; }
        char *ne; long m = strtol(s + 1, &ne, 10);
        int dollar = o.n > 0 && o.p[o.n - 1] == '$';
        if (dollar) o.n--;
        if (m >= 0 && m < s_mod_n) {
            const char *own = s_mods[m];   /* as this module writes it, if it can */
            for (int i = 0; i < s_ali_n; i++)
                if (s_ali[i].from == MOD_LOCAL && s_ali[i].mod == (int)m) { own = s_ali[i].alias; break; }
            out_put(&o, own, strlen(own));
            out_put(&o, dollar ? ".$" : ".", dollar ? 2 : 1);
        } else if (dollar) out_put(&o, "$", 1);
        out_put(&o, a, len);
        s = ne;
    }
    return o.p;
}
