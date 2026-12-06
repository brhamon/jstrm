/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JDOM_H_
#define JDOM_H_

/*
 * jdom: a DOM built on the jstrm streaming parser.
 *
 * The parser calls back once for each document (an object, array, or scalar
 * at the top level of the input) with a borrowed tree. Everything the
 * accessors hand out is const. A borrowed tree is valid only until the
 * callback returns; to keep any part of it, clone it (jdom_clone).
 * jdom_parse and jdom_parse_all are blocking wrappers that return owned
 * documents. Owned documents can be modified (see "modifying documents").
 *
 * Every accessor accepts NULL and then returns a "missing" result (NULL, 0,
 * false, or JDOM_MISSING), so lookups can be chained and checked once:
 *
 *     double price;
 *     if (jdom_get_double(jdom_pointer(root, "/items/3/price"), &price)) ...
 *
 * See notes/dom-design.md for the design.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jstrm.h"
#include "jstrm_export.h"

/* ------------------------------------------------------------------ values */

enum jdom_type {
    JDOM_MISSING = 0, /* only for a NULL value pointer */
    JDOM_NULL,
    JDOM_BOOL,
    JDOM_INT,    /* fits int64_t */
    JDOM_UINT,   /* above INT64_MAX, fits uint64_t */
    JDOM_DOUBLE, /* anything with a fraction or exponent, larger integers, NaN, Infinity */
    JDOM_STRING,
    JDOM_ARRAY,
    JDOM_OBJECT,
};

struct jdom_member;

/*
 * A value: 16 bytes. The layout is public so children can be walked with
 * plain pointers, but use the accessors rather than the fields.
 */
struct jdom_value {
    uint32_t tag; /* see JDOM_TAG_* in jdom.c */
    uint32_t len; /* string bytes, array elements, or object members */
    union {
        bool b;
        int64_t i;
        uint64_t u;
        double d;
        const char *s;                     /* NUL-terminated */
        const struct jdom_value *items;    /* array: len elements */
        const struct jdom_member *members; /* object: len members */
    } u;
};

struct jdom_member {
    const char *key; /* NUL-terminated; may contain NUL, key_len is authoritative */
    uint32_t key_len;
    struct jdom_value value;
};

JDOM_API enum jdom_type jdom_type(const struct jdom_value *v);

JDOM_API bool jdom_is_null(const struct jdom_value *v);
JDOM_API bool jdom_get_bool(const struct jdom_value *v, bool *out);
/* Number conversions are exact or they fail: an integral double converts to
 * an integer if it is in range; any number converts to a double (integers
 * above 2^53 round). */
JDOM_API bool jdom_get_int64(const struct jdom_value *v, int64_t *out);
JDOM_API bool jdom_get_uint64(const struct jdom_value *v, uint64_t *out);
JDOM_API bool jdom_get_double(const struct jdom_value *v, double *out);
/* significant digits of a parsed double (0-17), as reported by jstrm; 0 for a
 * double set by jdom_set_double; -1 if not a double */
JDOM_API int jdom_double_precision(const struct jdom_value *v);
/* the string's bytes (NUL-terminated) and length; NULL if not a string. len may be NULL. */
JDOM_API const char *jdom_get_string(const struct jdom_value *v, size_t *len);

JDOM_API size_t jdom_array_size(const struct jdom_value *a);
JDOM_API const struct jdom_value *jdom_array_get(const struct jdom_value *a, size_t i);
/* for (p = begin; p != end; ++p); both NULL if not an array */
JDOM_API const struct jdom_value *jdom_array_begin(const struct jdom_value *a);
JDOM_API const struct jdom_value *jdom_array_end(const struct jdom_value *a);

JDOM_API size_t jdom_object_size(const struct jdom_value *o);
/* the member's value, or NULL; see JDOM_DUP_* for duplicated keys */
JDOM_API const struct jdom_value *jdom_object_get(const struct jdom_value *o, const char *key);
JDOM_API const struct jdom_value *jdom_object_getn(const struct jdom_value *o, const char *key,
                                                   size_t key_len);
/* members in input order; both NULL if not an object */
JDOM_API const struct jdom_member *jdom_object_begin(const struct jdom_value *o);
JDOM_API const struct jdom_member *jdom_object_end(const struct jdom_value *o);

/*
 * JSON Pointer (RFC 6901): "" is the root; "/a/0/b~1c" is member a, element
 * 0, member "b/c" (~1 is /, ~0 is ~). Array indexes must be canonical
 * decimal; "-" is never found. A malformed pointer returns NULL.
 */
JDOM_API const struct jdom_value *jdom_pointer(const struct jdom_value *root, const char *ptr);
JDOM_API const struct jdom_value *jdom_pointern(const struct jdom_value *root, const char *ptr,
                                                size_t len);

/* --------------------------------------------------------------- documents */

struct jdom_doc; /* opaque */

JDOM_API const struct jdom_value *jdom_root(const struct jdom_doc *doc);
JDOM_API size_t jdom_doc_index(const struct jdom_doc *doc);     /* 0, 1, 2, ... in the input */
JDOM_API int jdom_doc_warnings(const struct jdom_doc *doc);     /* e.g. invalid UTF-8 replaced */
JDOM_API size_t jdom_doc_memory(const struct jdom_doc *doc);    /* bytes of memory held */
JDOM_API size_t jdom_doc_truncated(const struct jdom_doc *doc); /* containers a clone replaced */
/* Free an owned document (from jdom_parse, jdom_parse_all, jdom_clone, or
 * jdom_doc_new). Never free a borrowed one. NULL is ignored. */
JDOM_API void jdom_doc_free(struct jdom_doc *doc);

/* ----------------------------------------------------------------- cloning */

#define JDOM_CLONE_ALL 0u

/*
 * Deep-copy v into a new, owned document (free it with jdom_doc_free). If
 * max_depth is not JDOM_CLONE_ALL, it is the number of container levels kept
 * below v (v itself is level 0): a container max_depth levels below v is
 * replaced by a null, which jdom_is_truncated identifies, and
 * jdom_doc_truncated counts the replacements. Returns NULL if v is NULL or
 * memory runs out.
 */
JDOM_API struct jdom_doc *jdom_clone(const struct jdom_value *v, unsigned max_depth);

/* true for a null that a clone put in place of a container */
JDOM_API bool jdom_is_truncated(const struct jdom_value *v);
/* the type a truncated null replaced (JDOM_ARRAY or JDOM_OBJECT), else
 * JDOM_MISSING; jdom_truncated_size gives its element or member count */
JDOM_API enum jdom_type jdom_truncated_type(const struct jdom_value *v);
JDOM_API size_t jdom_truncated_size(const struct jdom_value *v);

/* ----------------------------------------------------------------- options */

/*
 * jdom options share the flags word with jstrm's flags: jstrm uses the low
 * 16 bits (JSTRM_FLAGS_MASK), jdom the high 16. For example:
 *     jdom_parser_init(&p, JSTRM_JSON5 | JDOM_DUP_LAST_WINS, on_doc, ctx);
 *
 * Duplicate object keys (RFC 8259 says names SHOULD be unique), bits 16-18:
 *   000 keep all members; lookups return the last occurrence (default)
 *   001 keep all members; lookups return the first occurrence
 *   010 store only the last occurrence, in the first one's position
 *   011 store only the first occurrence (later values are parsed, then dropped)
 *   1xx a duplicate key is an error (jdom_err_duplicate_key)
 */
#define JDOM_DUP_SHIFT 16
#define JDOM_DUP_MASK (7u << JDOM_DUP_SHIFT)
#define JDOM_DUP_KEEP_LAST (0u << JDOM_DUP_SHIFT)
#define JDOM_DUP_KEEP_FIRST (1u << JDOM_DUP_SHIFT)
#define JDOM_DUP_LAST_WINS (2u << JDOM_DUP_SHIFT)
#define JDOM_DUP_FIRST_WINS (3u << JDOM_DUP_SHIFT)
#define JDOM_DUP_ERROR (4u << JDOM_DUP_SHIFT)

/* ------------------------------------------------------------------ errors */

/* error codes: jstrm_err_* (jstrm.h), plus these */
enum {
    jdom_err_duplicate_key = 100, /* with JDOM_DUP_ERROR */
    jdom_err_too_large = 101,     /* a string or container over 2^32 - 1 bytes or entries */
    jdom_err_flags = 102,         /* flags not allowed here (e.g. multi-value for jdom_parse) */
};

struct jdom_error {
    int code; /* 0 if there was no error */
    size_t offset, line, col;
    char message[96];
};

JDOM_API const char *jdom_strerror(int code); /* also covers jstrm's codes */

/* ------------------------------------------------------------------ parser */

/*
 * Called for each completed document. The document is borrowed: it and every
 * value in it are valid only until the callback returns. Return false to
 * stop parsing (jdom_parser_finish then reports jstrm_err_cancel).
 */
typedef bool (*jdom_document_cb)(void *cargo, const struct jdom_doc *doc);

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
    int warnings;
    size_t truncated;
    int kind;                /* borrowed, owned (arena), or clone (one block) */
    struct jdom_arena arena; /* all documents; a clone's holds only what was added by edits */
    size_t clone_bytes;      /* clones: the size of the one exactly sized block */
};

#include "jdom_vectors.h"

/* The parser state. It is public so it can live on the stack; treat it as opaque. */
struct jdom_parser {
    struct jstrm sax;
    unsigned flags;
    jdom_document_cb cb;
    void *cargo;
    struct jdom_doc doc;               /* the document being built (borrowed by the callback) */
    jdom_member_vector pending;        /* finished children of open containers */
    jdom_frame_vector frames;          /* open containers */
    jdom_slot_vector index;            /* hash indexes of large objects being checked */
    bool have_root;
    bool poisoned;                     /* recover mode: this document is being dropped */
    bool take;                         /* internal: the callback receives owned documents */
    size_t documents;
    size_t skipped;
    struct jdom_error error;
};

JDOM_API void jdom_parser_init(struct jdom_parser *p, unsigned flags, jdom_document_cb cb, void *cargo);
JDOM_API void jdom_parser_set_max_string(struct jdom_parser *p, size_t max_bytes);
JDOM_API void jdom_parser_set_max_depth(struct jdom_parser *p, unsigned max_depth);
JDOM_API bool jdom_parser_update(struct jdom_parser *p, const char *input, size_t sz);
/* always call: finishes parsing and frees the parser's memory */
JDOM_API bool jdom_parser_finish(struct jdom_parser *p);
/* the first fatal error (code 0 if none) */
JDOM_API const struct jdom_error *jdom_parser_error(const struct jdom_parser *p);
JDOM_API size_t jdom_parser_documents(const struct jdom_parser *p); /* delivered to the callback */
JDOM_API size_t jdom_parser_skipped(const struct jdom_parser *p);   /* lines dropped (JSTRM_RECOVER_LINES) */

/* --------------------------------------------------------- blocking wrappers */

/*
 * Parse a buffer holding exactly one document. JSTRM_MULTI_VALUE and the
 * JSON Lines flags are rejected (jdom_err_flags). Returns an owned document,
 * or NULL with *err filled in (err may be NULL).
 */
JDOM_API struct jdom_doc *jdom_parse(const char *json, size_t sz, unsigned flags, struct jdom_error *err);

/*
 * Parse a buffer of any number of documents (JSTRM_MULTI_VALUE is implied),
 * appending an owned document for each to *docs. On failure the documents
 * completed before the error are still appended; the caller frees them all.
 */
JDOM_API bool jdom_parse_all(const char *json, size_t sz, unsigned flags, jdom_doc_ptr_vector *docs,
                             struct jdom_error *err);

/* ------------------------------------------------------- modifying documents */

/*
 * Owned documents (from jdom_parse, jdom_parse_all, jdom_clone, or
 * jdom_doc_new) can be modified. A borrowed document can't; clone it first.
 *
 * Every call accepts NULL and then fails, so a chain needs one check at the
 * end. A call fails (false or NULL) for a NULL argument, the wrong type, an
 * index out of range, a size limit (2^32 - 1 bytes or entries), invalid
 * UTF-8, or lack of memory, and then leaves the document's contents
 * unchanged.
 *
 * Pointer validity is like a C++ std::vector: adding or removing entries in a
 * container may move its direct children, so pointers to them (including one
 * returned by an earlier append) become invalid. Pointers to the container
 * itself, and to values nested more deeply, stay valid. A setter invalidates
 * pointers into the value's old contents.
 *
 * Replaced and outgrown storage is kept until the document is freed
 * (jdom_doc_memory counts it); to compact a heavily edited document, clone it
 * and free the original.
 */

/* A new owned document whose root is null. flags may be 0 or
 * JDOM_DUP_KEEP_FIRST (objects created in it look up the first occurrence of
 * a duplicated key); anything else returns NULL, as running out of memory does. */
JDOM_API struct jdom_doc *jdom_doc_new(unsigned flags);

/* v as a modifiable pointer, if doc is owned and v belongs to it (its root,
 * or a value stored in its memory); otherwise NULL. */
JDOM_API struct jdom_value *jdom_mut(struct jdom_doc *doc, const struct jdom_value *v);

/* Setters replace whatever v held. */
JDOM_API bool jdom_set_null(struct jdom_doc *doc, struct jdom_value *v);
JDOM_API bool jdom_set_bool(struct jdom_doc *doc, struct jdom_value *v, bool b);
JDOM_API bool jdom_set_int64(struct jdom_doc *doc, struct jdom_value *v, int64_t i);
/* stores a JDOM_INT if u fits int64_t */
JDOM_API bool jdom_set_uint64(struct jdom_doc *doc, struct jdom_value *v, uint64_t u);
/* no recorded precision: written in the shortest form that reads back exactly */
JDOM_API bool jdom_set_double(struct jdom_doc *doc, struct jdom_value *v, double d);
/* copies len bytes, which must be valid UTF-8 (NUL is allowed); s may be NULL if len is 0 */
JDOM_API bool jdom_set_string(struct jdom_doc *doc, struct jdom_value *v, const char *s, size_t len);
JDOM_API bool jdom_set_array(struct jdom_doc *doc, struct jdom_value *v);  /* empty */
JDOM_API bool jdom_set_object(struct jdom_doc *doc, struct jdom_value *v); /* empty */
/* a deep copy of src, which may be in any document, including doc itself or inside v */
JDOM_API bool jdom_set_copy(struct jdom_doc *doc, struct jdom_value *v, const struct jdom_value *src);

/* Arrays. The new element is null, ready for a setter. */
JDOM_API struct jdom_value *jdom_array_append(struct jdom_doc *doc, struct jdom_value *a);
JDOM_API struct jdom_value *jdom_array_insert(struct jdom_doc *doc, struct jdom_value *a, size_t i);
JDOM_API bool jdom_array_remove(struct jdom_doc *doc, struct jdom_value *a, size_t i);

/* Objects. Keys are copied and must be valid UTF-8. */
/* the value of the member jdom_object_get would find, or else a new null member */
JDOM_API struct jdom_value *jdom_object_put(struct jdom_doc *doc, struct jdom_value *o, const char *key);
JDOM_API struct jdom_value *jdom_object_putn(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                                             size_t key_len);
/* always a new null member, even if the key is present */
JDOM_API struct jdom_value *jdom_object_add(struct jdom_doc *doc, struct jdom_value *o, const char *key);
JDOM_API struct jdom_value *jdom_object_addn(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                                             size_t key_len);
/* removes every member with this key; returns how many there were */
JDOM_API size_t jdom_object_remove(struct jdom_doc *doc, struct jdom_value *o, const char *key);
JDOM_API size_t jdom_object_removen(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                                    size_t key_len);
/* removes the i-th member, in iteration order */
JDOM_API bool jdom_object_remove_at(struct jdom_doc *doc, struct jdom_value *o, size_t i);

/* ------------------------------------------------------------------ writer */

/*
 * Writer options, for jdom_write, jdom_write_string, and jdom_writer_init.
 * Output is strict RFC 8259 JSON unless JDOM_WRITE_NONFINITE_JSON5 is used.
 */
/* bits 0-3: indentation; 0 = compact */
#define JDOM_WRITE_INDENT(n) ((unsigned)(n) & 0xfu) /* n = 1-8 spaces per level */
#define JDOM_WRITE_TABS 0xfu                        /* one tab per level */
#define JDOM_WRITE_PRETTY JDOM_WRITE_INDENT(2)
#define JDOM_WRITE_INDENT_MASK 0xfu

#define JDOM_WRITE_ASCII (1u << 4)     /* escape all non-ASCII as \uXXXX */
#define JDOM_WRITE_SORT_KEYS (1u << 5) /* members in bytewise key order (stable); trees only */
#define JDOM_WRITE_SHORTEST (1u << 6)  /* every double in shortest round-trip form */

/* bits 7-8: NaN and Infinity */
#define JDOM_WRITE_NONFINITE_NULL (0u << 7)  /* written as null (the default) */
#define JDOM_WRITE_NONFINITE_ERROR (1u << 7) /* the write fails */
#define JDOM_WRITE_NONFINITE_JSON5 (2u << 7) /* NaN, Infinity, -Infinity: not strict JSON */
#define JDOM_WRITE_NONFINITE_MASK (3u << 7)

#define JDOM_WRITE_ESCAPE_SLASH (1u << 9)   /* "/" as "\/" */
#define JDOM_WRITE_ESCAPE_HTML (1u << 10)   /* < > & as \u003c \u003e \u0026 */
#define JDOM_WRITE_ESCAPE_JS (1u << 11)     /* U+2028 and U+2029 as \u2028 \u2029 */
#define JDOM_WRITE_CRLF (1u << 12)          /* line breaks are \r\n */
#define JDOM_WRITE_FINAL_NEWLINE (1u << 13) /* end the output with a line break */

/*
 * Doubles: by default a parsed double is written with its recorded precision
 * (2.50 as 2.5, 1e2 as 1e+02); a double without one (jdom_set_double,
 * jdom_writer_double), or every double with JDOM_WRITE_SHORTEST, in the
 * shortest form that reads back to the identical double. A double always
 * reads back as a double (1.0, never 1).
 */

/* out receives the text in pieces; return false from it to stop writing */
typedef bool (*jdom_write_cb)(void *cargo, const char *bytes, size_t n);

/*
 * Write v. Returns false if the callback stopped it, memory ran out (only
 * possible with JDOM_WRITE_SORT_KEYS or very deep trees), or a NaN or
 * infinity met JDOM_WRITE_NONFINITE_ERROR.
 */
JDOM_API bool jdom_write(const struct jdom_value *v, unsigned flags, jdom_write_cb out, void *cargo);

/* Write v to a NUL-terminated string; free it with jdom_free. NULL on failure. */
JDOM_API char *jdom_write_string(const struct jdom_value *v, unsigned flags, size_t *len);
JDOM_API void jdom_free(void *p);

/*
 * The streaming writer: JSON from calls, with no tree. It checks the
 * structure: a key outside an object, a value where a key is due, an
 * unbalanced end, a second top-level value, or invalid UTF-8 fails the call,
 * and once a call fails every later one fails too. JDOM_WRITE_SORT_KEYS
 * applies only within jdom_writer_value.
 *
 *     struct jdom_writer w;
 *     jdom_writer_init(&w, JDOM_WRITE_PRETTY, out, cargo);
 *     jdom_writer_begin_object(&w);
 *     jdom_writer_key(&w, "n", 1);
 *     jdom_writer_int64(&w, 1);
 *     jdom_writer_end_object(&w);
 *     bool ok = jdom_writer_finish(&w);   (always call it: it frees memory)
 */
#define JDOM_WRITER_INLINE_STACK 32
#define JDOM_WRITER_BUFFER 4096

/* public so it can live on the stack; treat it as opaque */
struct jdom_writer {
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

JDOM_API void jdom_writer_init(struct jdom_writer *w, unsigned flags, jdom_write_cb out, void *cargo);
JDOM_API bool jdom_writer_begin_array(struct jdom_writer *w);
JDOM_API bool jdom_writer_end_array(struct jdom_writer *w);
JDOM_API bool jdom_writer_begin_object(struct jdom_writer *w);
JDOM_API bool jdom_writer_end_object(struct jdom_writer *w);
JDOM_API bool jdom_writer_key(struct jdom_writer *w, const char *key, size_t len);
JDOM_API bool jdom_writer_null(struct jdom_writer *w);
JDOM_API bool jdom_writer_bool(struct jdom_writer *w, bool b);
JDOM_API bool jdom_writer_int64(struct jdom_writer *w, int64_t i);
JDOM_API bool jdom_writer_uint64(struct jdom_writer *w, uint64_t u);
JDOM_API bool jdom_writer_double(struct jdom_writer *w, double d);
JDOM_API bool jdom_writer_string(struct jdom_writer *w, const char *s, size_t len);
/* a whole tree (or subtree) as one value */
JDOM_API bool jdom_writer_value(struct jdom_writer *w, const struct jdom_value *v);
/* Flush and free. True if exactly one complete value was written and every
 * call succeeded. */
JDOM_API bool jdom_writer_finish(struct jdom_writer *w);

#endif
