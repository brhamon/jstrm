/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JDOM_IMPL_H_
#define JDOM_IMPL_H_

/*
 * jdom's private types: documents, the parser's and writer's state (what
 * lives inside the fixed storage of struct jdom_parser and struct
 * jdom_writer), and the containers they use. Not installed; only the
 * libraries and their tests use it.
 */
#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jdom.h"
#include "vector.h"

/* ---------------------------------------------------------------- documents */

struct jdom_arena_block;
struct jdom_arena {
    struct jdom_arena_block *head; /* blocks in use, newest first */
    struct jdom_arena_block *spare; /* blocks kept for reuse after a reset */
    size_t bytes;                  /* total size of all blocks */
};

struct jdom_doc {
    struct jdom_value root;
    unsigned flags;          /* JDOM_DUP_KEEP_FIRST: new objects look up the first occurrence */
    size_t index;
    size_t warnings;
    size_t truncated;
    int kind;                /* borrowed, owned (arena), or clone (one block) */
    struct jdom_arena arena; /* all documents; a clone's holds only what was added by edits */
    size_t clone_bytes;      /* clones: the size of the one exactly sized block */
};

/* ------------------------------------------------------------------- parser */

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
    /* matches (only used when there are patterns) */
    size_t count;        /* children seen so far, detached and dropped ones included (only
                            kept while live != 0) */
    uint64_t live;       /* patterns whose steps so far match the path to this container */
    uint64_t child;      /* of those, the ones the child being parsed matches */
    struct jdom_arena_block *mark_head; /* the arena before that child, if it */
    size_t mark_used;                   /* may be detached */
};

/* a compiled pattern step */
enum { JDOM_STEP_KEY, JDOM_STEP_INDEX, JDOM_STEP_ANY };
struct jdom_step {
    int kind;
    uint32_t key_len;
    const char *key; /* JDOM_STEP_KEY */
    size_t index;    /* JDOM_STEP_INDEX */
};

struct jdom_pattern {
    struct jdom_step *steps; /* one allocation, keys included */
    size_t nsteps;           /* 0 for "." */
    unsigned options;
    jdom_match_cb cb;
    void *cargo;
};

#define JDOM_MAX_PATTERNS 64

/* a parser's patterns: allocated by the first jdom_parser_match */
struct jdom_matcher {
    int n;
    uint64_t dot;    /* the "." patterns */
    uint64_t steps;  /* the others */
    uint64_t detach; /* the ones with JDOM_MATCH_DETACH */
    struct jdom_pattern pat[JDOM_MAX_PATTERNS];
};

/* internal (blocking wrappers): receives each document as an owned one */
typedef bool (*jdom_take_cb)(void *cargo, struct jdom_doc *doc);

DECLARE_VECTOR(jdom_member, struct jdom_member)
DECLARE_VECTOR(jdom_frame, struct jdom_frame)
DECLARE_VECTOR(jdom_slot, uint32_t)

/* the documents jdom_parse_all collects; it hands their storage to the caller */
typedef struct jdom_doc *jdom_doc_ptr;
DECLARE_VECTOR(jdom_doc_ptr, jdom_doc_ptr)

/* the contents of struct jdom_parser (jdom.h) */
struct jdom_parser_impl {
    struct jstrm sax;
    unsigned flags;
    struct jdom_matcher *matcher;      /* NULL until a pattern is added */
    jdom_take_cb take;                 /* internal: set by the blocking wrappers */
    void *take_cargo;
    struct jdom_doc doc;               /* the document being built (borrowed by the callback) */
    jdom_member_vector pending;        /* finished children of open containers */
    jdom_frame_vector frames;          /* open containers */
    jdom_slot_vector index;            /* hash indexes of large objects being checked */
    bool have_root;
    bool poisoned;                     /* recover mode: this document is being dropped */
    bool started;                      /* update or finish was called: no more patterns */
    bool match_values;                 /* there are patterns other than "." */
    size_t documents;
    size_t skipped;
    struct jdom_error error;
};

_Static_assert(sizeof(struct jdom_parser_impl) <= sizeof(struct jdom_parser),
               "struct jdom_parser_impl must fit in struct jdom_parser (raise "
               "JDOM_PARSER_STORAGE_SIZE only with an ABI change)");
_Static_assert(alignof(struct jdom_parser_impl) <= alignof(struct jdom_parser),
               "struct jdom_parser must be aligned for struct jdom_parser_impl");

static inline struct jdom_parser_impl *jdom_parser_impl(struct jdom_parser *p)
{
    return (struct jdom_parser_impl *)(void *)p;
}

static inline const struct jdom_parser_impl *jdom_parser_cimpl(const struct jdom_parser *p)
{
    return (const struct jdom_parser_impl *)(const void *)p;
}

/* ------------------------------------------------------------------- writer */

#define JDOM_WRITER_INLINE_STACK 32

/* the writer options jdom_writer_init accepts (bits 14-31 are reserved) */
#define JDOM_WRITE_KNOWN_FLAGS 0x3fffu
#define JDOM_WRITER_BUFFER 4096

/* the contents of struct jdom_writer (jdom.h) */
struct jdom_writer_impl {
    jdom_write_cb out;
    void *cargo;
    unsigned flags;
    bool ok;        /* no call has failed */
    bool done;      /* a complete top-level value has been written */
    bool after_key; /* in an object, a key is waiting for its value */
    char decimal_point[8];
    unsigned depth;
    unsigned stack_cap;
    uint8_t *stack; /* per open container: bit 0 object, bit 1 has entries */
    uint8_t stack_inline[JDOM_WRITER_INLINE_STACK];
    size_t n;
    char buf[JDOM_WRITER_BUFFER];
};

_Static_assert(sizeof(struct jdom_writer_impl) <= sizeof(struct jdom_writer),
               "struct jdom_writer_impl must fit in struct jdom_writer (raise "
               "JDOM_WRITER_STORAGE_SIZE only with an ABI change)");
_Static_assert(alignof(struct jdom_writer_impl) <= alignof(struct jdom_writer),
               "struct jdom_writer must be aligned for struct jdom_writer_impl");

static inline struct jdom_writer_impl *jdom_writer_impl(struct jdom_writer *w)
{
    return (struct jdom_writer_impl *)(void *)w;
}

#endif
