/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JDOM_VECTORS_H_
#define JDOM_VECTORS_H_

/*
 * Container types used by jdom, instantiated from vector.h.
 * The implementations are in jdom_vectors.c.
 */
#include <stddef.h>
#include <stdint.h>

#include "jstrm_export.h"
#include "vector.h"

struct jdom_member;
struct jdom_doc;

/* an open container while its document is being built */
struct jdom_frame {
    int type;            /* JDOM_ARRAY or JDOM_OBJECT */
    size_t start;        /* where its children begin in jdom_parser.pending */
    /* objects: the key for the next value, and what to do with that value */
    const char *key;
    uint32_t key_len;
    int action;          /* append, replace (last wins), or drop (first wins) */
    size_t target;       /* member to replace */
    size_t index_base;   /* this object's hash index in jdom_parser.index, if any */
    size_t index_cap;    /* 0 = no index yet */
};

typedef struct jdom_doc *jdom_doc_ptr;

DECLARE_VECTOR(jdom_member, struct jdom_member)
DECLARE_VECTOR(jdom_frame, struct jdom_frame)
DECLARE_VECTOR(jdom_slot, uint32_t)
/* public: jdom_parse_all returns documents in one, so jdom.dll exports it */
DECLARE_VECTOR_API(jdom_doc_ptr, jdom_doc_ptr, JDOM_API)

#endif
