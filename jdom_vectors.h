/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JDOM_VECTORS_H_
#define JDOM_VECTORS_H_

/*
 * The public container type, instantiated from vector.h: jdom_parse_all
 * returns documents in a jdom_doc_ptr_vector. jdom's private containers are
 * in jdom_impl.h; the implementations of all of them are in jdom_vectors.c.
 */
#include "jstrm_export.h"
#include "vector.h"

#ifdef __cplusplus
extern "C" {
#endif

struct jdom_doc;

typedef struct jdom_doc *jdom_doc_ptr;

/* public: jdom_parse_all returns documents in one, so jdom.dll exports it */
DECLARE_VECTOR_API(jdom_doc_ptr, jdom_doc_ptr, JDOM_API)

#ifdef __cplusplus
}
#endif

#endif
