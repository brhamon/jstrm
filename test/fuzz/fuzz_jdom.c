/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * fuzz_jdom - libFuzzer harness for jdom.
 *
 * Input layout:
 *   byte 0: jstrm flags (the eight JSTRM_* flag bits, used as is)
 *   byte 1: bits 0-3: chunk size - 1 for the chunked parse
 *           bits 4-6: duplicate-key policy (JDOM_DUP_*)
 *           bit 7:    allocation number byte 2 + 1 fails
 *   byte 2: clone depth (byte 2 % 6; 0 = JDOM_CLONE_ALL), or allocation number
 *   rest:   the text to parse (inputs shorter than 3 bytes are ignored)
 *
 * Besides crashes, leaks, and undefined behavior, these are bugs (abort()):
 *   - with a keep-all policy, the documents' trees, walked in order, differ
 *     from jstrm's events for the same input (abandoned documents excluded),
 *     or the result, error, document or skipped counts differ
 *   - the whole-buffer and chunked parses deliver different documents
 *   - a document does not survive write, parse, write: the second parse must
 *     give an equal tree (NaN and Infinity become null) and the second write
 *     must be identical to the first; with JDOM_WRITE_ASCII, the output must
 *     be ASCII
 *   - a clone differs from its source above the depth limit, a truncated
 *     null does not record the container it replaced, or the truncation count
 *     is wrong
 *   - object lookups do not return the first or last occurrence of a key, as
 *     the policy says
 *   - last-wins, first-wins, or error policy results that do not agree with
 *     the keep-all tree
 *   - an allocation failure that is not reported as jstrm_err_nomem
 *
 * Build with `make fuzz_jdom` (clang, libFuzzer) or `make fuzz_jdom_replay`.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../jdom.h"

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "fuzz_jdom: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            abort();                                                           \
        }                                                                      \
    } while (0)

/* ------------------------------------------------------------- allocation */

static long alloc_count;
static long alloc_fail_at; /* 0 = never */
static bool alloc_failed;

void *fuzz_malloc(size_t sz)
{
    if (++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return malloc(sz);
}

void *fuzz_realloc(void *p, size_t sz)
{
    if (++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return realloc(p, sz);
}

void fuzz_free(void *p) { free(p); }

/* -------------------------------------------------------------------- logs */

struct log {
    char *p;
    size_t n, cap;
};

static void log_raw(struct log *l, const void *p, size_t n)
{
    if (l->n + n > l->cap) {
        l->cap = (l->n + n) * 2 + 256;
        l->p = realloc(l->p, l->cap);
        CHECK(l->p != NULL, "out of memory in the harness");
    }
    if (n) memcpy(l->p + l->n, p, n);
    l->n += n;
}

static void log_tag(struct log *l, char tag) { log_raw(l, &tag, 1); }

static void log_bytes(struct log *l, char tag, const char *s, size_t n)
{
    log_tag(l, tag);
    log_raw(l, &n, sizeof(n));
    log_raw(l, s, n);
}

static bool log_equal(const struct log *a, const struct log *b)
{
    return a->n == b->n && (a->n == 0 || memcmp(a->p, b->p, a->n) == 0);
}

/* --------------------------------------------- jstrm's events, as a log */

struct sax_run {
    struct log log;     /* committed documents */
    struct log pending; /* the document in progress */
    size_t abandoned;
};

#define SR ((struct sax_run *)c)
static bool s_null(void *c) { log_tag(&SR->pending, 'n'); return true; }
static bool s_bool(void *c, bool v) { log_tag(&SR->pending, v ? 't' : 'f'); return true; }
static bool s_int(void *c, int64_t v)
{
    log_tag(&SR->pending, 'i');
    log_raw(&SR->pending, &v, sizeof(v));
    return true;
}
static bool s_uns(void *c, uint64_t v)
{
    log_tag(&SR->pending, 'u');
    log_raw(&SR->pending, &v, sizeof(v));
    return true;
}
static bool s_dbl(void *c, double v, int prec)
{
    log_tag(&SR->pending, 'd');
    log_raw(&SR->pending, &v, sizeof(v));
    log_raw(&SR->pending, &prec, sizeof(prec));
    return true;
}
static bool s_sobj(void *c) { log_tag(&SR->pending, '{'); return true; }
static bool s_eobj(void *c) { log_tag(&SR->pending, '}'); return true; }
static bool s_sarr(void *c) { log_tag(&SR->pending, '['); return true; }
static bool s_earr(void *c) { log_tag(&SR->pending, ']'); return true; }
static bool s_key(void *c, const char *s, size_t n) { log_bytes(&SR->pending, 'k', s, n); return true; }
static bool s_str(void *c, const char *s, size_t n) { log_bytes(&SR->pending, 's', s, n); return true; }
static bool s_err(void *c, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    (void)c, (void)ofs, (void)line, (void)col, (void)msg, (void)err;
    return true;
}
static bool s_doc(void *c, bool complete)
{
    if (complete) {
        log_raw(&SR->log, SR->pending.p, SR->pending.n);
        log_tag(&SR->log, 'D');
    } else {
        ++SR->abandoned;
    }
    SR->pending.n = 0;
    return true;
}
#undef SR

static const struct jstrm_sax sax = {
    s_null, s_bool, s_int, s_uns, s_dbl, s_sobj, s_eobj, s_sarr, s_earr, s_key, s_str, s_err, s_doc,
};

/* ------------------------------------------------------- tree walking */

/* the same log format as the jstrm events above */
static void walk(struct log *l, const struct jdom_value *v)
{
    switch (jdom_type(v)) {
        case JDOM_NULL: log_tag(l, 'n'); break;
        case JDOM_BOOL: log_tag(l, v->u.b ? 't' : 'f'); break;
        case JDOM_INT:
            log_tag(l, 'i');
            log_raw(l, &v->u.i, sizeof(v->u.i));
            break;
        case JDOM_UINT:
            log_tag(l, 'u');
            log_raw(l, &v->u.u, sizeof(v->u.u));
            break;
        case JDOM_DOUBLE: {
            int prec = jdom_double_precision(v);
            log_tag(l, 'd');
            log_raw(l, &v->u.d, sizeof(v->u.d));
            log_raw(l, &prec, sizeof(prec));
            break;
        }
        case JDOM_STRING: {
            size_t n;
            const char *s = jdom_get_string(v, &n);
            CHECK(s[n] == 0, "string not NUL-terminated");
            log_bytes(l, 's', s, n);
            break;
        }
        case JDOM_ARRAY:
            log_tag(l, '[');
            for (const struct jdom_value *p = jdom_array_begin(v); p != jdom_array_end(v); ++p) {
                walk(l, p);
            }
            log_tag(l, ']');
            break;
        case JDOM_OBJECT:
            log_tag(l, '{');
            for (const struct jdom_member *m = jdom_object_begin(v); m != jdom_object_end(v); ++m) {
                CHECK(m->key[m->key_len] == 0, "key not NUL-terminated");
                log_bytes(l, 'k', m->key, m->key_len);
                walk(l, &m->value);
            }
            log_tag(l, '}');
            break;
        default: CHECK(0, "bad value type");
    }
}

static bool key_eq(const struct jdom_member *a, const struct jdom_member *b)
{
    return a->key_len == b->key_len && memcmp(a->key, b->key, a->key_len) == 0;
}

/* lookups must find the first or last occurrence of every key */
static void check_lookups(const struct jdom_value *v, bool first)
{
    if (jdom_type(v) == JDOM_ARRAY) {
        for (const struct jdom_value *p = jdom_array_begin(v); p != jdom_array_end(v); ++p) {
            check_lookups(p, first);
        }
    } else if (jdom_type(v) == JDOM_OBJECT) {
        const struct jdom_member *b = jdom_object_begin(v), *e = jdom_object_end(v);
        bool small = e - b <= 64; /* keep the quadratic check cheap */
        for (const struct jdom_member *m = b; m != e; ++m) {
            check_lookups(&m->value, first);
            if (!small) continue;
            const struct jdom_value *expect = NULL;
            for (const struct jdom_member *k = b; k != e; ++k) {
                if (key_eq(k, m) && (expect == NULL || !first)) expect = &k->value;
            }
            CHECK(jdom_object_getn(v, m->key, m->key_len) == expect, "lookup found the wrong member");
            if (strlen(m->key) == m->key_len) {
                CHECK(jdom_object_get(v, m->key) == expect, "jdom_object_get differs from getn");
            }
        }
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
                if (!key_eq(&a->u.members[i], &b->u.members[i]) ||
                    !tree_equal(&a->u.members[i].value, &b->u.members[i].value, nonfinite_as_null)) {
                    return false;
                }
            }
            return true;
        default: return true;
    }
}

/* ------------------------------------------------------ per-document checks */

static bool to_log(void *cargo, const char *b, size_t n)
{
    log_raw(cargo, b, n);
    return true;
}

static void check_round_trip(const struct jdom_value *root, unsigned wflags)
{
    struct log w1 = {0}, w2 = {0};
    CHECK(jdom_write(root, wflags, to_log, &w1), "jdom_write failed");
    if (wflags & JDOM_WRITE_ASCII) {
        for (size_t i = 0; i < w1.n; ++i) CHECK((unsigned char)w1.p[i] < 0x80, "non-ASCII output");
    }
    struct jdom_error err;
    struct jdom_doc *d = jdom_parse(w1.p, w1.n, 0, &err);
    if (d == NULL) {
        fprintf(stderr, "written: %.*s\nerror %d at %zu\n", (int)(w1.n > 500 ? 500 : w1.n), w1.p,
                err.code, err.offset);
    }
    CHECK(d != NULL, "written JSON does not parse");
    CHECK(tree_equal(root, jdom_root(d), true), "round trip changed the tree");
    CHECK(jdom_write(jdom_root(d), wflags, to_log, &w2), "second jdom_write failed");
    CHECK(log_equal(&w1, &w2), "second write differs");
    size_t len;
    char *s = jdom_write_string(root, wflags, &len);
    CHECK(s != NULL && len == w1.n && memcmp(s, w1.p, len) == 0 && s[len] == 0,
          "jdom_write_string differs from jdom_write");
    jdom_free(s);
    jdom_doc_free(d);
    free(w1.p);
    free(w2.p);
}

/* c is a clone of v limited to `levels` more container levels; returns the
 * number of truncated containers */
static size_t check_clone(const struct jdom_value *v, const struct jdom_value *c, unsigned levels)
{
    bool container = jdom_type(v) == JDOM_ARRAY || jdom_type(v) == JDOM_OBJECT;
    if (container && levels == 0) {
        CHECK(jdom_is_null(c) && jdom_is_truncated(c), "container not truncated at the limit");
        CHECK(jdom_truncated_type(c) == jdom_type(v), "truncated null has the wrong type");
        CHECK(jdom_truncated_size(c) == v->len, "truncated null has the wrong size");
        return 1;
    }
    CHECK(jdom_type(v) == jdom_type(c), "clone has a different type");
    CHECK(jdom_is_truncated(c) == jdom_is_truncated(v), "clone changed a truncation mark");
    size_t n = 0;
    if (jdom_type(v) == JDOM_ARRAY) {
        CHECK(v->len == c->len, "clone has a different array size");
        for (uint32_t i = 0; i < v->len; ++i) n += check_clone(&v->u.items[i], &c->u.items[i], levels - 1);
    } else if (jdom_type(v) == JDOM_OBJECT) {
        CHECK(v->len == c->len, "clone has a different object size");
        for (uint32_t i = 0; i < v->len; ++i) {
            CHECK(key_eq(&v->u.members[i], &c->u.members[i]), "clone has a different key");
            n += check_clone(&v->u.members[i].value, &c->u.members[i].value, levels - 1);
        }
    } else {
        CHECK(tree_equal(v, c, false), "clone has a different scalar");
    }
    return n;
}

static void check_clones(const struct jdom_value *root, unsigned depth, unsigned policy)
{
    struct jdom_doc *c = jdom_clone(root, depth);
    CHECK(c != NULL, "jdom_clone failed");
    size_t n = check_clone(root, jdom_root(c), depth == JDOM_CLONE_ALL ? UINT32_MAX : depth);
    CHECK(n == jdom_doc_truncated(c), "wrong truncation count");
    if (policy == JDOM_DUP_KEEP_FIRST) check_lookups(jdom_root(c), true);
    struct jdom_doc *cc = jdom_clone(jdom_root(c), JDOM_CLONE_ALL);
    CHECK(cc != NULL && tree_equal(jdom_root(c), jdom_root(cc), false) &&
              jdom_doc_truncated(cc) == 0,
          "clone of a clone differs");
    /* a clone of each top-level child is a document of its own */
    const struct jdom_value *r = jdom_root(c);
    if (jdom_type(r) == JDOM_ARRAY && r->len > 0) {
        struct jdom_doc *sub = jdom_clone(&r->u.items[0], JDOM_CLONE_ALL);
        CHECK(sub != NULL && tree_equal(&r->u.items[0], jdom_root(sub), false), "subtree clone differs");
        jdom_doc_free(sub);
    }
    jdom_doc_free(cc);
    jdom_doc_free(c);
}

/* ----------------------------------------------------------- jdom parses */

struct dom_run {
    unsigned policy;
    unsigned clone_depth;
    bool checks;     /* per-document round-trip, clone, and lookup checks */
    struct log log;  /* the documents, walked */
};

static bool on_doc(void *cargo, const struct jdom_doc *doc)
{
    struct dom_run *r = cargo;
    walk(&r->log, jdom_root(doc));
    log_tag(&r->log, 'D');
    if (r->checks) {
        if (r->policy <= JDOM_DUP_KEEP_FIRST) check_lookups(jdom_root(doc), r->policy == JDOM_DUP_KEEP_FIRST);
        check_round_trip(jdom_root(doc), 0);
        check_round_trip(jdom_root(doc), JDOM_WRITE_PRETTY | JDOM_WRITE_ASCII);
        check_clones(jdom_root(doc), r->clone_depth, r->policy);
    }
    return true;
}

struct result {
    bool ok;
    struct jdom_error err;
    size_t documents, skipped;
};

static struct result dom_parse(struct dom_run *r, unsigned flags, const uint8_t *text, size_t sz,
                               size_t chunk)
{
    struct jdom_parser p;
    jdom_parser_init(&p, flags | r->policy, on_doc, r);
    if (chunk == 0) chunk = sz ? sz : 1;
    for (size_t ofs = 0; ofs < sz; ofs += chunk) {
        if (!jdom_parser_update(&p, (const char *)text + ofs, sz - ofs < chunk ? sz - ofs : chunk)) break;
    }
    struct result res;
    res.ok = jdom_parser_finish(&p);
    res.err = *jdom_parser_error(&p);
    res.documents = jdom_parser_documents(&p);
    res.skipped = jdom_parser_skipped(&p);
    CHECK(res.ok == (res.err.code == 0), "result disagrees with the error code");
    return res;
}

/* ---------------------------------------------------- duplicate policies */

static bool has_dup(const struct jdom_value *v)
{
    if (jdom_type(v) == JDOM_ARRAY) {
        for (uint32_t i = 0; i < v->len; ++i) if (has_dup(&v->u.items[i])) return true;
    } else if (jdom_type(v) == JDOM_OBJECT) {
        for (uint32_t i = 0; i < v->len; ++i) {
            if (has_dup(&v->u.members[i].value)) return true;
            for (uint32_t j = 0; j < i; ++j) {
                if (key_eq(&v->u.members[i], &v->u.members[j])) return true;
            }
        }
    }
    return false;
}

/* b is a (keep-all tree) with duplicates reduced to the first or last value
 * in the first one's position */
static bool dedup_equal(const struct jdom_value *a, const struct jdom_value *b, bool first)
{
    if (jdom_type(a) != jdom_type(b)) return false;
    if (jdom_type(a) == JDOM_ARRAY) {
        if (a->len != b->len) return false;
        for (uint32_t i = 0; i < a->len; ++i) {
            if (!dedup_equal(&a->u.items[i], &b->u.items[i], first)) return false;
        }
        return true;
    }
    if (jdom_type(a) != JDOM_OBJECT) return tree_equal(a, b, false);
    uint32_t k = 0; /* next member of b */
    for (uint32_t i = 0; i < a->len; ++i) {
        const struct jdom_member *m = &a->u.members[i];
        bool seen = false;
        for (uint32_t j = 0; j < i && !seen; ++j) seen = key_eq(&a->u.members[j], m);
        if (seen) continue;
        const struct jdom_member *pick = m;
        if (!first) {
            for (uint32_t j = i + 1; j < a->len; ++j) {
                if (key_eq(&a->u.members[j], m)) pick = &a->u.members[j];
            }
        }
        if (k >= b->len || !key_eq(&b->u.members[k], m) ||
            !dedup_equal(&pick->value, &b->u.members[k].value, first)) {
            return false;
        }
        ++k;
    }
    return k == b->len;
}

static void free_docs(jdom_doc_ptr_vector *v)
{
    for (size_t i = 0; i < jdom_doc_ptr_vector_size(v); ++i) jdom_doc_free(jdom_doc_ptr_vector_begin(v)[i]);
    jdom_doc_ptr_vector_fini(v);
}

static void check_policy(unsigned flags, unsigned policy, const uint8_t *text, size_t sz)
{
    jdom_doc_ptr_vector all, pol;
    jdom_doc_ptr_vector_init(&all);
    jdom_doc_ptr_vector_init(&pol);
    struct jdom_error ea, ep;
    bool oka = jdom_parse_all((const char *)text, sz, flags, &all, &ea);
    bool okp = jdom_parse_all((const char *)text, sz, flags | policy, &pol, &ep);
    size_t na = jdom_doc_ptr_vector_size(&all), np = jdom_doc_ptr_vector_size(&pol);
    struct jdom_doc **a = jdom_doc_ptr_vector_begin(&all), **p = jdom_doc_ptr_vector_begin(&pol);
    if (policy & JDOM_DUP_ERROR) {
        size_t first_dup = na;
        for (size_t i = 0; i < na && first_dup == na; ++i) if (has_dup(jdom_root(a[i]))) first_dup = i;
        if (first_dup < na) {
            CHECK(!okp && ep.code == jdom_err_duplicate_key && np == first_dup,
                  "error policy missed a duplicate key");
        } else {
            CHECK(np == na, "error policy changed the document count");
            if (oka) {
                CHECK(okp, "error policy failed without a duplicate");
            } else {
                /* the failed document may have had a duplicate before the error */
                CHECK(!okp && (ep.code == ea.code || ep.code == jdom_err_duplicate_key),
                      "error policy changed the error");
            }
        }
        for (size_t i = 0; i < np && i < na; ++i) {
            CHECK(tree_equal(jdom_root(a[i]), jdom_root(p[i]), false), "error policy changed a document");
        }
    } else {
        CHECK(oka == okp && ea.code == ep.code && ea.offset == ep.offset && na == np,
              "dedup policy changed the result");
        for (size_t i = 0; i < na; ++i) {
            CHECK(!has_dup(jdom_root(p[i])), "dedup policy left a duplicate");
            CHECK(dedup_equal(jdom_root(a[i]), jdom_root(p[i]), policy == JDOM_DUP_FIRST_WINS),
                  "dedup policy kept the wrong members");
        }
    }
    free_docs(&all);
    free_docs(&pol);
}

/* ----------------------------------------------------------------- driver */

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    unsigned flags = data[0];
    unsigned config = data[1];
    unsigned number = data[2];
    const uint8_t *text = data + 3;
    size_t sz = size - 3;
    size_t chunk = (config & 15) + 1;
    unsigned policy = ((config >> 4) & 7) << JDOM_DUP_SHIFT;
    unsigned clone_depth = number % 6;
    alloc_count = 0;
    alloc_fail_at = 0;

    /* 1: with keep-all, the trees match jstrm's events */
    struct sax_run sr = {{0}, {0}, 0};
    struct jstrm sp;
    jstrm_init(&sp, &sax, &sr, flags);
    jstrm_update(&sp, (const char *)text, sz);
    bool sax_ok = jstrm_finish(&sp);
    size_t sax_docs = jstrm_documents(&sp);
    struct dom_run keep = {JDOM_DUP_KEEP_LAST, clone_depth, true, {0}};
    struct result rk = dom_parse(&keep, flags, text, sz, 0);
    if (!log_equal(&sr.log, &keep.log)) {
        fprintf(stderr, "fuzz_jdom: trees differ from jstrm's events (%zu vs %zu log bytes)\n",
                keep.log.n, sr.log.n);
        abort();
    }
    CHECK(rk.ok == sax_ok, "jdom and jstrm disagree on success");
    CHECK(rk.documents == sax_docs, "jdom and jstrm disagree on the document count");
    CHECK(rk.skipped == sr.abandoned, "skipped count differs from abandoned documents");
    free(sr.log.p);
    free(sr.pending.p);

    /* 2: the given policy, whole and chunked, delivers the same documents */
    struct dom_run whole = {policy, clone_depth, policy != JDOM_DUP_KEEP_LAST, {0}};
    struct dom_run chunked = {policy, clone_depth, false, {0}};
    struct result rw = dom_parse(&whole, flags, text, sz, 0);
    struct result rc = dom_parse(&chunked, flags, text, sz, chunk);
    CHECK(log_equal(&whole.log, &chunked.log), "chunk size changed the documents");
    CHECK(rw.ok == rc.ok && rw.err.code == rc.err.code && rw.err.offset == rc.err.offset &&
              rw.err.line == rc.err.line && rw.err.col == rc.err.col &&
              rw.documents == rc.documents && rw.skipped == rc.skipped,
          "chunk size changed the result");
    if (policy == JDOM_DUP_KEEP_LAST) CHECK(log_equal(&whole.log, &keep.log), "repeat parse differs");
    free(keep.log.p);
    free(whole.log.p);
    free(chunked.log.p);

    /* 3: policies agree with the keep-all trees (recover mode drops documents
     * independently, so it is left to the checks above) */
    if (policy > JDOM_DUP_KEEP_FIRST && !(flags & JSTRM_RECOVER_LINES)) {
        check_policy(flags, policy, text, sz);
    }

    /* 4: allocation failure */
    if (config & 128) {
        jdom_doc_ptr_vector docs;
        jdom_doc_ptr_vector_init(&docs);
        struct jdom_error err;
        alloc_count = 0;
        alloc_fail_at = number + 1;
        alloc_failed = false;
        bool ok = jdom_parse_all((const char *)text, sz, flags | policy, &docs, &err);
        if (alloc_failed) {
            CHECK(!ok && err.code == jstrm_err_nomem, "allocation failure not reported as nomem");
        }
        /* clone and write may fail, but cleanly */
        if (jdom_doc_ptr_vector_size(&docs) > 0) {
            const struct jdom_value *root = jdom_root(jdom_doc_ptr_vector_begin(&docs)[0]);
            alloc_count = 0;
            alloc_fail_at = (number & 7) + 1;
            struct jdom_doc *c = jdom_clone(root, clone_depth);
            char *s = jdom_write_string(root, JDOM_WRITE_PRETTY, NULL);
            jdom_free(s);
            jdom_doc_free(c);
        }
        alloc_fail_at = 0;
        free_docs(&docs);
    }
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
    printf("fuzz_jdom_replay: %d inputs OK\n", n);
    return 0;
}
#endif
