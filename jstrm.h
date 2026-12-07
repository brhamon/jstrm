/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JSTRM_H_
#define JSTRM_H_

/*
 * Version of the jstrm and jdom libraries, which are released together.
 * JSTRM_VERSION is MAJOR * 10000 + MINOR * 100 + PATCH, for #if tests.
 */
#define JSTRM_VERSION_MAJOR 1
#define JSTRM_VERSION_MINOR 0
#define JSTRM_VERSION_PATCH 0
#define JSTRM_VERSION_STRING "1.0.0"
#define JSTRM_VERSION \
    (JSTRM_VERSION_MAJOR * 10000 + JSTRM_VERSION_MINOR * 100 + JSTRM_VERSION_PATCH)

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jstrm_export.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * SAX-style callbacks. Every callback receives the `cargo` pointer that was
 * passed to jstrm_init. Each returns true to continue parsing, or false to cancel
 * it (cancelling is a fatal error, jstrm_err_cancel).
 *
 * Strings (key_cb, string_cb) are UTF-8 and are BORROWED: the pointer is valid
 * only until the callback returns, so copy the bytes to keep them. They are
 * NUL-terminated for convenience, but sz is the true length; a JSON string may
 * contain \u0000, which appears as an embedded NUL byte.
 *
 * Integers are delivered as int64_t when they fit. Only integers from
 * INT64_MAX+1 to UINT64_MAX use number_unsigned_cb. Any other number, including
 * every number written with a fraction or exponent, uses number_double_cb.
 * Its precision is the count of significant digits in the input, capped at
 * DBL_DECIMAL_DIG; it is suitable for printf("%.*g", precision, value).
 *
 * Any callback may be NULL, in which case that event is ignored.
 */
typedef bool (*jstrm_null_cb)(void *cargo);
typedef bool (*jstrm_boolean_cb)(void *cargo, bool value);
typedef bool (*jstrm_number_int_cb)(void *cargo, int64_t value);
typedef bool (*jstrm_number_unsigned_cb)(void *cargo, uint64_t value);
typedef bool (*jstrm_number_double_cb)(void *cargo, double value, int precision);
typedef bool (*jstrm_start_object_cb)(void *cargo);
typedef bool (*jstrm_end_object_cb)(void *cargo);
typedef bool (*jstrm_start_array_cb)(void *cargo);
typedef bool (*jstrm_end_array_cb)(void *cargo);
typedef bool (*jstrm_key_cb)(void *cargo, const char *key, size_t sz);
typedef bool (*jstrm_string_cb)(void *cargo, const char *str, size_t sz);

/*
 * Called after each top-level value (document) ends, with complete = true.
 * With JSTRM_RECOVER_LINES, it is also called with complete = false when a
 * line is abandoned because of an error; discard anything received for it.
 */
typedef bool (*jstrm_end_document_cb)(void *cargo, bool complete);

/*
 * Called for every error and warning. ofs is the 0-based byte offset of the
 * offending character in the whole input; line and col are 1-based (col counts
 * code points). err is one of the jstrm_err_* values below. Returning false makes
 * a recoverable error fatal.
 */
typedef bool (*jstrm_parse_error_cb)(void *cargo, size_t ofs, size_t line, size_t col,
                                   const char *msg, int err);

/*
 * The callback table. Its layout is fixed for a major version: callbacks are
 * never added to it in a 1.x release (a new event would come with a new
 * function to install it).
 */
struct jstrm_sax {
    jstrm_null_cb null_cb;
    jstrm_boolean_cb boolean_cb;
    jstrm_number_int_cb number_int_cb;
    jstrm_number_unsigned_cb number_unsigned_cb;
    jstrm_number_double_cb number_double_cb;
    jstrm_start_object_cb start_object_cb;
    jstrm_end_object_cb end_object_cb;
    jstrm_start_array_cb start_array_cb;
    jstrm_end_array_cb end_array_cb;
    jstrm_key_cb key_cb;
    jstrm_string_cb string_cb;
    jstrm_parse_error_cb parse_error_cb;
    jstrm_end_document_cb end_document_cb;
};

/*
 * Flags for jstrm_init, selecting extensions to RFC 8259. 0 means strict
 * RFC 8259. None of them slows down parsing of input that doesn't use them.
 */
/* Accept any number of top-level values, e.g. concatenated JSON or NDJSON.
 * Values need whitespace between them only where they would otherwise run
 * together (1 2). Empty input is valid (zero documents). */
#define JSTRM_MULTI_VALUE (1u << 0)
/* JSON Lines: one value per line. Implies JSTRM_MULTI_VALUE. A value may not
 * span lines, and two values may not share one; blank lines are allowed. */
#define JSTRM_JSONL (1u << 1)
/* With JSON Lines, an error in a line is reported and counted as a warning,
 * the line is skipped (end_document_cb gets complete = false), and parsing
 * continues with the next line. Out-of-memory, cancellation, and internal
 * errors are still fatal. Implies JSTRM_JSONL. */
#define JSTRM_RECOVER_LINES (1u << 2)
/* Allow // line comments and C-style comments wherever whitespace is allowed. */
#define JSTRM_ALLOW_COMMENTS (1u << 3)
/* Allow a comma after the last element of an array or member of an object. */
#define JSTRM_ALLOW_TRAILING_COMMAS (1u << 4)
/* Allow NaN, Infinity, and -Infinity (as written by Python's json module),
 * delivered through number_double_cb with precision 0. */
#define JSTRM_ALLOW_NAN_INF (1u << 5)
/* The rest of JSON5 (https://spec.json5.org): single-quoted strings, unquoted
 * object keys, hexadecimal integers, a leading +, numbers like .5 and 5.,
 * the escapes \' \v \0 \xHH and line continuations, and additional
 * whitespace characters. Unquoted keys may use ASCII letters, digits, _ and $,
 * and any non-ASCII character; \u escapes in unquoted keys are not supported. */
#define JSTRM_JSON5_SYNTAX (1u << 6)
/* Make invalid UTF-8 and unpaired surrogate escapes errors instead of
 * warnings (they are normally replaced with U+FFFD). */
#define JSTRM_STRICT_UNICODE (1u << 7)

/*
 * jstrm owns the low 16 bits of the flags word; jstrm_init ignores the rest.
 * Libraries layered on jstrm, such as jdom, keep their own options in the
 * high 16 bits, so one unsigned can configure both. Bits 8-15 are reserved
 * for future jstrm flags: setting one is the fatal error jstrm_err_flags,
 * reported by the first jstrm_update or jstrm_finish, so a program that uses
 * a newer flag fails cleanly with an older library.
 */
#define JSTRM_FLAGS_MASK 0xffffu

/* JSON with comments, as used for VS Code and TypeScript configuration */
#define JSTRM_JSONC (JSTRM_ALLOW_COMMENTS | JSTRM_ALLOW_TRAILING_COMMAS)
/* all of JSON5 */
#define JSTRM_JSON5 (JSTRM_JSONC | JSTRM_ALLOW_NAN_INF | JSTRM_JSON5_SYNTAX)

/*
 * Default limit on how deeply arrays and objects may nest: [[1]] has depth 2.
 * Change it with jstrm_set_max_depth.
 */
#define JSTRM_DEFAULT_MAX_DEPTH 1024u

/*
 * Default limit on the length in bytes (UTF-8) of any one string or key.
 * Change it with jstrm_set_max_string.
 */
#define JSTRM_DEFAULT_MAX_STRING ((size_t)16 * 1024 * 1024)

/*
 * Parser state. The storage has a fixed size so that a parser can live on the
 * stack or inside another struct, but its contents are private: use the
 * functions below. Don't copy a struct jstrm that has been initialized.
 */
#define JSTRM_STORAGE_SIZE 512

struct jstrm {
    union {
        unsigned char bytes[JSTRM_STORAGE_SIZE];
        /* (for alignment only) */
        void *p;
        void (*f)(void);
        uint64_t u;
        double d;
    } jstrm_private_;
};

/*
 * Error identifiers. Their values are fixed: new codes may be added, but
 * existing ones never change. Only jstrm_err_utf8_decode and
 * jstrm_err_utf16_decode are recoverable (the bad input is replaced with U+FFFD and counted as a
 * warning); all others stop the parser.
 */
enum {
    jstrm_err_ok = 0,
    jstrm_err_key_not_string = 1,
    jstrm_err_utf8_decode = 2,
    jstrm_err_nomem = 3, /* memory allocation failed */
    jstrm_err_utf16_decode = 4,
    jstrm_err_str_no_quot = 5,
    jstrm_err_nest_too_deep = 6,
    jstrm_err_syntax = 7,
    jstrm_err_num_insane = 8,
    jstrm_err_cancel = 9,
    jstrm_err_array_mismatch = 10,
    jstrm_err_object_mismatch = 11,
    jstrm_err_str_too_long = 12, /* a string or key exceeded the jstrm_set_max_string limit */
    jstrm_err_internal = 13,     /* a bug in jstrm; please report it */
    jstrm_err_flags = 14,        /* a reserved flag bit was set (see JSTRM_FLAGS_MASK) */
};

/*
 * Input must be UTF-8; a UTF-8 byte order mark at the very start is ignored.
 *
 * Lifecycle: jstrm_init, then jstrm_update any number of times with consecutive
 * pieces of the input (split anywhere, even inside a UTF-8 character), then
 * jstrm_finish. jstrm_finish must always be called, even after an error, because
 * it releases the parser's memory. It returns true only if there were no fatal
 * errors: without JSTRM_MULTI_VALUE, the input must be exactly one complete
 * value; with it, any number of complete values (input ending mid-value is an
 * error, or with JSTRM_RECOVER_LINES an abandoned line).
 *
 * flags is 0 for strict RFC 8259, or a combination of the JSTRM_* flags above.
 * A top-level scalar is delivered when it ends, just before end_document_cb.
 */
JSTRM_API void jstrm_init(struct jstrm *self, const struct jstrm_sax *vtab, void *cargo,
                          unsigned flags);
JSTRM_API bool jstrm_update(struct jstrm *self, const char *input, size_t input_sz);
JSTRM_API bool jstrm_finish(struct jstrm *self);

/*
 * Limit the length in bytes of any one string or key (default
 * JSTRM_DEFAULT_MAX_STRING); longer ones are a fatal jstrm_err_str_too_long.
 * Pass SIZE_MAX for no limit. Call after jstrm_init and before jstrm_update.
 */
JSTRM_API void jstrm_set_max_string(struct jstrm *self, size_t max_bytes);

/*
 * Limit how deeply arrays and objects may nest (default
 * JSTRM_DEFAULT_MAX_DEPTH): [[1]] has depth 2, a scalar depth 0. Deeper input
 * is the fatal error jstrm_err_nest_too_deep. Pass UINT_MAX for no limit
 * other than memory (the stack takes about 2 bytes per level beyond the first
 * 32). Call after jstrm_init and before jstrm_update.
 */
JSTRM_API void jstrm_set_max_depth(struct jstrm *self, unsigned max_depth);

JSTRM_API int jstrm_errors(const struct jstrm *self);   /* fatal errors so far (0 or 1) */
JSTRM_API size_t jstrm_warnings(const struct jstrm *self); /* recoverable errors so far */
JSTRM_API size_t jstrm_documents(const struct jstrm *self); /* complete top-level values so far */
/* the JSTRM_* flags in effect: those given to jstrm_init, without jdom's bits,
 * plus the ones they imply (JSTRM_RECOVER_LINES implies JSTRM_JSONL, which
 * implies JSTRM_MULTI_VALUE) */
JSTRM_API unsigned jstrm_flags(const struct jstrm *self);

/*
 * The position of the character being processed: its absolute byte offset
 * (0-based) and its line and column (1-based). Meaningful inside a callback,
 * e.g. to report an error the client detects; for a key it is the position
 * of the : that delivered the key. Any pointer may be NULL.
 */
JSTRM_API void jstrm_position(const struct jstrm *self, size_t *ofs, size_t *line, size_t *col);
JSTRM_API const char *jstrm_state_name(const struct jstrm *self);
JSTRM_API const char *jstrm_strerror(int err);

/* The version of the library actually linked, which may differ from the
 * JSTRM_VERSION the program was compiled with: e.g. "1.0.0" and 10000. */
JSTRM_API const char *jstrm_version_string(void);
JSTRM_API unsigned jstrm_version(void);

/*
 * Utility: convert UTF-8 input into the body of a JSON string literal
 * (without the surrounding quotes), escaping as needed; non-ASCII is written
 * as \uXXXX escapes. Invalid UTF-8 becomes U+FFFD. Returns a NUL-terminated
 * string the caller must release with jstrm_free, and its length in
 * *output_sz (output_sz may be NULL), or NULL only if memory could not be
 * allocated. input may be NULL if input_sz is 0.
 */
JSTRM_API char *jstrm_utf8_to_json_string(const char *input, size_t input_sz, size_t *output_sz);

/*
 * Release memory that jstrm returned to the caller (jstrm_utf8_to_json_string).
 * Use it rather than free(): it matches the allocator jstrm was built with
 * (JSTRM_FREE), and on Windows a DLL and its user may each have their own C
 * runtime. p may be NULL.
 */
JSTRM_API void jstrm_free(void *p);

#ifdef __cplusplus
}
#endif

#endif
