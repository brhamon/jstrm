/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * jdom_test - unit tests for jdom.
 *
 * Usage: jdom_test [FILE...]
 *   Files named y_* must parse and survive a write/parse round trip with an
 *   identical tree; files named n_* must be rejected; others must merely not
 *   crash (the sanitizers check that).
 */
#include <inttypes.h>
#include <locale.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jdom.h"

/* -------------------------------------------------------------- allocation */

/* jstrm and jdom are compiled with their allocation hooks pointing here */
static long alloc_count;
static long alloc_fail_at; /* 0 = never */

void *test_malloc(size_t sz)
{
    if (++alloc_count == alloc_fail_at) return NULL;
    return malloc(sz);
}

void *test_realloc(void *p, size_t sz)
{
    if (++alloc_count == alloc_fail_at) return NULL;
    return realloc(p, sz);
}

void test_free(void *p) { free(p); }

/* ------------------------------------------------------------------ checks */

static int nbr_checks, nbr_failures;

static void fail(const char *name, const char *fmt, ...)
{
    va_list ap;
    ++nbr_failures;
    fprintf(stderr, "FAIL %s: ", name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

#define CHECK(name, cond)                                                     \
    do {                                                                      \
        ++nbr_checks;                                                         \
        if (!(cond)) fail(name, "%s (line %d)", #cond, __LINE__);             \
    } while (0)

static void check_str(const char *name, const char *got, const char *expect)
{
    ++nbr_checks;
    if (got == NULL || strcmp(got, expect) != 0) {
        fail(name, "\n  expected: %s\n  got:      %s", expect, got ? got : "(null)");
    }
}

/* ----------------------------------------------------------------- helpers */

/*
 * Parse json (one document) with flags and return its compact writing, or
 * "E<code>@<offset>" on failure. The result is a static buffer.
 */
static const char *dump(const char *json, unsigned flags)
{
    static char out[32768];
    struct jdom_error err;
    struct jdom_doc *doc = jdom_parse(json, strlen(json), flags, &err);
    if (doc == NULL) {
        snprintf(out, sizeof(out), "E%d@%zu", err.code, err.offset);
        return out;
    }
    char *s = jdom_write_string(jdom_root(doc), 0, NULL);
    snprintf(out, sizeof(out), "%s", s ? s : "(write failed)");
    jdom_free(s);
    jdom_doc_free(doc);
    return out;
}

/* trees are equal: same types and values (precision is not compared). With
 * nonfinite_as_null, a NaN or infinity in a matches a null in b (the writer
 * writes them as null). */
static bool tree_equal(const struct jdom_value *a, const struct jdom_value *b,
                       bool nonfinite_as_null)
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
            return memcmp(&a->u.d, &b->u.d, sizeof(double)) == 0 ||
                   (isnan(a->u.d) && isnan(b->u.d));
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
                if (ma->key_len != mb->key_len || memcmp(ma->key, mb->key, ma->key_len) != 0) {
                    return false;
                }
                if (!tree_equal(&ma->value, &mb->value, nonfinite_as_null)) return false;
            }
            return true;
        default: return true;
    }
}

/* ------------------------------------------------------------ accessors */

static void accessor_tests(void)
{
    const char *json = "{\"n\":null,\"t\":true,\"i\":-42,\"u\":18446744073709551615,"
                       "\"d\":2.50,\"s\":\"h\\u00e9\\u0000x\",\"a\":[10,20,30],\"o\":{\"k\":\"v\"},"
                       "\"e\":[],\"eo\":{}}";
    struct jdom_doc *doc = jdom_parse(json, strlen(json), 0, NULL);
    CHECK("parse", doc != NULL);
    if (doc == NULL) return;
    const struct jdom_value *r = jdom_root(doc);
    CHECK("root", jdom_type(r) == JDOM_OBJECT && jdom_object_size(r) == 10);
    CHECK("null", jdom_is_null(jdom_object_get(r, "n")));
    bool b = false;
    CHECK("bool", jdom_get_bool(jdom_object_get(r, "t"), &b) && b);
    int64_t i = 0;
    CHECK("int", jdom_get_int64(jdom_object_get(r, "i"), &i) && i == -42);
    uint64_t u = 0;
    CHECK("uint", jdom_get_uint64(jdom_object_get(r, "u"), &u) && u == UINT64_MAX);
    CHECK("uint is not int64", !jdom_get_int64(jdom_object_get(r, "u"), &i));
    CHECK("negative is not uint64", !jdom_get_uint64(jdom_object_get(r, "i"), &u));
    double d = 0;
    CHECK("double", jdom_get_double(jdom_object_get(r, "d"), &d) && d == 2.5);
    CHECK("precision", jdom_double_precision(jdom_object_get(r, "d")) == 3);
    CHECK("int as double", jdom_get_double(jdom_object_get(r, "i"), &d) && d == -42.0);
    size_t len = 0;
    const char *s = jdom_get_string(jdom_object_get(r, "s"), &len);
    CHECK("string", s != NULL && len == 5 && memcmp(s, "h\xc3\xa9\0x", 5) == 0 && s[5] == 0);
    const struct jdom_value *a = jdom_object_get(r, "a");
    CHECK("array", jdom_array_size(a) == 3);
    CHECK("array get", jdom_get_int64(jdom_array_get(a, 2), &i) && i == 30);
    CHECK("array get out of range", jdom_array_get(a, 3) == NULL);
    int64_t sum = 0;
    for (const struct jdom_value *p = jdom_array_begin(a); p != jdom_array_end(a); ++p) {
        sum += p->u.i;
    }
    CHECK("array iteration", sum == 60);
    const struct jdom_value *e = jdom_object_get(r, "e");
    CHECK("empty array", jdom_type(e) == JDOM_ARRAY && jdom_array_size(e) == 0 &&
                             jdom_array_begin(e) == jdom_array_end(e));
    const struct jdom_value *eo = jdom_object_get(r, "eo");
    CHECK("empty object", jdom_type(eo) == JDOM_OBJECT &&
                              jdom_object_begin(eo) == jdom_object_end(eo));
    size_t nmembers = 0;
    for (const struct jdom_member *m = jdom_object_begin(r); m != jdom_object_end(r); ++m) {
        ++nmembers;
    }
    CHECK("object iteration", nmembers == 10);
    CHECK("nested", strcmp(jdom_get_string(jdom_object_get(jdom_object_get(r, "o"), "k"), NULL),
                           "v") == 0);
    CHECK("missing key", jdom_object_get(r, "nope") == NULL);
    CHECK("getn with NUL", jdom_object_getn(r, "s\0", 1) != NULL);

    /* NULL-safety and wrong types */
    CHECK("NULL chain", jdom_object_get(jdom_array_get(jdom_object_get(r, "x"), 1), "y") == NULL);
    CHECK("type of NULL", jdom_type(NULL) == JDOM_MISSING);
    CHECK("NULL bool", !jdom_get_bool(NULL, &b) && !jdom_is_null(NULL));
    CHECK("NULL string", jdom_get_string(NULL, &len) == NULL);
    CHECK("string is not array", jdom_array_size(jdom_object_get(r, "s")) == 0 &&
                                     jdom_array_begin(jdom_object_get(r, "s")) == NULL);
    CHECK("array is not object", jdom_object_get(a, "k") == NULL);
    CHECK("int is not string", jdom_get_string(jdom_object_get(r, "i"), NULL) == NULL);
    CHECK("precision of int", jdom_double_precision(jdom_object_get(r, "i")) == -1);
    CHECK("doc accessors", jdom_doc_index(doc) == 0 && jdom_doc_warnings(doc) == 0 &&
                               jdom_doc_memory(doc) > 0 && jdom_doc_truncated(doc) == 0);
    jdom_doc_free(doc);
    jdom_doc_free(NULL);
}

static void number_tests(void)
{
    static const struct {
        const char *json;
        int ok_i64, ok_u64;
        int64_t i;
        uint64_t u;
    } nums[] = {
        {"9007199254740993", 1, 1, 9007199254740993LL, 9007199254740993ULL},
        {"-9223372036854775808", 1, 0, INT64_MIN, 0},
        {"9223372036854775808", 0, 1, 0, 9223372036854775808ULL},
        {"1e3", 1, 1, 1000, 1000},
        {"-0.0", 1, 1, 0, 0},
        {"2.5", 0, 0, 0, 0},
        {"-1", 1, 0, -1, 0},
        {"9.2233720368547758e18", 0, 1, 0, 9223372036854775808ULL}, /* 2^63 */
        {"1.8446744073709552e19", 0, 0, 0, 0},                       /* 2^64 */
        {"-9.2233720368547758e18", 1, 0, INT64_MIN, 0},             /* -2^63 */
    };
    for (size_t k = 0; k < sizeof(nums) / sizeof(nums[0]); ++k) {
        struct jdom_doc *doc = jdom_parse(nums[k].json, strlen(nums[k].json), 0, NULL);
        int64_t i = 0;
        uint64_t u = 0;
        bool oi = jdom_get_int64(jdom_root(doc), &i), ou = jdom_get_uint64(jdom_root(doc), &u);
        ++nbr_checks;
        if (oi != nums[k].ok_i64 || ou != nums[k].ok_u64 || (oi && i != nums[k].i) ||
            (ou && u != nums[k].u)) {
            fail("number conversion", "%s: int64 %d %" PRId64 ", uint64 %d %" PRIu64, nums[k].json,
                 oi, i, ou, u);
        }
        jdom_doc_free(doc);
    }
}

/* -------------------------------------------------------------- duplicates */

static void duplicate_tests(void)
{
    const char *json = "{\"a\":1,\"b\":2,\"a\":[3],\"c\":4,\"a\":5}";
    check_str("dup keep (all members)", dump(json, JDOM_DUP_KEEP_LAST),
              "{\"a\":1,\"b\":2,\"a\":[3],\"c\":4,\"a\":5}");
    check_str("dup last wins", dump(json, JDOM_DUP_LAST_WINS), "{\"a\":5,\"b\":2,\"c\":4}");
    check_str("dup first wins", dump(json, JDOM_DUP_FIRST_WINS), "{\"a\":1,\"b\":2,\"c\":4}");
    check_str("dup error", dump(json, JDOM_DUP_ERROR), "E100@16");
    check_str("dup error (1xx)", dump(json, 7u << JDOM_DUP_SHIFT), "E100@16");
    check_str("dup: dropped value must still be valid", dump("{\"a\":1,\"a\":[x]}", JDOM_DUP_FIRST_WINS),
              "E7@12");
    check_str("dup: nested objects are separate", dump("{\"a\":{\"a\":1},\"b\":{\"a\":2}}", JDOM_DUP_ERROR),
              "{\"a\":{\"a\":1},\"b\":{\"a\":2}}");

    /* lookups with keep-all */
    struct jdom_doc *d = jdom_parse(json, strlen(json), JDOM_DUP_KEEP_LAST, NULL);
    int64_t i = 0;
    CHECK("keep-last lookup", jdom_get_int64(jdom_object_get(jdom_root(d), "a"), &i) && i == 5);
    CHECK("keep-last pointer", jdom_get_int64(jdom_pointer(jdom_root(d), "/a"), &i) && i == 5);
    jdom_doc_free(d);
    d = jdom_parse(json, strlen(json), JDOM_DUP_KEEP_FIRST, NULL);
    CHECK("keep-first lookup", jdom_get_int64(jdom_object_get(jdom_root(d), "a"), &i) && i == 1);
    CHECK("keep-first pointer", jdom_get_int64(jdom_pointer(jdom_root(d), "/a"), &i) && i == 1);
    struct jdom_doc *c = jdom_clone(jdom_root(d), JDOM_CLONE_ALL);
    CHECK("clone keeps the lookup policy",
          jdom_get_int64(jdom_object_get(jdom_root(c), "a"), &i) && i == 1);
    jdom_doc_free(c);
    jdom_doc_free(d);

    /* large objects use a hash index: 100 distinct keys, then duplicates */
    char big[8192], expect_last[8192], expect_first[8192];
    size_t n = 0, nl = 0, nf = 0;
    n += (size_t)snprintf(big + n, sizeof(big) - n, "{");
    nl += (size_t)snprintf(expect_last + nl, sizeof(expect_last) - nl, "{");
    nf += (size_t)snprintf(expect_first + nf, sizeof(expect_first) - nf, "{");
    for (int k = 0; k < 100; ++k) {
        n += (size_t)snprintf(big + n, sizeof(big) - n, "%s\"k%d\":%d", k ? "," : "", k, k);
        int last = k % 7 == 0 ? 1000 + k : k;
        nl += (size_t)snprintf(expect_last + nl, sizeof(expect_last) - nl, "%s\"k%d\":%d",
                               k ? "," : "", k, last);
        nf += (size_t)snprintf(expect_first + nf, sizeof(expect_first) - nf, "%s\"k%d\":%d",
                               k ? "," : "", k, k);
    }
    for (int k = 0; k < 100; k += 7) {
        n += (size_t)snprintf(big + n, sizeof(big) - n, ",\"k%d\":%d", k, 1000 + k);
    }
    snprintf(big + n, sizeof(big) - n, "}");
    snprintf(expect_last + nl, sizeof(expect_last) - nl, "}");
    snprintf(expect_first + nf, sizeof(expect_first) - nf, "}");
    check_str("large object, last wins", dump(big, JDOM_DUP_LAST_WINS), expect_last);
    check_str("large object, first wins", dump(big, JDOM_DUP_FIRST_WINS), expect_first);
    char e[32];
    /* the first duplicate is k0, reported at the colon after it */
    size_t colon = (size_t)(strstr(big, ",\"k0\":1000") - big) + strlen(",\"k0\"");
    snprintf(e, sizeof(e), "E100@%zu", colon);
    check_str("large object, error", dump(big, JDOM_DUP_ERROR), e);
    struct jdom_doc *bd = jdom_parse(big, strlen(big), JDOM_DUP_KEEP_LAST, NULL);
    CHECK("large object, keep all", jdom_object_size(jdom_root(bd)) == 115);
    jdom_doc_free(bd);
}

/* ------------------------------------------------------------ JSON Pointer */

static void pointer_tests(void)
{
    /* RFC 6901 section 5 */
    const char *json = "{\"foo\":[\"bar\",\"baz\"],\"\":0,\"a/b\":1,\"c%d\":2,\"e^f\":3,\"g|h\":4,"
                       "\"i\\\\j\":5,\"k\\\"l\":6,\" \":7,\"m~n\":8}";
    struct jdom_doc *doc = jdom_parse(json, strlen(json), 0, NULL);
    const struct jdom_value *r = jdom_root(doc);
    CHECK("pointer ''", jdom_pointer(r, "") == r);
    char *s = jdom_write_string(jdom_pointer(r, "/foo"), 0, NULL);
    check_str("pointer /foo", s, "[\"bar\",\"baz\"]");
    jdom_free(s);
    check_str("pointer /foo/0", jdom_get_string(jdom_pointer(r, "/foo/0"), NULL), "bar");
    static const struct {
        const char *ptr;
        int64_t expect;
    } ints[] = {{"/", 0},     {"/a~1b", 1}, {"/c%d", 2}, {"/e^f", 3},
                {"/g|h", 4},  {"/i\\j", 5}, {"/k\"l", 6}, {"/ ", 7}, {"/m~0n", 8}};
    for (size_t k = 0; k < sizeof(ints) / sizeof(ints[0]); ++k) {
        int64_t v = -1;
        ++nbr_checks;
        if (!jdom_get_int64(jdom_pointer(r, ints[k].ptr), &v) || v != ints[k].expect) {
            fail("RFC 6901 example", "%s gave %" PRId64, ints[k].ptr, v);
        }
    }
    CHECK("no leading slash", jdom_pointer(r, "foo") == NULL);
    CHECK("bad escape", jdom_pointer(r, "/m~2n") == NULL && jdom_pointer(r, "/m~") == NULL);
    CHECK("index out of range", jdom_pointer(r, "/foo/2") == NULL);
    CHECK("leading zero", jdom_pointer(r, "/foo/01") == NULL);
    CHECK("dash", jdom_pointer(r, "/foo/-") == NULL);
    CHECK("negative", jdom_pointer(r, "/foo/-1") == NULL);
    CHECK("empty index", jdom_pointer(r, "/foo/") == NULL);
    CHECK("into a scalar", jdom_pointer(r, "/foo/0/x") == NULL);
    CHECK("huge index", jdom_pointer(r, "/foo/99999999999999999999999") == NULL);
    CHECK("NULL root", jdom_pointer(NULL, "") == NULL);
    CHECK("pointern stops at len", jdom_pointern(r, "/foo/1/zzz", 6) != NULL);
    jdom_doc_free(doc);
}

/* ------------------------------------------------------------------ cloning */

static void clone_tests(void)
{
    const char *json = "{\"id\":7,\"tags\":[\"a\"],\"owner\":{\"name\":\"x\",\"roles\":[1]}}";
    struct jdom_doc *doc = jdom_parse(json, strlen(json), 0, NULL);
    const struct jdom_value *r = jdom_root(doc);
    static const struct {
        unsigned depth;
        const char *expect;
        size_t truncated;
    } cases[] = {
        {JDOM_CLONE_ALL, "{\"id\":7,\"tags\":[\"a\"],\"owner\":{\"name\":\"x\",\"roles\":[1]}}", 0},
        {3, "{\"id\":7,\"tags\":[\"a\"],\"owner\":{\"name\":\"x\",\"roles\":[1]}}", 0},
        {2, "{\"id\":7,\"tags\":[\"a\"],\"owner\":{\"name\":\"x\",\"roles\":null}}", 1},
        {1, "{\"id\":7,\"tags\":null,\"owner\":null}", 2},
    };
    for (size_t k = 0; k < sizeof(cases) / sizeof(cases[0]); ++k) {
        struct jdom_doc *c = jdom_clone(r, cases[k].depth);
        char *s = jdom_write_string(jdom_root(c), 0, NULL);
        check_str("clone", s, cases[k].expect);
        CHECK("clone count", jdom_doc_truncated(c) == cases[k].truncated);
        CHECK("clone memory", jdom_doc_memory(c) > 0);
        jdom_free(s);
        jdom_doc_free(c);
    }
    struct jdom_doc *c = jdom_clone(r, 1);
    const struct jdom_value *tags = jdom_object_get(jdom_root(c), "tags");
    const struct jdom_value *owner = jdom_object_get(jdom_root(c), "owner");
    CHECK("truncated is null", jdom_is_null(tags) && jdom_is_truncated(tags));
    CHECK("truncated type", jdom_truncated_type(tags) == JDOM_ARRAY &&
                                jdom_truncated_type(owner) == JDOM_OBJECT);
    CHECK("truncated size", jdom_truncated_size(tags) == 1 && jdom_truncated_size(owner) == 2);
    CHECK("real null is not truncated", !jdom_is_truncated(jdom_object_get(r, "id")) &&
                                            jdom_truncated_type(jdom_object_get(r, "id")) ==
                                                JDOM_MISSING);
    /* a clone of a clone keeps the marks */
    struct jdom_doc *cc = jdom_clone(jdom_root(c), JDOM_CLONE_ALL);
    CHECK("clone of clone", jdom_is_truncated(jdom_object_get(jdom_root(cc), "owner")) &&
                                jdom_doc_truncated(cc) == 0);
    jdom_doc_free(cc);
    jdom_doc_free(c);
    /* subtree and scalar clones */
    c = jdom_clone(jdom_pointer(r, "/owner/roles"), 1);
    char *s = jdom_write_string(jdom_root(c), 0, NULL);
    check_str("subtree clone", s, "[1]");
    jdom_free(s);
    jdom_doc_free(c);
    c = jdom_clone(jdom_pointer(r, "/owner/name"), 1);
    check_str("scalar clone", jdom_get_string(jdom_root(c), NULL), "x");
    jdom_doc_free(c);
    CHECK("clone NULL", jdom_clone(NULL, 0) == NULL);
    jdom_doc_free(doc);
}

/* ------------------------------------------------------------------ writer */

static bool stop_writer(void *cargo, const char *b, size_t n)
{
    (void)cargo, (void)b, (void)n;
    return false;
}

static void writer_tests(void)
{
    check_str("escapes", dump("\"q\\\"b\\\\s/\\b\\f\\n\\r\\t\\u0001\\u001f\\u007f\"", 0),
              "\"q\\\"b\\\\s/\\b\\f\\n\\r\\t\\u0001\\u001f\x7f\"");
    check_str("non-ASCII raw", dump("\"\\u00e9\\ud83d\\ude00\"", 0), "\"\xc3\xa9\xf0\x9f\x98\x80\"");
    struct jdom_doc *d = jdom_parse("\"\\u00e9\\ud83d\\ude00\\u2028\"", 26, 0, NULL);
    char *s = jdom_write_string(jdom_root(d), JDOM_WRITE_ASCII, NULL);
    check_str("ASCII", s, "\"\\u00e9\\ud83d\\ude00\\u2028\"");
    jdom_free(s);
    jdom_doc_free(d);
    check_str("doubles", dump("[2.50,0.0,-0.0,1e2,1E-7,100.0,0.1,1.7976931348623157e308,5e-324]", 0),
              "[2.5,0.0,-0.0,1e+02,1e-07,100.0,0.1,1.7976931348623157e+308,5e-324]");
    check_str("big ints", dump("[18446744073709551615,-9223372036854775808,123456789012345678901]", 0),
              "[18446744073709551615,-9223372036854775808,1.2345678901234568e+20]");
    check_str("NaN and Infinity as null", dump("[NaN,-Infinity,1e999]", JSTRM_ALLOW_NAN_INF),
              "[null,null,null]");
    check_str("empty containers", dump("[[],{},[{}]]", 0), "[[],{},[{}]]");
    check_str("literals", dump("[true,false,null]", 0), "[true,false,null]");
    d = jdom_parse("{\"a\":[1,{\"b\":[]}],\"c\":{}}", 25, 0, NULL);
    s = jdom_write_string(jdom_root(d), JDOM_WRITE_PRETTY, NULL);
    check_str("pretty", s, "{\n  \"a\": [\n    1,\n    {\n      \"b\": []\n    }\n  ],\n  \"c\": {}\n}");
    jdom_free(s);
    CHECK("write stops when the callback says so", !jdom_write(jdom_root(d), 0, stop_writer, NULL));
    CHECK("write NULL", !jdom_write(NULL, 0, stop_writer, NULL) &&
                            jdom_write_string(NULL, 0, NULL) == NULL);
    jdom_doc_free(d);
    /* long strings and output larger than the writer's buffer */
    char big[20000];
    big[0] = '"';
    for (int k = 1; k < 19000; ++k) big[k] = (char)('a' + k % 26);
    big[19000] = '"';
    big[19001] = 0;
    check_str("long string", dump(big, 0), big);
}

/* -------------------------------------------------- streaming documents */

struct collect {
    char out[8192];
    size_t n;
    bool stop_after_first;
};

static bool collect_doc(void *cargo, const struct jdom_match *m)
{
    const struct jdom_doc *doc = m->doc;
    struct collect *c = cargo;
    char *s = jdom_write_string(jdom_root(doc), 0, NULL);
    c->n += (size_t)snprintf(c->out + c->n, sizeof(c->out) - c->n, "%zu:%s%s ",
                             jdom_doc_index(doc), s ? s : "?",
                             jdom_doc_warnings(doc) ? "(w)" : "");
    jdom_free(s);
    return !c->stop_after_first;
}

/* parse with the streaming parser at every chunk size; all must agree */
static const char *stream(const char *name, const char *json, unsigned flags)
{
    static char first[8300];
    size_t sz = strlen(json);
    for (size_t chunk = 0; chunk <= sz; ++chunk) {
        struct collect c;
        memset(&c, 0, sizeof(c));
        struct jdom_parser p;
        jdom_parser_init(&p, flags);
        jdom_parser_match(&p, ".", 0, collect_doc, &c, NULL);
        size_t step = chunk ? chunk : (sz ? sz : 1);
        for (size_t ofs = 0; ofs < sz; ofs += step) {
            if (!jdom_parser_update(&p, json + ofs, sz - ofs < step ? sz - ofs : step)) break;
        }
        bool ok = jdom_parser_finish(&p);
        char result[8300];
        snprintf(result, sizeof(result), "%s%s E%d skipped=%zu", c.out, ok ? "OK" : "FAIL",
                 jdom_parser_error(&p)->code, jdom_parser_skipped(&p));
        if (chunk == 0) {
            memcpy(first, result, sizeof(first));
        } else if (strcmp(result, first) != 0) {
            fail(name, "chunk size %zu differs:\n  whole: %s\n  chunk: %s", chunk, first, result);
            break;
        }
    }
    return first;
}

static void stream_tests(void)
{
    check_str("single", stream("single", "[1]", 0), "0:[1] OK E0 skipped=0");
    check_str("multi", stream("multi", "[1] {\"a\":2} \"s\" 3 4", JSTRM_MULTI_VALUE),
              "0:[1] 1:{\"a\":2} 2:\"s\" 3:3 4:4 OK E0 skipped=0");
    check_str("multi empty", stream("multi empty", "  ", JSTRM_MULTI_VALUE), "OK E0 skipped=0");
    check_str("jsonl", stream("jsonl", "{\"a\":1}\n[2]\n\n3\n", JSTRM_JSONL),
              "0:{\"a\":1} 1:[2] 2:3 OK E0 skipped=0");
    check_str("recover", stream("recover", "[1]\n[2,x]\n{\"a\":1,\"a\":2}\n[\"\xff\"]\n[3",
                                JSTRM_RECOVER_LINES | JDOM_DUP_ERROR),
              "0:[1] 1:[\"\xef\xbf\xbd\"](w) OK E0 skipped=3");
    check_str("syntax error", stream("syntax error", "[1] [2,]", JSTRM_MULTI_VALUE),
              "0:[1] FAIL E7 skipped=0");
    check_str("JSON5", stream("JSON5", "{a:0x10,b:'s',c:[1,],}", JSTRM_JSON5),
              "0:{\"a\":16,\"b\":\"s\",\"c\":[1]} OK E0 skipped=0");

    /* the callback stops the parse */
    struct collect c;
    memset(&c, 0, sizeof(c));
    c.stop_after_first = true;
    struct jdom_parser p;
    jdom_parser_init(&p, JSTRM_MULTI_VALUE);
    jdom_parser_match(&p, ".", 0, collect_doc, &c, NULL);
    jdom_parser_update(&p, "[1] [2] [3]", 11);
    CHECK("stopped", !jdom_parser_finish(&p) && jdom_parser_error(&p)->code == jstrm_err_cancel &&
                         jdom_parser_documents(&p) == 1);
    /* string limit */
    memset(&c, 0, sizeof(c));
    jdom_parser_init(&p, 0);
    jdom_parser_match(&p, ".", 0, collect_doc, &c, NULL);
    jdom_parser_set_max_string(&p, 3);
    jdom_parser_update(&p, "[\"abcd\"]", 8);
    CHECK("max string", !jdom_parser_finish(&p) &&
                            jdom_parser_error(&p)->code == jstrm_err_str_too_long);
    /* error positions come from jstrm */
    struct jdom_error err;
    CHECK("error position", jdom_parse("[1,\n x]", 7, 0, &err) == NULL &&
                                err.code == jstrm_err_syntax && err.offset == 5 && err.line == 2 &&
                                err.col == 2 && err.message[0] != 0);
    CHECK("error position, CRLF", jdom_parse("[1,\r\n x]", 8, 0, &err) == NULL &&
                                      err.code == jstrm_err_syntax && err.offset == 6 &&
                                      err.line == 2 && err.col == 2);
    check_str("CRLF input", dump("{\r\n  \"a\": [1,\r\n    2.5]\r\n}\r\n", 0), "{\"a\":[1,2.5]}");
    CHECK("flags rejected", jdom_parse("1", 1, JSTRM_JSONL, &err) == NULL &&
                                err.code == jdom_err_flags);
    CHECK("strerror", strcmp(jdom_strerror(jdom_err_duplicate_key), "duplicate object key") == 0 &&
                          strcmp(jdom_strerror(jstrm_err_syntax), "syntax error") == 0);
}

static bool count_docs(void *cargo, const struct jdom_match *m)
{
    (void)m;
    ++*(int *)cargo;
    return true;
}

static bool discard_out(void *cargo, const char *bytes, size_t n)
{
    (void)cargo;
    (void)bytes;
    (void)n;
    return true;
}

/* reserved flag bits fail cleanly instead of being ignored */
static void reserved_flag_tests(void)
{
    struct jdom_error err;
    /* jdom's bits 19-31 */
    static const unsigned jdom_bits[] = {1u << 19, 1u << 31, JDOM_DUP_LAST_WINS | (1u << 24)};
    for (size_t i = 0; i < sizeof(jdom_bits) / sizeof(jdom_bits[0]); ++i) {
        struct jdom_doc *d = jdom_parse("[1]", 3, jdom_bits[i], &err);
        CHECK("reserved jdom bits: jdom_parse", d == NULL && err.code == jdom_err_flags);
        jdom_doc_free(d);
        int n = 0;
        struct jdom_parser p;
        jdom_parser_init(&p, jdom_bits[i] | JSTRM_RECOVER_LINES);
        jdom_parser_match(&p, ".", 0, count_docs, &n, NULL);
        bool updated = jdom_parser_update(&p, "1\n2\n", 4);
        bool finished = jdom_parser_finish(&p);
        CHECK("reserved jdom bits: parser", !updated && !finished && n == 0 &&
                                                jdom_parser_error(&p)->code == jdom_err_flags);
    }
    /* jstrm's bits 8-15, through jdom: fatal even when recovering lines */
    struct jdom_doc **docs;
    size_t ndocs;
    bool ok = jdom_parse_all("1\n2\n", 4, JSTRM_RECOVER_LINES | (1u << 12), &docs, &ndocs, &err);
    CHECK("reserved jstrm bits: parse_all", !ok && err.code == jstrm_err_flags && ndocs == 0 &&
                                                docs == NULL);
    /* writer bits 14-31, and the unused NONFINITE value */
    struct jdom_doc *d = jdom_parse("[1]", 3, 0, NULL);
    static const unsigned write_bits[] = {1u << 14, 1u << 31, 3u << 7};
    for (size_t i = 0; i < sizeof(write_bits) / sizeof(write_bits[0]); ++i) {
        CHECK("reserved writer bits: write_string", jdom_write_string(jdom_root(d), write_bits[i], NULL) == NULL);
        struct jdom_writer w;
        jdom_writer_init(&w, write_bits[i], discard_out, NULL);
        CHECK("reserved writer bits: begin", !jdom_writer_begin_array(&w));
        CHECK("reserved writer bits: finish", !jdom_writer_finish(&w));
    }
    char *s = jdom_write_string(jdom_root(d), 0x3fffu & ~JDOM_WRITE_NONFINITE_MASK, NULL);
    CHECK("all known writer bits", s != NULL);
    jdom_free(s);
    jdom_doc_free(d);
}

/* free what jdom_parse_all returned: each document, then the array */
static void free_docs(struct jdom_doc **docs, size_t n)
{
    for (size_t k = 0; k < n; ++k) jdom_doc_free(docs[k]);
    jdom_free(docs);
}

static void parse_all_tests(void)
{
    struct jdom_doc **docs;
    size_t ndocs;
    /* a big document (its arena is handed over) between small ones (cloned) */
    static char json[300000];
    size_t n = (size_t)snprintf(json, sizeof(json), "[1] [");
    for (int k = 0; k < 20000; ++k) n += (size_t)snprintf(json + n, sizeof(json) - n, "%d,", k);
    n += (size_t)snprintf(json + n, sizeof(json) - n, "0] {\"s\":\"x\"}");
    struct jdom_error err;
    bool ok = jdom_parse_all(json, n, 0, &docs, &ndocs, &err);
    CHECK("parse_all", ok && ndocs == 3 && err.code == 0);
    if (ndocs == 3) {
        struct jdom_doc **d = docs;
        CHECK("parse_all docs", jdom_array_size(jdom_root(d[0])) == 1 &&
                                    jdom_array_size(jdom_root(d[1])) == 20001 &&
                                    jdom_doc_index(d[2]) == 2);
        int64_t v = 0;
        CHECK("parse_all big doc", jdom_get_int64(jdom_array_get(jdom_root(d[1]), 19999), &v) &&
                                       v == 19999);
    }
    free_docs(docs, ndocs);
    ok = jdom_parse_all("1 2 x", 5, 0, &docs, &ndocs, &err);
    CHECK("parse_all keeps documents before an error",
          !ok && ndocs == 2 && err.code == jstrm_err_syntax);
    free_docs(docs, ndocs);
    /* JSON Lines written on Windows */
    ok = jdom_parse_all("{\"a\":1}\r\n\r\n[2]\r\n", 16, JSTRM_JSONL, &docs, &ndocs, &err);
    CHECK("parse_all JSON Lines with CRLF",
          ok && ndocs == 2 && jdom_type(jdom_root(docs[1])) == JDOM_ARRAY);
    free_docs(docs, ndocs);
    /* no documents: a NULL array; and an error before the first document */
    ok = jdom_parse_all("  \n ", 4, 0, &docs, &ndocs, &err);
    CHECK("parse_all of nothing", ok && ndocs == 0 && docs == NULL);
    ok = jdom_parse_all("x", 1, 0, &docs, &ndocs, &err);
    CHECK("parse_all fails before any document", !ok && ndocs == 0 && docs == NULL);
}

/* ------------------------------------------------------ allocation failure */

static void alloc_failure_tests(void)
{
    static char json[200000];
    size_t n = (size_t)snprintf(json, sizeof(json), "{\"big\":[");
    for (int k = 0; k < 6000; ++k) {
        n += (size_t)snprintf(json + n, sizeof(json) - n, "%s{\"k%d\":\"value %d\"}", k ? "," : "",
                              k, k);
    }
    n += (size_t)snprintf(json + n, sizeof(json) - n, "],\"d\":{");
    for (int k = 0; k < 40; ++k) {
        n += (size_t)snprintf(json + n, sizeof(json) - n, "%s\"x%d\":%d", k ? "," : "", k, k);
    }
    n += (size_t)snprintf(json + n, sizeof(json) - n, "}}");
    for (int phase = 0; phase < 3; ++phase) {
        /* 0: jdom_parse (dup checking, so the hash index allocates too)
         * 1: jdom_parse_all  2: clone and write */
        alloc_count = 0;
        alloc_fail_at = 0;
        struct jdom_doc *base = jdom_parse(json, n, JDOM_DUP_ERROR, NULL);
        long total = 0;
        if (phase == 0) {
            total = alloc_count;
        } else if (phase == 1) {
            struct jdom_doc **docs;
            size_t ndocs;
            alloc_count = 0;
            jdom_parse_all(json, n, 0, &docs, &ndocs, NULL);
            total = alloc_count;
            free_docs(docs, ndocs);
        } else {
            alloc_count = 0;
            struct jdom_doc *c = jdom_clone(jdom_root(base), 2);
            char *s = jdom_write_string(jdom_root(base), JDOM_WRITE_PRETTY, NULL);
            total = alloc_count;
            jdom_free(s);
            jdom_doc_free(c);
        }
        CHECK("alloc baseline", total > 0 && base != NULL);
        if (getenv("JDOM_TEST_VERBOSE")) printf("allocation phase %d: %ld allocations\n", phase, total);
        for (long k = 1; k <= total; ++k) {
            alloc_count = 0;
            alloc_fail_at = k;
            bool failed_cleanly;
            if (phase == 0) {
                struct jdom_error err;
                struct jdom_doc *d = jdom_parse(json, n, JDOM_DUP_ERROR, &err);
                failed_cleanly = d == NULL && err.code == jstrm_err_nomem;
                jdom_doc_free(d);
            } else if (phase == 1) {
                struct jdom_doc **docs;
                size_t ndocs;
                struct jdom_error err;
                bool ok = jdom_parse_all(json, n, 0, &docs, &ndocs, &err);
                failed_cleanly = !ok && err.code == jstrm_err_nomem;
                alloc_fail_at = 0; /* freeing doesn't allocate, but be sure */
                free_docs(docs, ndocs);
            } else {
                struct jdom_doc *c = jdom_clone(jdom_root(base), 2);
                char *s = c ? jdom_write_string(jdom_root(base), JDOM_WRITE_PRETTY, NULL) : NULL;
                failed_cleanly = c == NULL || s == NULL;
                jdom_free(s);
                jdom_doc_free(c);
            }
            ++nbr_checks;
            if (!failed_cleanly) {
                fail("allocation failure", "phase %d, allocation %ld of %ld", phase, k, total);
            }
        }
        alloc_fail_at = 0;
        jdom_doc_free(base);
    }
}

/* ---------------------------------------------------------- modification */

/* v's compact writing, in a static buffer */
static const char *wr(const struct jdom_value *v, unsigned flags)
{
    static char out[32768];
    char *s = jdom_write_string(v, flags, NULL);
    snprintf(out, sizeof(out), "%s", s ? s : "(write failed)");
    jdom_free(s);
    return out;
}

static void modify_tests(void)
{
    /* building from scratch */
    struct jdom_doc *doc = jdom_doc_new(0);
    struct jdom_value *root = jdom_mut(doc, jdom_root(doc));
    CHECK("new doc root is null", root != NULL && jdom_is_null(root));
    check_str("empty doc", wr(root, 0), "null");
    bool ok = jdom_set_object(doc, root) &&
              jdom_set_string(doc, jdom_object_put(doc, root, "name"), "widget", 6) &&
              jdom_set_array(doc, jdom_object_put(doc, root, "tags"));
    struct jdom_value *tags = jdom_mut(doc, jdom_object_get(root, "tags"));
    ok = ok && jdom_set_int64(doc, jdom_array_append(doc, tags), 7);
    CHECK("build chain", ok);
    check_str("built", wr(root, 0), "{\"name\":\"widget\",\"tags\":[7]}");
    /* every scalar setter */
    struct jdom_value *v = jdom_object_put(doc, root, "x");
    CHECK("set null", jdom_set_null(doc, v) && jdom_is_null(v));
    CHECK("set bool", jdom_set_bool(doc, v, true) && jdom_type(v) == JDOM_BOOL);
    CHECK("set int", jdom_set_int64(doc, v, INT64_MIN) && jdom_type(v) == JDOM_INT);
    CHECK("set uint small is int", jdom_set_uint64(doc, v, 5) && jdom_type(v) == JDOM_INT);
    CHECK("set uint big", jdom_set_uint64(doc, v, UINT64_MAX) && jdom_type(v) == JDOM_UINT);
    CHECK("set double", jdom_set_double(doc, v, 0.1) && jdom_type(v) == JDOM_DOUBLE &&
                            jdom_double_precision(v) == 0);
    check_str("double shortest", wr(v, 0), "0.1");
    jdom_set_double(doc, v, 1.0 / 3);
    check_str("double 1/3", wr(v, 0), "0.3333333333333333");
    jdom_set_double(doc, v, 100);
    check_str("double integral", wr(v, 0), "100.0");
    jdom_set_double(doc, v, 1e300);
    check_str("double large", wr(v, 0), "1e+300");
    jdom_set_double(doc, v, -0.0);
    check_str("double -0", wr(v, 0), "-0.0");
    CHECK("string with NUL", jdom_set_string(doc, v, "a\0b", 3));
    check_str("string with NUL written", wr(v, 0), "\"a\\u0000b\"");
    CHECK("empty string, NULL pointer", jdom_set_string(doc, v, NULL, 0));
    check_str("empty string", wr(v, 0), "\"\"");
    CHECK("invalid UTF-8 rejected", !jdom_set_string(doc, v, "\xc0\x80", 2) &&
                                        !jdom_set_string(doc, v, "\xed\xa0\x80", 3) &&
                                        !jdom_set_string(doc, v, "\xf4\x90\x80\x80", 4) &&
                                        !jdom_set_string(doc, v, "\xe2\x82", 2) &&
                                        !jdom_set_string(doc, v, "\x80", 1));
    check_str("failed set leaves value", wr(v, 0), "\"\"");
    CHECK("valid UTF-8 accepted", jdom_set_string(doc, v, "\xf0\x9f\x98\x80\xc3\xa9\xef\xbf\xbf", 9));
    CHECK("NULL string with length", !jdom_set_string(doc, v, NULL, 1));
    CHECK("invalid key rejected", jdom_object_put(doc, root, "\xff") == NULL);
    /* NULL and wrong types */
    CHECK("NULL doc", !jdom_set_null(NULL, root) && jdom_array_append(NULL, tags) == NULL);
    CHECK("NULL value", !jdom_set_int64(doc, NULL, 1) && jdom_array_append(doc, NULL) == NULL &&
                            jdom_object_put(doc, NULL, "a") == NULL &&
                            jdom_object_remove(doc, NULL, "a") == 0);
    CHECK("wrong type", jdom_array_append(doc, root) == NULL &&
                            jdom_object_put(doc, tags, "a") == NULL &&
                            !jdom_array_remove(doc, root, 0) && !jdom_object_remove_at(doc, tags, 0));
    CHECK("index out of range", jdom_array_insert(doc, tags, 2) == NULL &&
                                    !jdom_array_remove(doc, tags, 1) &&
                                    !jdom_object_remove_at(doc, root, 3));
    CHECK("NULL key", jdom_object_put(doc, root, NULL) == NULL &&
                          jdom_object_add(doc, root, NULL) == NULL);
    CHECK("doc_new flags", jdom_doc_new(JDOM_DUP_ERROR) == NULL);
    /* arrays: insert, remove, growth */
    struct jdom_value *a = jdom_object_put(doc, root, "a");
    jdom_set_array(doc, a);
    for (int k = 0; k < 100; ++k) jdom_set_int64(doc, jdom_array_append(doc, a), k);
    CHECK("append 100", jdom_array_size(a) == 100);
    jdom_set_int64(doc, jdom_array_insert(doc, a, 0), -1);
    jdom_set_int64(doc, jdom_array_insert(doc, a, 50), -50);
    jdom_set_int64(doc, jdom_array_insert(doc, a, jdom_array_size(a)), -100);
    int64_t i0, i50, ilast;
    CHECK("insert", jdom_array_size(a) == 103 && jdom_get_int64(jdom_array_get(a, 0), &i0) &&
                        i0 == -1 && jdom_get_int64(jdom_array_get(a, 50), &i50) && i50 == -50 &&
                        jdom_get_int64(jdom_array_get(a, 102), &ilast) && ilast == -100);
    while (jdom_array_size(a) > 3) jdom_array_remove(doc, a, 1);
    check_str("remove", wr(a, 0), "[-1,99,-100]");
    /* objects: put, add, remove */
    struct jdom_value *o = jdom_object_put(doc, root, "o");
    jdom_set_object(doc, o);
    jdom_set_int64(doc, jdom_object_put(doc, o, "k"), 1);
    jdom_set_int64(doc, jdom_object_put(doc, o, "k"), 2);
    check_str("put replaces", wr(o, 0), "{\"k\":2}");
    jdom_set_int64(doc, jdom_object_add(doc, o, "k"), 3);
    jdom_set_int64(doc, jdom_object_add(doc, o, "j"), 4);
    check_str("add duplicates", wr(o, 0), "{\"k\":2,\"k\":3,\"j\":4}");
    jdom_set_int64(doc, jdom_object_put(doc, o, "k"), 5);
    check_str("put finds the last", wr(o, 0), "{\"k\":2,\"k\":5,\"j\":4}");
    CHECK("remove all", jdom_object_remove(doc, o, "k") == 2 && jdom_object_remove(doc, o, "k") == 0);
    jdom_set_null(doc, jdom_object_putn(doc, o, "n\0x", 3));
    check_str("key with NUL", wr(o, 0), "{\"j\":4,\"n\\u0000x\":null}");
    CHECK("remove_at", jdom_object_remove_at(doc, o, 0));
    CHECK("removen", jdom_object_removen(doc, o, "n\0x", 3) == 1 && jdom_object_size(o) == 0);
    /* deep copy, including from inside the target */
    jdom_set_array(doc, o);
    jdom_set_int64(doc, jdom_array_append(doc, o), 1);
    jdom_set_string(doc, jdom_array_append(doc, o), "s", 1);
    struct jdom_value *inner = jdom_array_append(doc, o);
    jdom_set_object(doc, inner);
    jdom_set_bool(doc, jdom_object_put(doc, inner, "b"), false);
    CHECK("copy from inside", jdom_set_copy(doc, o, jdom_array_get(o, 2)));
    check_str("copied", wr(o, 0), "{\"b\":false}");
    CHECK("copy into own child", jdom_set_copy(doc, jdom_object_put(doc, o, "self"), o));
    /* put adds "self": null before the copy is taken */
    check_str("copy of itself", wr(o, 0), "{\"b\":false,\"self\":{\"b\":false,\"self\":null}}");
    jdom_set_bool(doc, jdom_mut(doc, jdom_pointer(o, "/self/b")), true);
    check_str("no aliasing", wr(o, 0), "{\"b\":false,\"self\":{\"b\":true,\"self\":null}}");
    CHECK("copy NULL", !jdom_set_copy(doc, o, NULL));
    /* jdom_mut ownership */
    struct jdom_doc *other = jdom_parse("{\"z\":[1,2]}", 11, 0, NULL);
    CHECK("mut rejects another document's value",
          jdom_mut(doc, jdom_pointer(jdom_root(other), "/z/0")) == NULL &&
              jdom_mut(doc, jdom_root(other)) == NULL);
    CHECK("mut accepts own", jdom_mut(other, jdom_pointer(jdom_root(other), "/z/1")) != NULL);
    CHECK("mut NULL", jdom_mut(NULL, root) == NULL && jdom_mut(doc, NULL) == NULL);
    CHECK("copy across documents", jdom_set_copy(doc, jdom_object_put(doc, root, "z"),
                                                 jdom_root(other)));
    /* editing a parsed document: its exactly sized containers grow */
    struct jdom_value *z = jdom_mut(other, jdom_pointer(jdom_root(other), "/z"));
    jdom_set_int64(other, jdom_array_insert(other, z, 1), 9);
    jdom_set_string(other, jdom_object_put(other, jdom_mut(other, jdom_root(other)), "w"), "v", 1);
    check_str("edit parsed", wr(jdom_root(other), 0), "{\"z\":[1,9,2],\"w\":\"v\"}");
    jdom_doc_free(other);
    check_str("final", wr(root, 0),
              "{\"name\":\"widget\",\"tags\":[7],\"x\":\"\xf0\x9f\x98\x80\xc3\xa9\xef\xbf\xbf\","
              "\"a\":[-1,99,-100],\"o\":{\"b\":false,\"self\":{\"b\":true,\"self\":null}},\"z\":{\"z\":[1,2]}}");
    jdom_doc_free(doc);

    /* editing a clone (it gets an arena on the first edit) */
    struct jdom_doc *p = jdom_parse("{\"k\":[1,2],\"s\":\"x\"}", 19, 0, NULL);
    struct jdom_doc *c = jdom_clone(jdom_root(p), JDOM_CLONE_ALL);
    size_t before = jdom_doc_memory(c);
    struct jdom_value *k = jdom_mut(c, jdom_object_get(jdom_root(c), "k"));
    CHECK("mut in clone", k != NULL);
    for (int n = 0; n < 1000; ++n) jdom_set_int64(c, jdom_array_append(c, k), n);
    CHECK("clone grew", jdom_array_size(k) == 1002 && jdom_doc_memory(c) > before);
    /* a clone of an edited document is exactly sized again, and equal */
    struct jdom_doc *c2 = jdom_clone(jdom_root(c), JDOM_CLONE_ALL);
    CHECK("compacting clone", c2 && tree_equal(jdom_root(c), jdom_root(c2), false) &&
                                  jdom_doc_memory(c2) < jdom_doc_memory(c));
    /* and appending to it reallocates rather than writing past the end */
    struct jdom_value *k2 = jdom_mut(c2, jdom_object_get(jdom_root(c2), "k"));
    jdom_set_int64(c2, jdom_array_append(c2, k2), -1);
    CHECK("append to compacted", jdom_array_size(k2) == 1003);
    check_str("compacted string intact", wr(jdom_object_get(jdom_root(c2), "s"), 0), "\"x\"");
    jdom_doc_free(c2);
    jdom_doc_free(c);
    jdom_doc_free(p);

    /* JDOM_DUP_KEEP_FIRST documents */
    struct jdom_doc *f = jdom_doc_new(JDOM_DUP_KEEP_FIRST);
    struct jdom_value *fr = jdom_mut(f, jdom_root(f));
    jdom_set_object(f, fr);
    jdom_set_int64(f, jdom_object_add(f, fr, "k"), 1);
    jdom_set_int64(f, jdom_object_add(f, fr, "k"), 2);
    jdom_set_int64(f, jdom_object_put(f, fr, "k"), 3);
    check_str("keep-first put", wr(fr, 0), "{\"k\":3,\"k\":2}");
    jdom_doc_free(f);

}

static bool try_edit_borrowed(void *cargo, const struct jdom_match *m)
{
    const struct jdom_doc *doc = m->doc;
    bool *refused = cargo;
    struct jdom_doc *d = (struct jdom_doc *)doc; /* (a caller casting away const) */
    *refused = jdom_mut(d, jdom_root(doc)) == NULL && !jdom_set_null(d, (struct jdom_value *)jdom_root(doc));
    return true;
}

static void borrowed_tests(void)
{
    bool refused = false;
    struct jdom_parser p;
    jdom_parser_init(&p, 0);
    jdom_parser_match(&p, ".", 0, try_edit_borrowed, &refused, NULL);
    jdom_parser_update(&p, "[1]", 3);
    jdom_parser_finish(&p);
    CHECK("borrowed documents refuse edits", refused);
}

/* ------------------------------------------------- double formatting */

static uint64_t rng_state = 88172645463325252u;
static uint64_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

/* what the writer must produce: printf's %.*g with '.', plus ".0" if it looks like an integer */
static void reference_double(char *out, size_t size, double d, int prec, bool shortest)
{
    if (shortest) {
        prec = 15;
        snprintf(out, size, "%.*g", prec, d);
        while (prec < 17 && strtod(out, NULL) != d) snprintf(out, size, "%.*g", ++prec, d);
    } else {
        snprintf(out, size, "%.*g", prec < 1 ? 1 : prec, d);
    }
    char *comma = strchr(out, ',');
    if (comma) *comma = '.';
    if (!strpbrk(out, ".e")) strcat(out, ".0");
}

static void double_format_tests(void)
{
    char text[64], expect[64];
    int bad = 0;
    struct jdom_doc *doc = jdom_doc_new(0);
    struct jdom_value *root = jdom_mut(doc, jdom_root(doc));
    for (int k = 0; k < 200000 && bad < 10; ++k) {
        bool shortest = k % 2;
        double d;
        int prec;
        const char *got;
        if (!shortest) {
            /* a decimal of 1-17 significant digits, parsed (precision recorded) */
            int p = 1 + (int)(rng() % 17);
            size_t n = 0;
            if (rng() % 2) text[n++] = '-';
            text[n++] = (char)('1' + rng() % 9);
            if (p > 1) text[n++] = '.';
            for (int i = 1; i < p; ++i) text[n++] = (char)('0' + rng() % 10);
            n += (size_t)snprintf(text + n, sizeof(text) - n, "e%d", (int)(rng() % 80) - 40);
            text[n] = 0;
            struct jdom_doc *pd = jdom_parse(text, n, 0, NULL);
            d = jdom_root(pd)->u.d;
            prec = jdom_double_precision(jdom_root(pd));
            got = wr(jdom_root(pd), 0);
            jdom_doc_free(pd);
        } else {
            /* any double, set (shortest form) */
            uint64_t bits = rng();
            if (rng() % 4 == 0) bits = (bits & 0x800fffffffffffffu) | (uint64_t)(1023 + rng() % 120 - 60) << 52;
            memcpy(&d, &bits, sizeof(d));
            if (!isfinite(d)) continue;
            jdom_set_double(doc, root, d);
            prec = 0;
            got = wr(root, 0);
            snprintf(text, sizeof(text), "%a", d);
        }
        reference_double(expect, sizeof(expect), d, prec, shortest);
        ++nbr_checks;
        if (strcmp(got, expect) != 0) {
            ++bad;
            fail("double format", "%s (precision %d%s): got %s, expected %s", text, prec,
                 shortest ? ", shortest" : "", got, expect);
        }
    }
    jdom_doc_free(doc);
}

/* -------------------------------------------------------- writer options */

static const char *wjson(const char *json, unsigned pflags, unsigned wflags)
{
    static char out[32768]; /* (as large as wr's, which it copies) */
    struct jdom_doc *d = jdom_parse(json, strlen(json), pflags, NULL);
    if (d == NULL) return "(parse failed)";
    snprintf(out, sizeof(out), "%s", wr(jdom_root(d), wflags));
    jdom_doc_free(d);
    return out;
}

static void writer_option_tests(void)
{
    const char *j = "{\"b\":[1,{}],\"a\":{\"y\":[],\"x\":2}}";
    check_str("indent 4", wjson(j, 0, JDOM_WRITE_INDENT(4)),
              "{\n    \"b\": [\n        1,\n        {}\n    ],\n    \"a\": {\n        \"y\": [],\n"
              "        \"x\": 2\n    }\n}");
    check_str("indent 1", wjson("[[1]]", 0, JDOM_WRITE_INDENT(1)), "[\n [\n  1\n ]\n]");
    check_str("tabs", wjson("{\"a\":[1]}", 0, JDOM_WRITE_TABS), "{\n\t\"a\": [\n\t\t1\n\t]\n}");
    check_str("crlf", wjson("[1,2]", 0, JDOM_WRITE_PRETTY | JDOM_WRITE_CRLF), "[\r\n  1,\r\n  2\r\n]");
    check_str("final newline", wjson("[1]", 0, JDOM_WRITE_FINAL_NEWLINE), "[1]\n");
    check_str("final crlf", wjson("1", 0, JDOM_WRITE_FINAL_NEWLINE | JDOM_WRITE_CRLF), "1\r\n");
    check_str("sort keys", wjson(j, 0, JDOM_WRITE_SORT_KEYS), "{\"a\":{\"x\":2,\"y\":[]},\"b\":[1,{}]}");
    check_str("sort keys: prefix, bytes, stable duplicates",
              wjson("{\"ab\":1,\"a\":2,\"\xc3\xa9\":3,\"B\":4,\"a\":5,\"\":6}", 0, JDOM_WRITE_SORT_KEYS),
              "{\"\":6,\"B\":4,\"a\":2,\"a\":5,\"ab\":1,\"\xc3\xa9\":3}");
    check_str("sort pretty", wjson("{\"b\":1,\"a\":{\"d\":1,\"c\":2}}", 0,
                                   JDOM_WRITE_SORT_KEYS | JDOM_WRITE_PRETTY),
              "{\n  \"a\": {\n    \"c\": 2,\n    \"d\": 1\n  },\n  \"b\": 1\n}");
    check_str("shortest", wjson("[2.50,1e2,0.10000000000000001,1.5e-7,123456789012345678.0]", 0,
                                JDOM_WRITE_SHORTEST),
              "[2.5,100.0,0.1,1.5e-07,1.2345678901234568e+17]");
    check_str("recorded", wjson("[2.50,1e2,0.10000000000000001]", 0, 0),
              "[2.5,1e+02,0.10000000000000001]");
    check_str("nonfinite null", wjson("[NaN,Infinity,-Infinity]", JSTRM_ALLOW_NAN_INF, 0),
              "[null,null,null]");
    check_str("nonfinite json5", wjson("[NaN,Infinity,-Infinity]", JSTRM_ALLOW_NAN_INF,
                                       JDOM_WRITE_NONFINITE_JSON5),
              "[NaN,Infinity,-Infinity]");
    check_str("nonfinite error", wjson("[1,NaN]", JSTRM_ALLOW_NAN_INF, JDOM_WRITE_NONFINITE_ERROR),
              "(write failed)");
    check_str("escape slash", wjson("\"</a>\"", 0, JDOM_WRITE_ESCAPE_SLASH), "\"<\\/a>\"");
    check_str("escape html", wjson("\"<a href='x'>&</a>\"", 0, JDOM_WRITE_ESCAPE_HTML),
              "\"\\u003ca href='x'\\u003e\\u0026\\u003c/a\\u003e\"");
    check_str("escape js", wjson("\"a\\u2028b\\u2029c\\u2027\"", 0, JDOM_WRITE_ESCAPE_JS),
              "\"a\\u2028b\\u2029c\xe2\x80\xa7\"");
    check_str("no escapes by default", wjson("\"</a>&\\u2028\"", 0, 0), "\"</a>&\xe2\x80\xa8\"");
}

/* ------------------------------------------------------ streaming writer */

struct sbuf {
    char s[4096];
    size_t n;
};

static bool sbuf_out(void *cargo, const char *b, size_t n)
{
    struct sbuf *sb = cargo;
    if (n > sizeof(sb->s) - 1 - sb->n) return false;
    memcpy(sb->s + sb->n, b, n);
    sb->n += n;
    sb->s[sb->n] = 0;
    return true;
}

static void streaming_writer_tests(void)
{
    struct sbuf sb = {{0}, 0};
    struct jdom_writer w;
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    bool ok = jdom_writer_begin_object(&w) && jdom_writer_key(&w, "a", 1) &&
              jdom_writer_begin_array(&w) && jdom_writer_null(&w) && jdom_writer_bool(&w, true) &&
              jdom_writer_bool(&w, false) && jdom_writer_int64(&w, -5) &&
              jdom_writer_uint64(&w, UINT64_MAX) && jdom_writer_double(&w, 0.5) &&
              jdom_writer_string(&w, "s\"", 2) && jdom_writer_end_array(&w) &&
              jdom_writer_key(&w, "b", 1);
    struct jdom_doc *d = jdom_parse("{\"z\":2,\"y\":[1.50]}", 18, 0, NULL);
    ok = ok && jdom_writer_value(&w, jdom_root(d)) && jdom_writer_end_object(&w);
    CHECK("stream calls", ok);
    CHECK("stream finish", jdom_writer_finish(&w));
    check_str("stream output", sb.s,
              "{\"a\":[null,true,false,-5,18446744073709551615,0.5,\"s\\\"\"],"
              "\"b\":{\"z\":2,\"y\":[1.5]}}");
    /* sorted subtrees and indentation through the streaming writer */
    sb.n = 0;
    jdom_writer_init(&w, JDOM_WRITE_SORT_KEYS | JDOM_WRITE_PRETTY, sbuf_out, &sb);
    ok = jdom_writer_begin_array(&w) && jdom_writer_value(&w, jdom_root(d)) &&
         jdom_writer_end_array(&w) && jdom_writer_finish(&w);
    CHECK("stream sorted value", ok);
    check_str("stream sorted output", sb.s, "[\n  {\n    \"y\": [\n      1.5\n    ],\n    \"z\": 2\n  }\n]");
    jdom_doc_free(d);
    /* structure errors */
    struct {
        const char *name;
        int calls[6]; /* 1 begin_array, 2 end_array, 3 begin_object, 4 end_object, 5 key, 6 null */
    } bad[] = {
        {"value where a key is due", {3, 6}},
        {"key in an array", {1, 5}},
        {"key at top level", {5}},
        {"end_object for an array", {1, 4}},
        {"end_array at top level", {2}},
        {"end with a key pending", {3, 5, 4}},
        {"two keys in a row", {3, 5, 5}},
        {"second top-level value", {6, 6}},
    };
    for (size_t k = 0; k < sizeof(bad) / sizeof(bad[0]); ++k) {
        sb.n = 0;
        jdom_writer_init(&w, 0, sbuf_out, &sb);
        bool all = true;
        for (int c = 0; c < 6 && bad[k].calls[c]; ++c) {
            switch (bad[k].calls[c]) {
                case 1: all = jdom_writer_begin_array(&w) && all; break;
                case 2: all = jdom_writer_end_array(&w) && all; break;
                case 3: all = jdom_writer_begin_object(&w) && all; break;
                case 4: all = jdom_writer_end_object(&w) && all; break;
                case 5: all = jdom_writer_key(&w, "k", 1) && all; break;
                case 6: all = jdom_writer_null(&w) && all; break;
            }
        }
        CHECK(bad[k].name, !all && !jdom_writer_null(&w) && !jdom_writer_finish(&w));
    }
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    CHECK("incomplete", jdom_writer_begin_array(&w) && !jdom_writer_finish(&w));
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    CHECK("nothing written", !jdom_writer_finish(&w));
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    CHECK("invalid UTF-8 string", !jdom_writer_string(&w, "\xff", 1) && !jdom_writer_finish(&w));
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    CHECK("invalid UTF-8 key", jdom_writer_begin_object(&w) && !jdom_writer_key(&w, "\xc3", 1) &&
                                   !jdom_writer_finish(&w));
    jdom_writer_init(&w, JDOM_WRITE_NONFINITE_ERROR, sbuf_out, &sb);
    CHECK("NaN error", !jdom_writer_double(&w, NAN) && !jdom_writer_finish(&w));
    jdom_writer_init(&w, 0, sbuf_out, &sb);
    CHECK("value NULL", !jdom_writer_value(&w, NULL) && !jdom_writer_finish(&w));
    CHECK("writer NULL", !jdom_writer_null(NULL) && !jdom_writer_finish(NULL));
    jdom_writer_init(&w, 0, stop_writer, NULL);
    CHECK("callback stop on flush", jdom_writer_null(&w) && !jdom_writer_finish(&w));
}

/* ------------------------------------------------------------ deep trees */

static bool count_out(void *cargo, const char *b, size_t n)
{
    (void)b;
    *(size_t *)cargo += n;
    return true;
}

static void deep_tests(void)
{
    /* far deeper than the C stack would allow with recursion */
    enum { DEPTH = 200000 };
    struct jdom_doc *doc = jdom_doc_new(0);
    struct jdom_value *v = jdom_mut(doc, jdom_root(doc));
    for (int k = 0; k < DEPTH; ++k) {
        if (k % 2) {
            jdom_set_object(doc, v);
            v = jdom_object_add(doc, v, "k");
        } else {
            jdom_set_array(doc, v);
            v = jdom_array_append(doc, v);
        }
    }
    jdom_set_int64(doc, v, 1);
    size_t n = 0;
    CHECK("deep write", jdom_write(jdom_root(doc), JDOM_WRITE_SORT_KEYS, count_out, &n));
    CHECK("deep write size", n == (size_t)DEPTH / 2 * 2 + (size_t)DEPTH / 2 * 6 + 1);
    struct jdom_doc *c = jdom_clone(jdom_root(doc), JDOM_CLONE_ALL);
    CHECK("deep clone", c != NULL);
    size_t n2 = 0;
    CHECK("deep clone writes the same", c && jdom_write(jdom_root(c), 0, count_out, &n2) && n2 == n);
    struct jdom_doc *t = jdom_clone(jdom_root(doc), 3);
    CHECK("deep truncated clone", t && jdom_doc_truncated(t) == 1);
    check_str("deep truncated", wr(jdom_root(t), 0), "[{\"k\":[null]}]");
    CHECK("deep set_copy", jdom_set_copy(doc, jdom_mut(doc, jdom_root(doc)), jdom_root(c)));
    jdom_doc_free(t);
    jdom_doc_free(c);
    jdom_doc_free(doc);
}

/* ------------------------------------------------ edits and memory failure */

/* one run of a fixed edit sequence; returns false at the first failed call.
 * *out receives the writing of the result, or of the document as it was
 * when a call failed. */
static bool edit_sequence(struct jdom_doc *doc, char **out)
{
    struct jdom_value *root = jdom_mut(doc, jdom_root(doc));
    struct jdom_value *items = jdom_mut(doc, jdom_object_get(root, "items"));
    bool ok = items != NULL;
    for (int k = 0; ok && k < 40; ++k) {
        struct jdom_value *e = jdom_array_insert(doc, items, (size_t)k / 2);
        ok = e != NULL;
        if (ok && k % 3 == 0) ok = jdom_set_double(doc, e, k / 7.0);
        if (ok && k % 3 == 1) ok = jdom_set_string(doc, e, "abcdefghij", (size_t)k % 10);
        if (ok && k % 3 == 2) {
            ok = jdom_set_object(doc, e) &&
                 jdom_set_int64(doc, jdom_object_put(doc, e, k % 2 ? "odd" : "even"), k);
        }
    }
    ok = ok && jdom_set_copy(doc, jdom_object_put(doc, root, "copy"), items);
    ok = ok && jdom_object_remove(doc, root, "s") == 1;
    *out = jdom_write_string(jdom_root(doc), JDOM_WRITE_SORT_KEYS | JDOM_WRITE_PRETTY, NULL);
    return ok;
}

static void edit_alloc_failure_tests(void)
{
    const char *json = "{\"items\":[1,2],\"s\":\"x\"}";
    alloc_fail_at = 0;
    struct jdom_doc *d = jdom_parse(json, strlen(json), 0, NULL);
    char *expect = NULL;
    alloc_count = 0;
    CHECK("edit sequence", edit_sequence(d, &expect) && expect != NULL);
    long total = alloc_count;
    jdom_doc_free(d);
    for (long k = 1; k <= total; ++k) {
        alloc_fail_at = 0;
        d = jdom_parse(json, strlen(json), 0, NULL);
        char *before = jdom_write_string(jdom_root(d), JDOM_WRITE_SORT_KEYS | JDOM_WRITE_PRETTY, NULL);
        alloc_count = 0;
        alloc_fail_at = k;
        char *got = NULL;
        bool ok = edit_sequence(d, &got);
        alloc_fail_at = 0;
        ++nbr_checks;
        if (ok) {
            /* the failure hit the final write */
            if (got != NULL) fail("edit alloc", "allocation %ld of %ld: nothing failed", k, total);
        } else {
            /* a failed call left a valid document, which writes and clones */
            char *again = jdom_write_string(jdom_root(d), 0, NULL);
            struct jdom_doc *c = jdom_clone(jdom_root(d), JDOM_CLONE_ALL);
            if (again == NULL || c == NULL || !tree_equal(jdom_root(d), jdom_root(c), false)) {
                fail("edit alloc", "allocation %ld of %ld: document damaged", k, total);
            }
            jdom_free(again);
            jdom_doc_free(c);
        }
        jdom_free(got);
        jdom_free(before);
        jdom_doc_free(d);
    }
    jdom_free(expect);
    /* each failed call leaves the document unchanged */
    alloc_fail_at = 0;
    d = jdom_parse(json, strlen(json), 0, NULL);
    struct jdom_value *items = jdom_mut(d, jdom_object_get(jdom_root(d), "items"));
    char *before = jdom_write_string(jdom_root(d), 0, NULL);
    alloc_count = 0;
    alloc_fail_at = 1;
    CHECK("append fails", jdom_array_append(d, items) == NULL);
    alloc_count = 0;
    CHECK("put fails", jdom_object_put(d, jdom_mut(d, jdom_root(d)), "new") == NULL);
    alloc_count = 0;
    CHECK("set_string fails", !jdom_set_string(d, items, "abc", 3));
    alloc_count = 0;
    CHECK("set_copy fails", !jdom_set_copy(d, items, jdom_root(d)));
    alloc_fail_at = 0;
    check_str("unchanged after failures", wr(jdom_root(d), 0), before);
    jdom_free(before);
    jdom_doc_free(d);
}

/* what the "." match saw of a document */
struct memory {
    size_t bytes, items;
};

static bool record_memory(void *cargo, const struct jdom_match *m)
{
    struct memory *mem = cargo;
    mem->bytes = jdom_doc_memory(m->doc);
    mem->items = jdom_array_size(jdom_object_get(m->value, "data"));
    return true;
}

/* ------------------------------------------------------------- matches */

/* What the match callbacks saw, one entry per callback:
 *   p<pattern> d<document> i<index> k<key> =<value>   (i and k when set) */
struct match_log {
    char out[16384];
    size_t n;
    int stop_at; /* if nonzero, the callback for this entry returns false */
    int calls;
};

static bool log_match(void *cargo, const struct jdom_match *m)
{
    struct match_log *lg = cargo;
    char where[64] = "";
    if (m->index != SIZE_MAX) snprintf(where, sizeof(where), " i%zu", m->index);
    if (lg->n < sizeof(lg->out)) {
        lg->n += (size_t)snprintf(lg->out + lg->n, sizeof(lg->out) - lg->n, "%sp%d d%zu%s%s%.*s%s =%s",
                                  lg->n ? "; " : "", m->pattern, m->document, where,
                                  m->key ? " k" : "", m->key ? (int)m->key_len : 0,
                                  m->key ? m->key : "", m->doc ? " doc" : "", wr(m->value, 0));
    }
    return ++lg->calls != lg->stop_at;
}

/* Parse json with patterns (each "!pattern" detaches), whole and then a
 * byte at a time, and return the log with the outcome; the two runs must
 * agree. */
static const char *match_run(const char *name, const char *json, unsigned flags,
                             const char *const *patterns, int stop_at)
{
    static char first[20000];
    size_t sz = strlen(json);
    for (size_t chunk = 0; chunk <= 1; ++chunk) {
        static struct match_log lg;
        memset(&lg, 0, sizeof(lg));
        lg.stop_at = stop_at;
        struct jdom_parser p;
        jdom_parser_init(&p, flags);
        for (int i = 0; patterns[i] != NULL; ++i) {
            bool detach = patterns[i][0] == '!';
            int id = jdom_parser_match(&p, patterns[i] + detach, detach ? JDOM_MATCH_DETACH : 0,
                                       log_match, &lg, NULL);
            if (id != i) fail(name, "pattern %s got id %d", patterns[i], id);
        }
        size_t step = chunk ? 1 : (sz ? sz : 1);
        for (size_t ofs = 0; ofs < sz; ofs += step) {
            if (!jdom_parser_update(&p, json + ofs, sz - ofs < step ? sz - ofs : step)) break;
        }
        bool ok = jdom_parser_finish(&p);
        char result[20000];
        snprintf(result, sizeof(result), "%s | %s E%d", lg.out, ok ? "OK" : "FAIL", jdom_parser_error(&p)->code);
        if (chunk == 0) {
            memcpy(first, result, sizeof(first));
        } else if (strcmp(result, first) != 0) {
            fail(name, "a byte at a time differs:\n  whole: %s\n  bytes: %s", first, result);
        }
    }
    return first;
}

#define PATTERNS(...) ((const char *const[]){__VA_ARGS__, NULL})

/* jdom_parser_match's result for one pattern: the id, or "E<code>@<offset>" */
static const char *compile_result(const char *pattern, unsigned options)
{
    static char out[64];
    struct jdom_parser p;
    struct jdom_error err;
    jdom_parser_init(&p, 0);
    int id = jdom_parser_match(&p, pattern, options, NULL, NULL, &err);
    if (id >= 0) {
        snprintf(out, sizeof(out), "%d", id);
    } else {
        snprintf(out, sizeof(out), "E%d@%zu", err.code, err.offset);
        if (err.col != err.offset + 1 || err.line != 1 || err.message[0] == 0) {
            fail("pattern error", "%s: line %zu col %zu", pattern, err.line, err.col);
        }
    }
    jdom_parser_finish(&p);
    return out;
}

static void pattern_syntax_tests(void)
{
    static const char *const good[] = {
        ".", ".a", ".[\"a\"]", ".\"a\"", ".a[0]", ".a.[0]", ".[]", ".a[]", ".[][]", ".a_1.B2",
        ".[\"a b\"][]", ".[\"\\u00e9\"]", ".[\"\"]", ".\"\\u0000\"", ".[18446744073709551615]",
        ".\"\\ud83d\\ude00\"", ".[\"]\"]", ".[\"\\\"\"]", "._",
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
        check_str(good[i], compile_result(good[i], 0), "0");
    }
    static const struct {
        const char *pattern;
        const char *expect;
    } bad[] = {
        {"", "E103@0"},           {"a", "E103@0"},          {"[0]", "E103@0"},
        {"..", "E103@1"},         {".a.", "E103@3"},        {".[", "E103@2"},
        {".[01]", "E103@2"},      {".[-1]", "E103@2"},      {".[1:2]", "E103@3"},
        {". a", "E103@1"},        {".a b", "E103@2"},       {".[\"x", "E103@2"},
        {".\"x", "E103@1"},       {".a|.b", "E103@2"},      {".1a", "E103@1"},
        {".[0", "E103@3"},        {".[\"a\"", "E103@5"},    {".a[]b", "E103@4"},
        {".[\"\\q\"]", "E103@4"}, {".[\"\xff\"]", "E103@3"}, {".[\"\\ud800\"]", "E103@9"},
        {".[\"a\nb\"]", "E103@4"}, {".[99999999999999999999999]", "E103@2"}, {".é", "E103@1"},
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        check_str(bad[i].pattern, compile_result(bad[i].pattern, 0), bad[i].expect);
    }
    check_str("unknown options", compile_result(".a", 2u), "E102@0");
    check_str("detach option", compile_result(".a", JDOM_MATCH_DETACH), "0");

    struct jdom_parser p;
    struct jdom_error err;
    jdom_parser_init(&p, 0);
    CHECK("NULL pattern", jdom_parser_match(&p, NULL, 0, NULL, NULL, &err) == -1 &&
                              err.code == jdom_err_pattern);
    CHECK("NULL err", jdom_parser_match(&p, "x", 0, NULL, NULL, NULL) == -1);
    bool all = true;
    for (int i = 0; i < 64; ++i) all = all && jdom_parser_match(&p, ".a", 0, NULL, NULL, NULL) == i;
    CHECK("64 patterns", all);
    CHECK("65th pattern", jdom_parser_match(&p, ".a", 0, NULL, NULL, &err) == -1 &&
                              err.code == jdom_err_pattern);
    jdom_parser_finish(&p);

    jdom_parser_init(&p, 0);
    jdom_parser_update(&p, "[", 1);
    CHECK("too late", jdom_parser_match(&p, ".a", 0, NULL, NULL, &err) == -1 &&
                          err.code == jdom_err_pattern);
    jdom_parser_finish(&p);
    jdom_parser_init(&p, 1u << 30); /* the parser's own error doesn't stop registration */
    CHECK("after a flags error", jdom_parser_match(&p, ".a", 0, NULL, NULL, NULL) == 0);
    CHECK("flags error stands", !jdom_parser_finish(&p) && jdom_parser_error(&p)->code == jdom_err_flags);
}

static void match_tests(void)
{
    const char *ab = "{\"a\":42,\"b\":[1,2,3]}";
    /* the design's example (notes/dom-design.md, Matches) */
    check_str("example .b[]", match_run("example .b[]", ab, 0, PATTERNS(".b[]"), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p0 d0 i2 =3 | OK E0");
    check_str("example .b", match_run("example .b", ab, 0, PATTERNS(".b"), 0),
              "p0 d0 i1 kb =[1,2,3] | OK E0");
    check_str("example .[\"b\"][]", match_run("example .[\"b\"][]", ab, 0, PATTERNS(".[\"b\"][]"), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p0 d0 i2 =3 | OK E0");
    check_str("example both", match_run("example both", ab, 0, PATTERNS(".b[]", ".b"), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p0 d0 i2 =3; p1 d0 i1 kb =[1,2,3] | OK E0");
    check_str("example detach", match_run("example detach", ab, 0, PATTERNS("!.b[]", ".b", "."), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p0 d0 i2 =3; p1 d0 i1 kb =[]; p2 d0 doc ={\"a\":42,\"b\":[]} | OK E0");
    check_str("example .", match_run("example .", ab, 0, PATTERNS(".b[]", "."), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p0 d0 i2 =3; p1 d0 doc ={\"a\":42,\"b\":[1,2,3]} | OK E0");
    check_str("example .a[]", match_run("example .a[]", ab, 0, PATTERNS(".a[]"), 0), " | OK E0");

    /* [] covers object members; [N] only arrays; names only objects */
    check_str("[] on an object", match_run("[] obj", ab, 0, PATTERNS(".[]"), 0),
              "p0 d0 i0 ka =42; p0 d0 i1 kb =[1,2,3] | OK E0");
    check_str("[N]", match_run("[N]", "[[1,2],{\"0\":3}]", 0, PATTERNS(".[][1]", ".[][0]", ".[1].[\"0\"]"), 0),
              "p1 d0 i0 =1; p0 d0 i1 =2; p2 d0 i0 k0 =3 | OK E0");
    check_str("name on an array", match_run("name on array", "[1]", 0, PATTERNS(".a", ".[\"0\"]"), 0), " | OK E0");
    check_str("deep path", match_run("deep", "{\"a\":{\"b\":{\"c\":[true,null]}},\"c\":1}", 0,
                                     PATTERNS(".a.b.c[1]", ".a.b", ".c"), 0),
              "p0 d0 i1 =null; p1 d0 i0 kb ={\"c\":[true,null]}; p2 d0 i1 kc =1 | OK E0");
    check_str("escaped keys", match_run("escaped keys", "{\"a\\u0062\":1,\"\\u00e9\":2}", 0,
                                        PATTERNS(".ab", ".[\"\\u00e9\"]", ".\"é\""), 0),
              "p0 d0 i0 kab =1; p1 d0 i1 ké =2; p2 d0 i1 ké =2 | OK E0");
    /* innermost first; one value, several patterns: registration order */
    check_str("order", match_run("order", "[[1]]", 0, PATTERNS(".[]", ".[][]", ".[][0]", "."), 0),
              "p1 d0 i0 =1; p2 d0 i0 =1; p0 d0 i0 =[1]; p3 d0 doc =[[1]] | OK E0");
    /* documents */
    check_str("documents", match_run("documents", "[1] 2 {\"a\":[3]}", JSTRM_MULTI_VALUE,
                                     PATTERNS(".[]", ".", ".a[]"), 0),
              "p0 d0 i0 =1; p1 d0 doc =[1]; p1 d1 doc =2; p2 d2 i0 =3; p0 d2 i0 ka =[3]; "
              "p1 d2 doc ={\"a\":[3]} | OK E0");
    /* matches fire before the document is known to be good; "." only for good ones */
    check_str("recover lines", match_run("recover", "[1,2]\n[3,x]\n[4]\n", JSTRM_RECOVER_LINES,
                                         PATTERNS(".[]", "."), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2; p1 d0 doc =[1,2]; p0 d1 i0 =3; p0 d1 i0 =4; p1 d1 doc =[4] | OK E0");
    check_str("error later", match_run("error later", "[1,2,x]", 0, PATTERNS(".[]", "."), 0),
              "p0 d0 i0 =1; p0 d0 i1 =2 | FAIL E7");
    /* stopping */
    check_str("stop", match_run("stop", "[1,2,3]", 0, PATTERNS(".[]"), 2),
              "p0 d0 i0 =1; p0 d0 i1 =2 | FAIL E9");
    check_str("stop at .", match_run("stop at .", "1 2", JSTRM_MULTI_VALUE, PATTERNS("."), 1),
              "p0 d0 doc =1 | FAIL E9");
    /* duplicate keys: dropped values don't fire, replacing ones do */
    const char *dup = "{\"a\":1,\"b\":0,\"a\":2}";
    check_str("dup keep", match_run("dup keep", dup, 0, PATTERNS(".a", "."), 0),
              "p0 d0 i0 ka =1; p0 d0 i2 ka =2; p1 d0 doc ={\"a\":1,\"b\":0,\"a\":2} | OK E0");
    check_str("dup first wins", match_run("dup first", dup, JDOM_DUP_FIRST_WINS, PATTERNS(".a", "."), 0),
              "p0 d0 i0 ka =1; p1 d0 doc ={\"a\":1,\"b\":0} | OK E0");
    check_str("dup first wins, nested", match_run("dup first nested", "{\"a\":[1],\"a\":[2]}", JDOM_DUP_FIRST_WINS,
                                                  PATTERNS(".a[]", ".[]", "."), 0),
              "p0 d0 i0 =1; p1 d0 i0 ka =[1]; p2 d0 doc ={\"a\":[1]} | OK E0");
    check_str("dup last wins", match_run("dup last", dup, JDOM_DUP_LAST_WINS, PATTERNS(".a", "."), 0),
              "p0 d0 i0 ka =1; p0 d0 i2 ka =2; p1 d0 doc ={\"a\":2,\"b\":0} | OK E0");
    /* detach */
    check_str("detach counts", match_run("detach counts", "[10,20,30]", 0, PATTERNS("!.[]", "."), 0),
              "p0 d0 i0 =10; p0 d0 i1 =20; p0 d0 i2 =30; p1 d0 doc =[] | OK E0");
    check_str("detach drops", match_run("detach drops", "{\"big\":[\"x\",{\"y\":[1]}],\"k\":\"v\"}", 0,
                                        PATTERNS("!.big", "."), 0),
              "p0 d0 i0 kbig =[\"x\",{\"y\":[1]}]; p1 d0 doc ={\"k\":\"v\"} | OK E0");
    check_str("detach some", match_run("detach some", "[{\"id\":1},{\"id\":2},{\"id\":3}]", 0,
                                       PATTERNS("!.[1]", ".[].id", "."), 0),
              "p1 d0 i0 kid =1; p1 d0 i0 kid =2; p0 d0 i1 ={\"id\":2}; p1 d0 i0 kid =3; "
              "p2 d0 doc =[{\"id\":1},{\"id\":3}] | OK E0");
    check_str("detach last wins", match_run("detach last", dup, JDOM_DUP_LAST_WINS, PATTERNS("!.a", "."), 0),
              "p0 d0 i0 ka =1; p0 d0 i2 ka =2; p1 d0 doc ={\"b\":0} | OK E0");
    check_str("detach multi", match_run("detach multi", "[1,[2]] [3]", JSTRM_MULTI_VALUE,
                                        PATTERNS("!.[]", "."), 0),
              "p0 d0 i0 =1; p0 d0 i1 =[2]; p1 d0 doc =[]; p0 d1 i0 =3; p1 d1 doc =[] | OK E0");

    /* a detached member leaves duplicate checking: small objects (linear
     * scan) and large ones (hash index) */
    for (int big = 0; big <= 1; ++big) {
        char json[4096];
        size_t n = (size_t)snprintf(json, sizeof(json), "{");
        int members = big ? 40 : 6;
        for (int k = 0; k < members; ++k) n += (size_t)snprintf(json + n, sizeof(json) - n, "\"x%d\":%d,", k, k);
        snprintf(json + n, sizeof(json) - n, "\"x3\":-1}");
        struct jdom_parser p;
        jdom_parser_init(&p, JDOM_DUP_ERROR);
        jdom_parser_match(&p, ".x3", JDOM_MATCH_DETACH, NULL, NULL, NULL);
        jdom_parser_update(&p, json, strlen(json));
        CHECK(big ? "detached key, large object" : "detached key, small object", jdom_parser_finish(&p));
        /* a kept key is still checked */
        json[strlen(json) - 6] = '5';
        jdom_parser_init(&p, JDOM_DUP_ERROR);
        jdom_parser_match(&p, ".x3", JDOM_MATCH_DETACH, NULL, NULL, NULL);
        jdom_parser_update(&p, json, strlen(json));
        CHECK(big ? "kept key, large object" : "kept key, small object",
              !jdom_parser_finish(&p) && jdom_parser_error(&p)->code == jdom_err_duplicate_key);
    }

    /* detach keeps memory to one element: a long array of strings */
    static char big[400000];
    size_t n = (size_t)snprintf(big, sizeof(big), "{\"id\":\"x\",\"data\":[");
    for (int k = 0; k < 10000; ++k) {
        n += (size_t)snprintf(big + n, sizeof(big) - n, "%s{\"s\":\"a string of some length %d\"}",
                              k ? "," : "", k);
    }
    snprintf(big + n, sizeof(big) - n, "]}");
    for (int detach = 0; detach <= 1; ++detach) {
        struct memory mem = {0, 0};
        struct jdom_parser p;
        jdom_parser_init(&p, 0);
        jdom_parser_match(&p, ".data[]", detach ? JDOM_MATCH_DETACH : 0, NULL, NULL, NULL);
        jdom_parser_match(&p, ".", 0, record_memory, &mem, NULL);
        jdom_parser_update(&p, big, strlen(big));
        CHECK("detach memory: parsed", jdom_parser_finish(&p));
        if (detach) {
            CHECK("detach memory: bounded", mem.bytes <= 64 * 1024 && mem.items == 0);
        } else {
            CHECK("no detach: all kept", mem.bytes > 400000 && mem.items == 10000);
        }
    }

    /* no patterns: the parser only checks */
    struct jdom_parser p;
    jdom_parser_init(&p, JSTRM_MULTI_VALUE);
    jdom_parser_update(&p, "[1] {}", 6);
    CHECK("no patterns", jdom_parser_finish(&p) && jdom_parser_documents(&p) == 2);
    jdom_parser_init(&p, 0);
    jdom_parser_update(&p, "[1,", 3);
    CHECK("no patterns, bad input", !jdom_parser_finish(&p) && jdom_parser_error(&p)->code != 0);
}

/* allocation failure at every allocation, registering and parsing */
static void match_alloc_failure_tests(void)
{
    static char json[20000];
    size_t n = (size_t)snprintf(json, sizeof(json), "{\"a b\":[");
    for (int k = 0; k < 300; ++k) {
        n += (size_t)snprintf(json + n, sizeof(json) - n, "%s{\"s\":\"text %d\",\"n\":[%d]}", k ? "," : "", k, k);
    }
    snprintf(json + n, sizeof(json) - n, "],\"z\":1}");
    long total = 0;
    for (long k = 0;; ++k) {
        alloc_count = 0;
        alloc_fail_at = k;
        struct match_log lg;
        memset(&lg, 0, sizeof(lg));
        struct jdom_parser p;
        struct jdom_error err;
        jdom_parser_init(&p, JDOM_DUP_ERROR);
        bool registered = jdom_parser_match(&p, ".[\"a b\"][]", JDOM_MATCH_DETACH, NULL, NULL, &err) == 0;
        registered = registered && jdom_parser_match(&p, ".[\"a b\"][].n", 0, NULL, NULL, &err) == 1;
        registered = registered && jdom_parser_match(&p, ".z", 0, NULL, NULL, &err) == 2;
        if (registered) jdom_parser_update(&p, json, strlen(json));
        bool ok = jdom_parser_finish(&p);
        if (k == 0) {
            total = alloc_count;
            CHECK("match alloc baseline", registered && ok && total > 0);
            continue;
        }
        if (k > total) break;
        bool clean = registered ? !ok && jdom_parser_error(&p)->code == jstrm_err_nomem
                                : err.code == jstrm_err_nomem;
        ++nbr_checks;
        if (!clean) fail("match allocation failure", "allocation %ld of %ld", k, total);
    }
    alloc_fail_at = 0;
}

/* ------------------------------------------------------------------- files */

static char *read_file(const char *path, size_t *sz)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    char *buf = NULL;
    size_t cap = 0, n = 0, got;
    do {
        if (n == cap) {
            cap = cap * 2 + 4096;
            buf = realloc(buf, cap);
            if (buf == NULL) abort();
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
    } while (got != 0);
    fclose(f);
    *sz = n;
    return buf;
}

/* write(parse(x)) must parse to an equal tree, and writing that must not change */
static void round_trip(const char *name, const char *buf, size_t sz, bool expect_ok, bool expect_fail)
{
    struct jdom_doc *d1 = jdom_parse(buf, sz, 0, NULL);
    ++nbr_checks;
    if (expect_ok && d1 == NULL) fail(name, "expected a successful parse");
    if (expect_fail && d1 != NULL) fail(name, "expected the parse to fail");
    if (d1 == NULL) return;
    static const unsigned write_flags[] = {
        0, JDOM_WRITE_PRETTY, JDOM_WRITE_ASCII, JDOM_WRITE_PRETTY | JDOM_WRITE_ASCII,
        JDOM_WRITE_TABS | JDOM_WRITE_CRLF | JDOM_WRITE_FINAL_NEWLINE, JDOM_WRITE_SHORTEST,
        JDOM_WRITE_ESCAPE_SLASH | JDOM_WRITE_ESCAPE_HTML | JDOM_WRITE_ESCAPE_JS,
    };
    for (size_t fi = 0; fi < sizeof(write_flags) / sizeof(write_flags[0]); ++fi) {
        unsigned flags = write_flags[fi];
        size_t n1 = 0, n2 = 0;
        char *w1 = jdom_write_string(jdom_root(d1), flags, &n1);
        struct jdom_doc *d2 = w1 ? jdom_parse(w1, n1, 0, NULL) : NULL;
        char *w2 = d2 ? jdom_write_string(jdom_root(d2), flags, &n2) : NULL;
        ++nbr_checks;
        if (d2 == NULL) {
            fail(name, "written form (flags %u) does not parse: %s", flags, w1 ? w1 : "?");
        } else if (!tree_equal(jdom_root(d1), jdom_root(d2), true)) {
            fail(name, "round trip (flags %u) changed the tree: %s", flags, w1);
        } else if (w2 == NULL || n1 != n2 || memcmp(w1, w2, n1) != 0) {
            fail(name, "second write (flags %u) differs:\n  %s\n  %s", flags, w1, w2 ? w2 : "?");
        }
        jdom_free(w1);
        jdom_free(w2);
        jdom_doc_free(d2);
    }
    /* and a full clone is identical */
    struct jdom_doc *c = jdom_clone(jdom_root(d1), JDOM_CLONE_ALL);
    ++nbr_checks;
    if (c == NULL || !tree_equal(jdom_root(d1), jdom_root(c), false)) fail(name, "clone differs");
    jdom_doc_free(c);
    jdom_doc_free(d1);
}

int main(int argc, char *argv[])
{
    /* the fixed storage is part of the ABI: its size changes only with the major version */
    CHECK("parser storage", sizeof(struct jdom_parser) == JDOM_PARSER_STORAGE_SIZE);
    CHECK("writer storage", sizeof(struct jdom_writer) == JDOM_WRITER_STORAGE_SIZE);
    accessor_tests();
    number_tests();
    duplicate_tests();
    pointer_tests();
    clone_tests();
    writer_tests();
    stream_tests();
    parse_all_tests();
    reserved_flag_tests();
    alloc_failure_tests();
    modify_tests();
    borrowed_tests();
    writer_option_tests();
    streaming_writer_tests();
    deep_tests();
    edit_alloc_failure_tests();
    pattern_syntax_tests();
    match_tests();
    match_alloc_failure_tests();
    double_format_tests();
    /* the writer must use '.' whatever the locale (see make test-locale);
     * the last two names are Windows' own, for systems older than Windows 10 1803 */
    static const char *const comma_locales[] = {"de_DE.UTF-8", "de_DE.utf8", "fr_FR.UTF-8",
                                                "de-DE", "German_Germany.1252"};
    bool comma_found = false;
    for (size_t k = 0; !comma_found && k < sizeof(comma_locales) / sizeof(comma_locales[0]); ++k) {
        if (setlocale(LC_NUMERIC, comma_locales[k]) != NULL &&
            strcmp(localeconv()->decimal_point, ",") == 0) {
            comma_found = true;
            printf("writer tests in %s\n", comma_locales[k]);
            number_tests();
            writer_tests();
            writer_option_tests();
            streaming_writer_tests();
            double_format_tests();
        }
    }
    if (!comma_found) {
        printf("writer locale tests skipped: no decimal-comma locale installed\n");
    }
    setlocale(LC_NUMERIC, "C");
    for (int i = 1; i < argc; ++i) {
        size_t sz;
        char *buf = read_file(argv[i], &sz);
        if (buf == NULL) {
            fail(argv[i], "cannot read");
            continue;
        }
        const char *base = strrchr(argv[i], '/');
        base = base ? base + 1 : argv[i];
        round_trip(argv[i], buf, sz, base[0] == 'y' && base[1] == '_', base[0] == 'n' && base[1] == '_');
        free(buf);
    }
    printf("%d checks, %d failures\n", nbr_checks, nbr_failures);
    return nbr_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
