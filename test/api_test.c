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

/* ------------------------------------------------------- frozen constants */

/*
 * Values compiled into programs: error codes, flag bits, and struct sizes
 * (docs/compatibility.md). The ABI check (test/abi_check.sh) can't see most
 * of these, since the error codes are anonymous enums passed as int and the
 * flags are macros, and it runs only on Linux, so they are pinned here. From
 * 1.0 on, changing one needs a new major version; new codes and flags may be
 * added.
 */
#define PIN(expr, value) _Static_assert((expr) == (value), #expr " is part of the ABI")

PIN(jstrm_err_ok, 0);
PIN(jstrm_err_key_not_string, 1);
PIN(jstrm_err_utf8_decode, 2);
PIN(jstrm_err_nomem, 3);
PIN(jstrm_err_utf16_decode, 4);
PIN(jstrm_err_str_no_quot, 5);
PIN(jstrm_err_nest_too_deep, 6);
PIN(jstrm_err_syntax, 7);
PIN(jstrm_err_num_insane, 8);
PIN(jstrm_err_cancel, 9);
PIN(jstrm_err_array_mismatch, 10);
PIN(jstrm_err_object_mismatch, 11);
PIN(jstrm_err_str_too_long, 12);
PIN(jstrm_err_internal, 13);
PIN(jstrm_err_flags, 14);
PIN(jdom_err_duplicate_key, 100);
PIN(jdom_err_too_large, 101);
PIN(jdom_err_flags, 102);
PIN(jdom_err_pattern, 103);

PIN(JDOM_MISSING, 0);
PIN(JDOM_NULL, 1);
PIN(JDOM_BOOL, 2);
PIN(JDOM_INT, 3);
PIN(JDOM_UINT, 4);
PIN(JDOM_DOUBLE, 5);
PIN(JDOM_STRING, 6);
PIN(JDOM_ARRAY, 7);
PIN(JDOM_OBJECT, 8);

PIN(JSTRM_MULTI_VALUE, 0x1u);
PIN(JSTRM_JSONL, 0x2u);
PIN(JSTRM_RECOVER_LINES, 0x4u);
PIN(JSTRM_ALLOW_COMMENTS, 0x8u);
PIN(JSTRM_ALLOW_TRAILING_COMMAS, 0x10u);
PIN(JSTRM_ALLOW_NAN_INF, 0x20u);
PIN(JSTRM_JSON5_SYNTAX, 0x40u);
PIN(JSTRM_STRICT_UNICODE, 0x80u);
PIN(JSTRM_FLAGS_MASK, 0xffffu);
PIN(JSTRM_JSONC, 0x18u);
PIN(JSTRM_JSON5, 0x78u);

PIN(JDOM_CLONE_ALL, 0u);
PIN(JDOM_MATCH_DETACH, 1u);
PIN(JDOM_DUP_SHIFT, 16);
PIN(JDOM_DUP_MASK, 0x70000u);
PIN(JDOM_DUP_KEEP_LAST, 0x00000u);
PIN(JDOM_DUP_KEEP_FIRST, 0x10000u);
PIN(JDOM_DUP_LAST_WINS, 0x20000u);
PIN(JDOM_DUP_FIRST_WINS, 0x30000u);
PIN(JDOM_DUP_ERROR, 0x40000u);

PIN(JDOM_WRITE_INDENT(3), 0x3u);
PIN(JDOM_WRITE_TABS, 0xfu);
PIN(JDOM_WRITE_PRETTY, 0x2u);
PIN(JDOM_WRITE_INDENT_MASK, 0xfu);
PIN(JDOM_WRITE_ASCII, 0x10u);
PIN(JDOM_WRITE_SORT_KEYS, 0x20u);
PIN(JDOM_WRITE_SHORTEST, 0x40u);
PIN(JDOM_WRITE_NONFINITE_NULL, 0x0u);
PIN(JDOM_WRITE_NONFINITE_ERROR, 0x80u);
PIN(JDOM_WRITE_NONFINITE_JSON5, 0x100u);
PIN(JDOM_WRITE_NONFINITE_MASK, 0x180u);
PIN(JDOM_WRITE_ESCAPE_SLASH, 0x200u);
PIN(JDOM_WRITE_ESCAPE_HTML, 0x400u);
PIN(JDOM_WRITE_ESCAPE_JS, 0x800u);
PIN(JDOM_WRITE_CRLF, 0x1000u);
PIN(JDOM_WRITE_FINAL_NEWLINE, 0x2000u);

PIN(JSTRM_STORAGE_SIZE, 512);
PIN(JDOM_PARSER_STORAGE_SIZE, 1024);
PIN(JDOM_WRITER_STORAGE_SIZE, 4608);
PIN(sizeof(struct jstrm), JSTRM_STORAGE_SIZE);
PIN(sizeof(struct jdom_parser), JDOM_PARSER_STORAGE_SIZE);
PIN(sizeof(struct jdom_writer), JDOM_WRITER_STORAGE_SIZE);
PIN(sizeof(struct jdom_value), 16); /* arrays of values are walked with pointers */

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

    size_t out_sz = 0;
    char *out = jstrm_utf8_to_json_string("a\"b", 3, &out_sz);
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

/* sums the integers a match delivers; counts the documents */
struct sums {
    int64_t total;
    size_t documents;
};

static bool on_match(void *cargo, const struct jdom_match *m)
{
    struct sums *s = (struct sums *)cargo;
    int64_t i = 0;
    if (m->doc != NULL) {
        ++s->documents;
    } else if (jdom_get_int64(m->value, &i)) {
        s->total += i;
    }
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

    /* jdom_parse_all and its array, as documented in docs/jdom.md */
    const char *lines = "{\"a\":1}\n[2,3]\n\"four\"\n";
    struct jdom_doc **docs = NULL;
    size_t ndocs = 0;
    CHECK(jdom_parse_all(lines, strlen(lines), JSTRM_JSONL, &docs, &ndocs, &err));
    CHECK(ndocs == 3 && docs != NULL);
    for (size_t k = 0; k < ndocs; ++k) {
        CHECK(jdom_doc_index(docs[k]) == k);
        jdom_doc_free(docs[k]);
    }
    jdom_free(docs);
    /* no documents: a NULL array */
    CHECK(jdom_parse_all(" ", 1, 0, &docs, &ndocs, &err) && docs == NULL && ndocs == 0);

    /* the streaming parser and matches, split input, a detached pattern */
    const char *stream = "{\"id\":7,\"data\":[1,2,3]} {\"data\":[4]}";
    struct sums sums = {0, 0};
    struct jdom_parser p;
    jdom_parser_init(&p, JSTRM_MULTI_VALUE);
    CHECK(jdom_parser_match(&p, ".data[]", JDOM_MATCH_DETACH, on_match, &sums, &err) == 0);
    CHECK(jdom_parser_match(&p, ".[\"id\"]", 0, on_match, &sums, &err) == 1);
    CHECK(jdom_parser_match(&p, ".", 0, on_match, &sums, &err) == 2);
    CHECK(jdom_parser_match(&p, ".a b", 0, on_match, &sums, &err) == -1 && err.code == jdom_err_pattern &&
          err.offset == 2);
    CHECK(jdom_parser_update(&p, stream, 10));
    CHECK(jdom_parser_update(&p, stream + 10, strlen(stream) - 10));
    CHECK(jdom_parser_finish(&p));
    CHECK(sums.total == 17 && sums.documents == 2 && jdom_parser_documents(&p) == 2);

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
