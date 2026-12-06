/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JSTRM_IMPL_H_
#define JSTRM_IMPL_H_

/*
 * jstrm's private parser state: what lives inside the fixed storage of a
 * struct jstrm. Not installed; only the libraries and their tests use it.
 */
#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jstrm.h"
#include "jstrm_vectors.h"

/* nesting stack entries kept inside struct jstrm; deeper input uses the heap */
#define JSTRM_INLINE_STACK 64

/* the flags jstrm_init accepts; the other bits of JSTRM_FLAGS_MASK are reserved */
#define JSTRM_KNOWN_FLAGS                                                              \
    (JSTRM_MULTI_VALUE | JSTRM_JSONL | JSTRM_RECOVER_LINES | JSTRM_ALLOW_COMMENTS |    \
     JSTRM_ALLOW_TRAILING_COMMAS | JSTRM_ALLOW_NAN_INF | JSTRM_JSON5_SYNTAX |          \
     JSTRM_STRICT_UNICODE)

enum jstrm_scalar_type {
    jstrm_unknown,
    jstrm_null,
    jstrm_boolean,
    jstrm_string, /* the value is in struct jstrm's strbuf */
    jstrm_num_internal,
    jstrm_num_int,
    jstrm_num_unsigned,
    jstrm_num_double,
};

struct jstrm_scalar {
    enum jstrm_scalar_type typ;
    union {
        uint64_t magnitude; /* integer accumulator (jstrm_num_internal); sign separate */
        int64_t int_value;
        uint64_t unsigned_value;
        bool bool_value;
        double double_value;
    } u;
};

/* the contents of struct jstrm (jstrm.h) */
struct jstrm_impl {
    const struct jstrm_sax *vtab;
    char *buffer;
    size_t buffer_sz;
    size_t buffer_cap;
    size_t tot_bytes_processed;
    ptrdiff_t next_ofs;
    void *cargo;
    uint8_t *stack;       /* states to return to; stack_inline or the heap */
    unsigned stack_cap;   /* entries available at stack */
    unsigned depth;       /* open arrays and objects */
    unsigned max_depth;   /* limit on depth (jstrm_set_max_depth) */
    uint8_t stack_inline[JSTRM_INLINE_STACK];
    unsigned level;
    unsigned max_level;
    int state;
    int high_surrogate;
    size_t buffer_abs_ofs;
    size_t line_nbr;
    size_t col_nbr;
    struct jstrm_scalar deferred;
    char_vector strbuf; /* UTF-8 bytes of the string being parsed */
    size_t max_string;  /* limit on the size of strbuf */
    void *c_locale;     /* locale_t for strtod_l, created on first use */
    int unicode;
    unsigned flags;        /* JSTRM_* flags given to jstrm_init */
    int32_t quote;         /* the quotation mark that ends the current string */
    size_t documents;      /* completed top-level values */
    bool need_newline;     /* JSON Lines: a newline must come before the next value */
    size_t char_ofs;       /* buffer offset of the character being processed */
    int deferred_int_sign;
    int deferred_precision;
    char *p_begin;

    unsigned bad_flags;    /* reserved flag bits given to jstrm_init (jstrm_err_flags) */
    int errors;
    size_t warnings;
};

_Static_assert(sizeof(struct jstrm_impl) <= sizeof(struct jstrm),
               "struct jstrm_impl must fit in struct jstrm (raise JSTRM_STORAGE_SIZE only "
               "with an ABI change)");
_Static_assert(alignof(struct jstrm_impl) <= alignof(struct jstrm),
               "struct jstrm must be aligned for struct jstrm_impl");

static inline struct jstrm_impl *jstrm_impl(struct jstrm *p)
{
    return (struct jstrm_impl *)(void *)p;
}

static inline const struct jstrm_impl *jstrm_cimpl(const struct jstrm *p)
{
    return (const struct jstrm_impl *)(const void *)p;
}

#endif
