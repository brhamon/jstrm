/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * Uses the libraries the way a program does: linked against the built
 * libraries (shared or static), through the public headers only. The unit
 * tests compile the library sources themselves, so this is what catches a
 * function or vector that a shared library fails to export.
 */
#include <stdio.h>
#include <string.h>

#include "jdom.h"

static int checks, failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        ++checks;                                                      \
        if (!(cond)) {                                                 \
            ++failures;                                                \
            fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #cond); \
        }                                                              \
    } while (0)

/* ------------------------------------------------------------------ jstrm */

struct counts {
    int values, keys, containers, documents;
};

static bool on_value(void *cargo) { ++((struct counts *)cargo)->values; return true; }
static bool on_bool(void *cargo, bool b) { (void)b; return on_value(cargo); }
static bool on_int(void *cargo, int64_t i) { (void)i; return on_value(cargo); }
static bool on_double(void *cargo, double d, int prec) { (void)d; (void)prec; return on_value(cargo); }
static bool on_string(void *cargo, const char *s, size_t n) { (void)s; (void)n; return on_value(cargo); }
static bool on_key(void *cargo, const char *s, size_t n)
{
    (void)s; (void)n;
    ++((struct counts *)cargo)->keys;
    return true;
}
static bool on_container(void *cargo) { ++((struct counts *)cargo)->containers; return true; }
static bool on_end_document(void *cargo, bool complete)
{
    if (complete) ++((struct counts *)cargo)->documents;
    return true;
}

static void jstrm_api(void)
{
    CHECK(jstrm_version() == JSTRM_VERSION);
    CHECK(strcmp(jstrm_version_string(), JSTRM_VERSION_STRING) == 0);
    CHECK(jstrm_strerror(jstrm_err_syntax) != NULL);

    static const struct jstrm_sax sax = {
        .null_cb = on_value, .boolean_cb = on_bool, .number_int_cb = on_int,
        .number_double_cb = on_double, .string_cb = on_string, .key_cb = on_key,
        .start_object_cb = on_container, .start_array_cb = on_container,
        .end_document_cb = on_end_document,
    };
    const char *text = "{\"a\": [1, 2.5, true, null], \"b\": \"x\"} [3]";
    struct counts n = {0, 0, 0, 0};
    struct jstrm parser;
    jstrm_init(&parser, &sax, &n, JSTRM_MULTI_VALUE);
    jstrm_set_max_depth(&parser, 8);
    CHECK(jstrm_update(&parser, text, strlen(text)));
    CHECK(jstrm_finish(&parser));
    CHECK(n.values == 6 && n.keys == 2 && n.containers == 3 && n.documents == 2);
    CHECK(jstrm_errors(&parser) == 0);

    char *out = NULL;
    size_t out_sz = 0;
    CHECK(jstrm_utf8_to_json_string(&out, &out_sz, "a\"b", 3));
    CHECK(out != NULL && strcmp(out, "a\\\"b") == 0 && out_sz == 4);
    jstrm_free(out);
    jstrm_free(NULL);
}

/* ------------------------------------------------------------------- jdom */

struct buffer {
    char data[256];
    size_t len;
};

static bool to_buffer(void *cargo, const char *bytes, size_t n)
{
    struct buffer *b = (struct buffer *)cargo;
    if (n > sizeof(b->data) - 1 - b->len) return false;
    memcpy(b->data + b->len, bytes, n);
    b->len += n;
    b->data[b->len] = 0;
    return true;
}

static void jdom_api(void)
{
    /* parse, read, write */
    const char *text = "{\"name\": \"jstrm\", \"n\": [1, 2, 3]}";
    struct jdom_error err;
    struct jdom_doc *doc = jdom_parse(text, strlen(text), 0, &err);
    CHECK(doc != NULL);
    if (doc != NULL) {
        const struct jdom_value *root = jdom_root(doc);
        int64_t i = 0;
        CHECK(jdom_type(root) == JDOM_OBJECT);
        CHECK(jdom_array_size(jdom_object_get(root, "n")) == 3);
        CHECK(jdom_get_int64(jdom_pointer(root, "/n/2"), &i) && i == 3);
        size_t len = 0;
        char *s = jdom_write_string(root, 0, &len);
        CHECK(s != NULL && strcmp(s, "{\"name\":\"jstrm\",\"n\":[1,2,3]}") == 0);
        jdom_free(s);
        jdom_doc_free(doc);
    }

    /* jdom_parse_all and its vector, as documented in docs/jdom.md */
    const char *lines = "{\"a\":1}\n[2,3]\n\"four\"\n";
    jdom_doc_ptr_vector docs;
    jdom_doc_ptr_vector_init(&docs);
    CHECK(jdom_parse_all(lines, strlen(lines), JSTRM_JSONL, &docs, &err));
    CHECK(jdom_doc_ptr_vector_size(&docs) == 3);
    CHECK(jdom_doc_ptr_vector_begin(&docs) != NULL);
    for (size_t k = 0; k < jdom_doc_ptr_vector_size(&docs); ++k) {
        struct jdom_doc *d = jdom_doc_ptr_vector_get(&docs, k);
        CHECK(jdom_doc_index(d) == k);
        jdom_doc_free(d);
    }
    jdom_doc_ptr_vector_fini(&docs);

    /* build a document */
    struct jdom_doc *built = jdom_doc_new(0);
    CHECK(built != NULL);
    if (built != NULL) {
        struct jdom_value *root = jdom_mut(built, jdom_root(built));
        CHECK(jdom_set_object(built, root));
        CHECK(jdom_set_string(built, jdom_object_put(built, root, "k"), "v", 1));
        char *s = jdom_write_string(jdom_root(built), 0, NULL);
        CHECK(s != NULL && strcmp(s, "{\"k\":\"v\"}") == 0);
        jdom_free(s);
        jdom_doc_free(built);
    }

    /* the streaming writer */
    struct buffer b = {{0}, 0};
    struct jdom_writer w;
    jdom_writer_init(&w, 0, to_buffer, &b);
    CHECK(jdom_writer_begin_array(&w));
    CHECK(jdom_writer_int64(&w, -1));
    CHECK(jdom_writer_string(&w, "s", 1));
    CHECK(jdom_writer_end_array(&w));
    CHECK(jdom_writer_finish(&w));
    CHECK(strcmp(b.data, "[-1,\"s\"]") == 0);
}

int main(void)
{
    jstrm_api();
    jdom_api();
    printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
