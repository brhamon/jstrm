// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Brian Hamon
//
// The public headers from C++: they compile, and their functions link
// against the C libraries (extern "C", no name mangling).
#include <cstdio>
#include <cstring>

#include "jdom.h"

static int checks, failures;

#define CHECK(cond)                                                          \
    do {                                                                     \
        ++checks;                                                            \
        if (!(cond)) {                                                       \
            ++failures;                                                      \
            std::fprintf(stderr, "%s:%d: FAIL %s\n", __FILE__, __LINE__, #cond); \
        }                                                                    \
    } while (0)

static bool count_doc(void *cargo, const struct jdom_doc *doc)
{
    (void)doc;
    ++*static_cast<int *>(cargo);
    return true;
}

int main()
{
    CHECK(jstrm_version() == JSTRM_VERSION);

    struct jstrm_sax sax;
    std::memset(&sax, 0, sizeof sax);
    struct jstrm s;
    jstrm_init(&s, &sax, nullptr, JSTRM_JSONL);
    CHECK(jstrm_update(&s, "1\n2\n", 4));
    CHECK(jstrm_finish(&s) && jstrm_documents(&s) == 2);
    CHECK(jstrm_flags(&s) == (JSTRM_JSONL | JSTRM_MULTI_VALUE));

    int docs = 0;
    struct jdom_parser p;
    jdom_parser_init(&p, JSTRM_MULTI_VALUE, count_doc, &docs);
    CHECK(jdom_parser_update(&p, "[1] {}", 6));
    CHECK(jdom_parser_finish(&p) && docs == 2);

    jdom_doc_ptr_vector all;
    jdom_doc_ptr_vector_init(&all);
    CHECK(jdom_parse_all("1 \"a\"", 5, 0, &all, nullptr));
    CHECK(jdom_doc_ptr_vector_size(&all) == 2);
    for (size_t i = 0; i < jdom_doc_ptr_vector_size(&all); ++i) {
        jdom_doc_free(jdom_doc_ptr_vector_begin(&all)[i]);
    }
    jdom_doc_ptr_vector_fini(&all);

    struct jdom_doc *doc = jdom_parse("{\"k\":[true]}", 12, 0, nullptr);
    char *out = jdom_write_string(jdom_root(doc), 0, nullptr);
    CHECK(out != nullptr && std::strcmp(out, "{\"k\":[true]}") == 0);
    jdom_free(out);
    jdom_doc_free(doc);

    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
