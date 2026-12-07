/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * fuzz_jdom_edit - libFuzzer harness for jdom's modification calls and
 * writer options.
 *
 * The input is an edit program. Byte 0 configures the run:
 *   bits 0-3: if nonzero, allocation number (byte 1 + 1) fails, counted
 *             from the edit that is (bits 0-3) edits into the program
 *   bit 4:    the document looks up the first occurrence of a key
 * Each later byte is an operation (byte % OP_COUNT), most of which read
 * argument bytes after it. Every operation applies to the value at a
 * cursor: a path of child indexes from the root, which ops can descend and
 * ascend. Each edit is applied both to jdom and to a reference model (a plain
 * malloc'd tree), and these are bugs (abort()):
 *   - jdom and the model disagree on whether an edit succeeds, except that
 *     jdom may fail when an allocation fails, and must then leave the
 *     document unchanged
 *   - after any edit, the document's tree differs from the model's
 *   - the final document does not round-trip through the writer with every
 *     option group (shortest doubles must read back bit for bit), sorted
 *     output is not sorted, jdom_writer_value differs from jdom_write, or a
 *     clone differs
 *
 * Build with `make fuzz_jdom_edit` (clang, libFuzzer) or
 * `make fuzz_jdom_edit_replay`.
 */
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../jdom.h"

#define CHECK(cond, msg)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            fprintf(stderr, "fuzz_jdom_edit: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            abort();                                                                \
        }                                                                           \
    } while (0)

/* ------------------------------------------------------------- allocation */

static long alloc_count;
static long alloc_fail_at; /* 0 = never */
static bool alloc_failed;

void *fuzz_malloc(size_t sz)
{
    if (alloc_fail_at != 0 && ++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return malloc(sz);
}

void *fuzz_realloc(void *p, size_t sz)
{
    if (alloc_fail_at != 0 && ++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return realloc(p, sz);
}

void fuzz_free(void *p) { free(p); }

/* ------------------------------------------------------------------ model */

struct node {
    enum jdom_type type;
    bool b;
    int64_t i;
    uint64_t u;
    double d;
    char *s; /* strings */
    size_t len;
    size_t n, cap; /* containers */
    struct node **kids;
    char **keys; /* objects */
    size_t *key_lens;
    bool first; /* objects: lookups find the first occurrence */
};

static struct node *node_new(void)
{
    struct node *n = calloc(1, sizeof(*n));
    CHECK(n != NULL, "out of memory");
    n->type = JDOM_NULL;
    return n;
}

static void node_clear(struct node *n)
{
    for (size_t k = 0; k < n->n; ++k) {
        node_clear(n->kids[k]);
        free(n->kids[k]);
        if (n->keys) free(n->keys[k]);
    }
    free(n->kids);
    free(n->keys);
    free(n->key_lens);
    free(n->s);
    memset(n, 0, sizeof(*n));
    n->type = JDOM_NULL;
}

static char *dup_bytes(const char *s, size_t len)
{
    char *c = malloc(len + 1);
    CHECK(c != NULL, "out of memory");
    if (len) memcpy(c, s, len);
    c[len] = 0;
    return c;
}

static void node_copy(struct node *dst, const struct node *src)
{
    *dst = *src;
    dst->kids = NULL;
    dst->keys = NULL;
    dst->key_lens = NULL;
    dst->cap = src->n;
    if (src->type == JDOM_STRING) dst->s = dup_bytes(src->s, src->len);
    if (src->n) {
        dst->kids = malloc(src->n * sizeof(*dst->kids));
        CHECK(dst->kids != NULL, "out of memory");
        if (src->type == JDOM_OBJECT) {
            dst->keys = malloc(src->n * sizeof(*dst->keys));
            dst->key_lens = malloc(src->n * sizeof(*dst->key_lens));
            CHECK(dst->keys && dst->key_lens, "out of memory");
        }
        for (size_t k = 0; k < src->n; ++k) {
            dst->kids[k] = node_new();
            node_copy(dst->kids[k], src->kids[k]);
            if (src->type == JDOM_OBJECT) {
                dst->keys[k] = dup_bytes(src->keys[k], src->key_lens[k]);
                dst->key_lens[k] = src->key_lens[k];
            }
        }
    }
}

static size_t node_count(const struct node *n)
{
    size_t c = 1;
    for (size_t k = 0; k < n->n; ++k) c += node_count(n->kids[k]);
    return c;
}

/* insert a null child at position i (with key for objects) */
static struct node *node_insert(struct node *n, size_t i, const char *key, size_t key_len)
{
    if (n->n == n->cap) {
        n->cap = n->cap * 2 + 4;
        n->kids = realloc(n->kids, n->cap * sizeof(*n->kids));
        CHECK(n->kids != NULL, "out of memory");
        if (n->type == JDOM_OBJECT) {
            n->keys = realloc(n->keys, n->cap * sizeof(*n->keys));
            n->key_lens = realloc(n->key_lens, n->cap * sizeof(*n->key_lens));
            CHECK(n->keys && n->key_lens, "out of memory");
        }
    }
    memmove(n->kids + i + 1, n->kids + i, (n->n - i) * sizeof(*n->kids));
    n->kids[i] = node_new();
    if (n->type == JDOM_OBJECT) {
        memmove(n->keys + i + 1, n->keys + i, (n->n - i) * sizeof(*n->keys));
        memmove(n->key_lens + i + 1, n->key_lens + i, (n->n - i) * sizeof(*n->key_lens));
        n->keys[i] = dup_bytes(key, key_len);
        n->key_lens[i] = key_len;
    }
    ++n->n;
    return n->kids[i];
}

static void node_remove(struct node *n, size_t i)
{
    node_clear(n->kids[i]);
    free(n->kids[i]);
    memmove(n->kids + i, n->kids + i + 1, (n->n - i - 1) * sizeof(*n->kids));
    if (n->type == JDOM_OBJECT) {
        free(n->keys[i]);
        memmove(n->keys + i, n->keys + i + 1, (n->n - i - 1) * sizeof(*n->keys));
        memmove(n->key_lens + i, n->key_lens + i + 1, (n->n - i - 1) * sizeof(*n->key_lens));
    }
    --n->n;
}

/* an independent strict UTF-8 check, by code point */
static bool model_utf8(const unsigned char *s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        unsigned b = s[i];
        size_t n = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
        if (n == 0 || n > len - i) return false;
        uint32_t cp = n == 1 ? b : b & (0xff >> (n + 1));
        for (size_t k = 1; k < n; ++k) {
            if ((s[i + k] & 0xc0) != 0x80) return false;
            cp = cp << 6 | (s[i + k] & 0x3f);
        }
        static const uint32_t min[5] = {0, 0, 0x80, 0x800, 0x10000};
        if (cp < min[n] || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) return false;
        i += n;
    }
    return true;
}

/* ----------------------------------------------------------------- compare */

static bool same(const struct jdom_value *v, const struct node *n)
{
    if (jdom_type(v) != n->type) return false;
    switch (n->type) {
        case JDOM_BOOL: return v->u.b == n->b;
        case JDOM_INT: return v->u.i == n->i;
        case JDOM_UINT: return v->u.u == n->u;
        case JDOM_DOUBLE:
            return memcmp(&v->u.d, &n->d, sizeof(double)) == 0 || (isnan(v->u.d) && isnan(n->d));
        case JDOM_STRING: return v->len == n->len && memcmp(v->u.s, n->s, n->len) == 0;
        case JDOM_ARRAY:
            if (jdom_array_size(v) != n->n) return false;
            for (size_t k = 0; k < n->n; ++k) {
                if (!same(jdom_array_get(v, k), n->kids[k])) return false;
            }
            return true;
        case JDOM_OBJECT: {
            if (jdom_object_size(v) != n->n) return false;
            const struct jdom_member *m = jdom_object_begin(v);
            for (size_t k = 0; k < n->n; ++k) {
                if (m[k].key_len != n->key_lens[k] || memcmp(m[k].key, n->keys[k], m[k].key_len) != 0 ||
                    m[k].key[m[k].key_len] != 0 || !same(&m[k].value, n->kids[k])) {
                    return false;
                }
            }
            return true;
        }
        default: return true;
    }
}

static bool tree_equal(const struct jdom_value *a, const struct jdom_value *b, bool nonfinite_as_null)
{
    if (nonfinite_as_null && jdom_type(a) == JDOM_DOUBLE && !isfinite(a->u.d)) {
        return jdom_type(b) == JDOM_NULL;
    }
    if (jdom_type(a) != jdom_type(b)) return false;
    switch (jdom_type(a)) {
        case JDOM_BOOL: return a->u.b == b->u.b;
        case JDOM_INT: return a->u.i == b->u.i;
        case JDOM_UINT: return a->u.u == b->u.u;
        case JDOM_DOUBLE:
            return memcmp(&a->u.d, &b->u.d, sizeof(double)) == 0 || (isnan(a->u.d) && isnan(b->u.d));
        case JDOM_STRING: return a->len == b->len && memcmp(a->u.s, b->u.s, a->len) == 0;
        case JDOM_ARRAY:
            if (a->len != b->len) return false;
            for (uint32_t i = 0; i < a->len; ++i) {
                if (!tree_equal(&a->u.items[i], &b->u.items[i], nonfinite_as_null)) return false;
            }
            return true;
        case JDOM_OBJECT:
            if (a->len != b->len) return false;
            for (uint32_t i = 0; i < a->len; ++i) {
                const struct jdom_member *ma = &a->u.members[i], *mb = &b->u.members[i];
                if (ma->key_len != mb->key_len || memcmp(ma->key, mb->key, ma->key_len) != 0) return false;
                if (!tree_equal(&ma->value, &mb->value, nonfinite_as_null)) return false;
            }
            return true;
        default: return true;
    }
}

/* ------------------------------------------------------------------ cursor */

#define MAX_PATH 64

struct cursor {
    size_t path[MAX_PATH];
    size_t depth;
};

/* the value at the cursor in both trees, cutting the path where it no longer
 * leads anywhere (after removals) */
static struct jdom_value *resolve(struct jdom_doc *doc, struct node *root, struct cursor *c,
                                  struct node **model)
{
    struct jdom_value *v = jdom_mut(doc, jdom_root(doc));
    struct node *n = root;
    CHECK(v != NULL, "jdom_mut refused the root");
    for (size_t k = 0; k < c->depth; ++k) {
        size_t i = c->path[k];
        if (i >= n->n) {
            c->depth = k;
            break;
        }
        const struct jdom_value *child = n->type == JDOM_ARRAY ? jdom_array_get(v, i)
                                                               : &jdom_object_begin(v)[i].value;
        v = jdom_mut(doc, child);
        CHECK(v != NULL, "jdom_mut refused a value in the document");
        n = n->kids[i];
    }
    *model = n;
    return v;
}

/* ----------------------------------------------------------------- program */

struct program {
    const uint8_t *p;
    size_t n;
};

static unsigned next(struct program *pr)
{
    if (pr->n == 0) return 0;
    --pr->n;
    return *pr->p++;
}

/* up to max bytes from the program, as raw (possibly invalid UTF-8) text */
static size_t take_bytes(struct program *pr, char *buf, size_t max)
{
    size_t len = next(pr) % (max + 1);
    if (len > pr->n) len = pr->n;
    memcpy(buf, pr->p, len);
    pr->p += len;
    pr->n -= len;
    return len;
}

/* a key: usually from a small set, so lookups find things */
static size_t take_key(struct program *pr, char *buf)
{
    unsigned b = next(pr);
    if (b < 192) {
        static const char *const keys[] = {"a", "b", "", "a\0b", "\xc3\xa9", "ab"};
        static const size_t lens[] = {1, 1, 0, 3, 2, 2};
        memcpy(buf, keys[b % 6], lens[b % 6]);
        return lens[b % 6];
    }
    return take_bytes(pr, buf, 6);
}

enum {
    OP_NULL, OP_BOOL, OP_INT, OP_UINT, OP_DOUBLE, OP_STRING, OP_ARRAY, OP_OBJECT,
    OP_INSERT, OP_REMOVE, OP_PUT, OP_ADD, OP_OBJ_REMOVE, OP_REMOVE_AT, OP_DOWN, OP_UP,
    OP_COPY_ROOT, OP_COPY_ANCESTOR, OP_COMPACT, OP_COUNT
};

#define MAX_NODES 3000

static bool lookup_first;

/* index of the member jdom_object_get finds, or n->n */
static size_t model_find(const struct node *n, const char *key, size_t len)
{
    size_t found = n->n;
    for (size_t k = 0; k < n->n; ++k) {
        if (n->key_lens[k] == len && memcmp(n->keys[k], key, len) == 0) {
            found = k;
            if (n->first) break;
        }
    }
    return found;
}

/* does any object in the model look up the first occurrence? */
static bool any_first(const struct node *n)
{
    if (n->type == JDOM_OBJECT && n->first) return true;
    for (size_t k = 0; k < n->n; ++k) {
        if (any_first(n->kids[k])) return true;
    }
    return false;
}

static struct node *model_at(struct node *root, const struct cursor *c, size_t depth)
{
    struct node *n = root;
    for (size_t k = 0; k < depth; ++k) n = n->kids[c->path[k]];
    return n;
}

/* one edit on both trees; *docp may be replaced (OP_COMPACT) */
static void edit(struct jdom_doc **docp, struct node *root, struct cursor *cur, struct program *pr)
{
    struct jdom_doc *doc = *docp;
    unsigned op = next(pr) % OP_COUNT;
    alloc_failed = false;
    struct node *n;
    struct jdom_value *v = resolve(doc, root, cur, &n);
    char buf[32];
    size_t len;
    bool ok = false;      /* jdom's result */
    bool expect = true;   /* the model's */
    struct node scratch;  /* the model's result, applied if jdom succeeds */
    bool replace = false; /* apply scratch to n */
    switch (op) {
        case OP_NULL:
            ok = jdom_set_null(doc, v);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = JDOM_NULL;
            replace = true;
            break;
        case OP_BOOL: {
            bool b = next(pr) & 1;
            ok = jdom_set_bool(doc, v, b);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = JDOM_BOOL;
            scratch.b = b;
            replace = true;
            break;
        }
        case OP_INT: {
            uint64_t hi = next(pr), mid = next(pr), lo = next(pr); /* (in order) */
            int64_t i = (int64_t)(hi << 56 | mid << 8 | lo);
            ok = jdom_set_int64(doc, v, i);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = JDOM_INT;
            scratch.i = i;
            replace = true;
            break;
        }
        case OP_UINT: {
            uint64_t u = next(pr) & 1 ? UINT64_MAX - next(pr) : next(pr);
            ok = jdom_set_uint64(doc, v, u);
            memset(&scratch, 0, sizeof(scratch));
            if (u <= INT64_MAX) {
                scratch.type = JDOM_INT;
                scratch.i = (int64_t)u;
            } else {
                scratch.type = JDOM_UINT;
                scratch.u = u;
            }
            replace = true;
            break;
        }
        case OP_DOUBLE: {
            uint64_t bits = 0;
            unsigned kind = next(pr);
            double d;
            if (kind < 128) {
                for (int k = 0; k < 8; ++k) bits = bits << 8 | next(pr);
                memcpy(&d, &bits, sizeof(d));
            } else {
                int num = (int)next(pr) - 128;
                unsigned den = next(pr) | 1;
                d = (double)num / (double)den; /* short decimals */
            }
            ok = jdom_set_double(doc, v, d);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = JDOM_DOUBLE;
            scratch.d = d;
            replace = true;
            break;
        }
        case OP_STRING:
            len = take_bytes(pr, buf, 15);
            ok = jdom_set_string(doc, v, buf, len);
            expect = model_utf8((const unsigned char *)buf, len);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = JDOM_STRING;
            scratch.s = dup_bytes(buf, len);
            scratch.len = len;
            replace = true;
            break;
        case OP_ARRAY:
        case OP_OBJECT:
            ok = op == OP_ARRAY ? jdom_set_array(doc, v) : jdom_set_object(doc, v);
            memset(&scratch, 0, sizeof(scratch));
            scratch.type = op == OP_ARRAY ? JDOM_ARRAY : JDOM_OBJECT;
            scratch.first = op == OP_OBJECT && lookup_first;
            replace = true;
            break;
        case OP_INSERT: {
            size_t i = next(pr) % (n->n + 2);
            expect = n->type == JDOM_ARRAY && i <= n->n;
            if (expect && node_count(root) >= MAX_NODES) {
                ok = true; /* skipped, to bound the tree */
                break;
            }
            ok = jdom_array_insert(doc, v, i) != NULL;
            if (ok && expect) node_insert(n, i, NULL, 0);
            break;
        }
        case OP_REMOVE: {
            size_t i = next(pr) % (n->n + 1);
            ok = jdom_array_remove(doc, v, i);
            expect = n->type == JDOM_ARRAY && i < n->n;
            if (ok && expect) node_remove(n, i);
            break;
        }
        case OP_PUT:
        case OP_ADD: {
            len = take_key(pr, buf);
            expect = n->type == JDOM_OBJECT && model_utf8((const unsigned char *)buf, len);
            if (expect && node_count(root) >= MAX_NODES) {
                ok = true; /* skipped, to bound the tree */
                break;
            }
            struct jdom_value *got = op == OP_PUT ? jdom_object_putn(doc, v, buf, len)
                                                  : jdom_object_addn(doc, v, buf, len);
            ok = got != NULL;
            if (ok && expect) {
                size_t f = op == OP_PUT ? model_find(n, buf, len) : n->n;
                if (f == n->n) node_insert(n, n->n, buf, len);
                /* the pointer returned is the member's value */
                const struct jdom_member *m = jdom_object_begin(v);
                CHECK(got == &m[f].value, "put/add returned the wrong member");
            }
            break;
        }
        case OP_OBJ_REMOVE: {
            len = take_key(pr, buf);
            size_t removed = jdom_object_removen(doc, v, buf, len);
            size_t expect_removed = 0;
            if (n->type == JDOM_OBJECT) {
                for (size_t k = n->n; k-- > 0;) {
                    if (n->key_lens[k] == len && memcmp(n->keys[k], buf, len) == 0) {
                        node_remove(n, k);
                        ++expect_removed;
                    }
                }
            }
            CHECK(removed == expect_removed, "object_remove count differs");
            ok = expect = true;
            break;
        }
        case OP_REMOVE_AT: {
            size_t i = next(pr) % (n->n + 1);
            ok = jdom_object_remove_at(doc, v, i);
            expect = n->type == JDOM_OBJECT && i < n->n;
            if (ok && expect) node_remove(n, i);
            break;
        }
        case OP_DOWN:
            if (n->n != 0 && cur->depth < MAX_PATH) cur->path[cur->depth++] = next(pr) % n->n;
            ok = expect = true;
            break;
        case OP_UP:
            if (cur->depth > 0) --cur->depth;
            ok = expect = true;
            break;
        case OP_COPY_ROOT:
        case OP_COPY_ANCESTOR: {
            size_t depth = op == OP_COPY_ROOT ? 0 : next(pr) % (cur->depth + 1);
            const struct node *src = model_at(root, cur, depth);
            if (node_count(root) + node_count(src) > MAX_NODES) {
                ok = expect = true; /* skipped, to bound the tree */
                break;
            }
            /* the jdom source: the value at the path prefix */
            struct cursor pc = *cur;
            pc.depth = depth;
            struct node *dummy;
            const struct jdom_value *jsrc = resolve(doc, root, &pc, &dummy);
            ok = jdom_set_copy(doc, v, jsrc);
            node_copy(&scratch, src);
            replace = true;
            break;
        }
        case OP_COMPACT: {
            struct jdom_doc *c = jdom_clone(jdom_root(doc), JDOM_CLONE_ALL);
            ok = c != NULL;
            if (ok) {
                CHECK(tree_equal(jdom_root(doc), jdom_root(c), false), "clone differs");
                jdom_doc_free(doc);
                *docp = doc = c;
                /* the clone's new objects look up the way its copied objects do */
                lookup_first = any_first(root);
            }
            break;
        }
    }
    if (!ok && expect) {
        CHECK(alloc_failed, "an edit failed that should have succeeded");
    }
    if (ok && !expect) CHECK(false, "an edit succeeded that should have failed");
    if (replace) {
        if (ok) {
            /* scratch's children are already private copies */
            node_clear(n);
            *n = scratch;
        } else {
            node_clear(&scratch);
        }
    }
    CHECK(same(jdom_root(doc), root), "document differs from the model");
}

/* ------------------------------------------------------------ final checks */

struct out {
    char *p;
    size_t n, cap;
};

static bool to_out(void *cargo, const char *b, size_t n)
{
    struct out *o = cargo;
    if (n > o->cap - o->n) {
        o->cap = o->cap * 2 + n;
        o->p = realloc(o->p, o->cap);
        CHECK(o->p != NULL, "out of memory");
    }
    memcpy(o->p + o->n, b, n);
    o->n += n;
    return true;
}

/* every object's keys are in order */
static void check_sorted(const struct jdom_value *v)
{
    if (jdom_type(v) == JDOM_ARRAY) {
        for (size_t k = 0; k < jdom_array_size(v); ++k) check_sorted(jdom_array_get(v, k));
    } else if (jdom_type(v) == JDOM_OBJECT) {
        const struct jdom_member *m = jdom_object_begin(v);
        for (size_t k = 0; k < jdom_object_size(v); ++k) {
            if (k > 0) {
                size_t a = m[k - 1].key_len, b = m[k].key_len, n = a < b ? a : b;
                int c = n ? memcmp(m[k - 1].key, m[k].key, n) : 0;
                CHECK(c < 0 || (c == 0 && a <= b), "sorted output is not sorted");
            }
            check_sorted(&m[k].value);
        }
    }
}

static bool keep_clone(void *cargo, const struct jdom_match *m)
{
    const struct jdom_doc *d = m->doc;
    *(struct jdom_doc **)cargo = jdom_clone(jdom_root(d), JDOM_CLONE_ALL);
    return true;
}

/* parse one document with no depth limit: edits can build trees deeper than
 * the parser's default */
static struct jdom_doc *parse_deep(const char *text, size_t n, unsigned flags, struct jdom_error *err)
{
    struct jdom_doc *doc = NULL;
    struct jdom_parser p;
    jdom_parser_init(&p, flags);
    jdom_parser_match(&p, ".", 0, keep_clone, &doc, NULL);
    jdom_parser_set_max_depth(&p, UINT_MAX);
    jdom_parser_update(&p, text, n);
    bool ok = jdom_parser_finish(&p);
    *err = *jdom_parser_error(&p);
    if (!ok) {
        jdom_doc_free(doc);
        return NULL;
    }
    return doc;
}

static void check_writes(const struct jdom_value *root)
{
    static const unsigned flags[] = {
        0,
        JDOM_WRITE_PRETTY | JDOM_WRITE_ASCII,
        JDOM_WRITE_TABS | JDOM_WRITE_CRLF | JDOM_WRITE_FINAL_NEWLINE | JDOM_WRITE_SHORTEST,
        JDOM_WRITE_SORT_KEYS | JDOM_WRITE_ESCAPE_HTML | JDOM_WRITE_ESCAPE_SLASH | JDOM_WRITE_ESCAPE_JS,
        JDOM_WRITE_NONFINITE_JSON5 | JDOM_WRITE_INDENT(3),
        JDOM_WRITE_NONFINITE_ERROR,
    };
    for (size_t k = 0; k < sizeof(flags) / sizeof(flags[0]); ++k) {
        unsigned f = flags[k];
        struct out o = {NULL, 0, 0};
        bool ok = jdom_write(root, f, to_out, &o);
        if (!ok) {
            CHECK(f & JDOM_WRITE_NONFINITE_ERROR, "write failed");
            free(o.p);
            continue;
        }
        /* the streaming writer produces the same */
        struct out o2 = {NULL, 0, 0};
        struct jdom_writer w;
        jdom_writer_init(&w, f, to_out, &o2);
        CHECK(jdom_writer_value(&w, root) && jdom_writer_finish(&w), "streaming writer failed");
        CHECK(o.n == o2.n && memcmp(o.p, o2.p, o.n) == 0, "streaming writer differs");
        free(o2.p);
        unsigned pflags = (f & JDOM_WRITE_NONFINITE_MASK) == JDOM_WRITE_NONFINITE_JSON5
                              ? JSTRM_ALLOW_NAN_INF : 0;
        struct jdom_error err;
        struct jdom_doc *d = parse_deep(o.p, o.n, pflags, &err);
        if (d == NULL) {
            fprintf(stderr, "written (flags %#x): %.*s\nerror %d at %zu\n", f,
                    (int)(o.n > 500 ? 500 : o.n), o.p, err.code, err.offset);
        }
        CHECK(d != NULL, "written JSON does not parse");
        if (f & JDOM_WRITE_SORT_KEYS) {
            check_sorted(jdom_root(d));
        } else {
            CHECK(tree_equal(root, jdom_root(d), !pflags), "round trip changed the tree");
        }
        if (f & JDOM_WRITE_ASCII) {
            for (size_t i = 0; i < o.n; ++i) CHECK((unsigned char)o.p[i] < 0x80, "non-ASCII output");
        }
        jdom_doc_free(d);
        free(o.p);
    }
    struct jdom_doc *c = jdom_clone(root, JDOM_CLONE_ALL);
    CHECK(c && tree_equal(root, jdom_root(c), false), "clone differs");
    jdom_doc_free(c);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 2) return 0;
    unsigned config = data[0];
    unsigned fail_number = data[1];
    struct program pr = {data + 2, size - 2};
    lookup_first = (config & 16) != 0;
    alloc_count = 0;
    alloc_fail_at = 0;
    alloc_failed = false;
    struct jdom_doc *doc = jdom_doc_new(lookup_first ? JDOM_DUP_KEEP_FIRST : 0);
    CHECK(doc != NULL, "jdom_doc_new failed");
    struct node *root = node_new();
    struct cursor cur = {{0}, 0};
    unsigned fail_after = config & 15;
    for (unsigned edits = 0; pr.n != 0; ++edits) {
        if (fail_after != 0 && edits == fail_after) {
            alloc_count = 0;
            alloc_fail_at = (long)fail_number + 1;
        }
        edit(&doc, root, &cur, &pr);
        if (alloc_failed) {
            alloc_fail_at = 0; /* one failure per run */
        }
    }
    alloc_fail_at = 0;
    check_writes(jdom_root(doc));
    jdom_doc_free(doc);
    node_clear(root);
    free(root);
    return 0;
}

#ifdef FUZZ_REPLAY
/* run the harness over files named on the command line */
int main(int argc, char *argv[])
{
    int n = 0;
    for (int i = 1; i < argc; ++i) {
        FILE *f = fopen(argv[i], "rb");
        if (f == NULL) {
            perror(argv[i]);
            return 2;
        }
        uint8_t *buf = NULL;
        size_t cap = 0, sz = 0, got;
        do {
            if (sz == cap) {
                cap = cap * 2 + 4096;
                buf = realloc(buf, cap);
                CHECK(buf != NULL, "out of memory");
            }
            got = fread(buf + sz, 1, cap - sz, f);
            sz += got;
        } while (got != 0);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, sz);
        free(buf);
        ++n;
    }
    printf("fuzz_jdom_edit_replay: %d inputs OK\n", n);
    return 0;
}
#endif
