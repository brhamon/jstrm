/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE /* for newlocale/strtod_l on glibc */
#endif


#include "jstrm.h"
#include "jstrm_impl.h"

#include <assert.h>
#include <float.h> /* for DBL_DECIMAL_DIG */
#include <limits.h>
#include <locale.h>
#include <math.h> /* INFINITY, NAN */
#include <memory.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * Doubles are converted with strtod in the "C" locale. Where the C library has
 * strtod_l (glibc, macOS, the BSDs) or _strtod_l (MSVC), jstrm uses it with a
 * private C locale. Elsewhere it uses plain strtod, first replacing the '.' in
 * the number with the current locale's decimal point. Define
 * JSTRM_USE_STRTOD_L as 0 or 1 to override the choice.
 */
/* (after the C library headers, which define __GLIBC__) */
#ifndef JSTRM_USE_STRTOD_L
#if defined(_MSC_VER) || defined(__GLIBC__) || defined(__APPLE__) || defined(__FreeBSD__) || \
    defined(__NetBSD__) || defined(__DragonFly__)
#define JSTRM_USE_STRTOD_L 1
#else
#define JSTRM_USE_STRTOD_L 0
#endif
#endif

#if JSTRM_USE_STRTOD_L && (defined(__APPLE__) || defined(__FreeBSD__) || defined(__DragonFly__))
#include <xlocale.h> /* strtod_l */
#endif

#if JSTRM_USE_STRTOD_L
#if defined(_MSC_VER)
typedef _locale_t jstrm_locale;
#define jstrm_new_c_locale() _create_locale(LC_NUMERIC, "C")
#define jstrm_free_locale(loc) _free_locale(loc)
#define jstrm_strtod_l(s, e, loc) _strtod_l((s), (e), (loc))
#else
typedef locale_t jstrm_locale;
#define jstrm_new_c_locale() newlocale(LC_NUMERIC_MASK, "C", (locale_t)0)
#define jstrm_free_locale(loc) freelocale(loc)
#define jstrm_strtod_l(s, e, loc) strtod_l((s), (e), (loc))
#endif
#endif

#include "jstrm_alloc.h"

/*
 * BLOCKSIZE is used when calculating buffer capacity.
 * A larger value will reduce reallocations. It must be a power of two.
 */
#define BLOCKSIZE 4096

/*
 * Reasonably current compilers will define this, but just in case, supply a
 * default value.
 */
#ifndef DBL_DECIMAL_DIG
#define DBL_DECIMAL_DIG 17
#endif

/*
 * The maximum length of a string representation of a double that can be
 * converted to/from double without losing precision is:
 * sign (1), decimal point (1), exponent (5) + DBL_DECIMAL_DIG
 *
 * Anything *five times* as long could be considered insane. On an OL7 system
 * this will be 120.
 *
 * These limits need to be high enough to allow all legitimate input to be
 * faithfully parsed, and reduce attackers' ability to waste our time.
 */
#define INSANE_NUM_DIGITS (5 * (DBL_DECIMAL_DIG + 7))

/*
 * Invalid UTF-8 and unpaired UTF-16 surrogates are replaced with U+FFFD
 * REPLACEMENT CHARACTER, as recommended by the Unicode Standard.
 */
#define REPLACEMENT_CODE_POINT (0xfffd)

/* U+FEFF, skipped when it is the first character of the input */
#define BYTE_ORDER_MARK (0xfeff)

/*
 * RFC8259 section 7 (Strings):
 *   To escape an extended character that is not in the Basic Multilingual
 *   Plane, [U+0000 through U+FFFF] the character is represented as a
 *   12-character sequence, encoding the UTF-16 surrogate pair.
 */
#define UTF16HIGHSTART 0xd800
#define UTF16HIGHEND 0xdbff
#define UTF16LOSTART 0xdc00
#define UTF16LOEND 0xdfff

/* RFC8259 names for important code points */
enum {
    jstrm_begin_array = '[',
    jstrm_begin_object = '{',
    jstrm_end_array = ']',
    jstrm_end_object = '}',
    jstrm_name_separator = ':',
    jstrm_value_separator = ',',
    jstrm_newline = '\n',

    jstrm_quotation_mark = '"',
    jstrm_reverse_solidus = '\\',
    jstrm_solidus = '/',
    jstrm_ue_backspace = 'b',
    jstrm_ue_formfeed = 'f',
    jstrm_ue_linefeed = 'n',
    jstrm_ue_return = 'r',
    jstrm_ue_tab = 't',
    jstrm_ue_unicode = 'u',
};

/* machine states */
enum {
    jss_value,       /*  0 */
    jss_val_or_end,  /*  1 */
    jss_after_elem,  /*  2 */
    jss_after_key,   /*  3 */
    jss_after_value, /*  4 */
    jss_done,        /*  5 */
    jss_exp_digit,   /*  6 */
    jss_exp_sign,    /*  7 */
    jss_exp,         /*  8 */
    jss_false1,      /*  9 */
    jss_false2,      /* 10 */
    jss_false3,      /* 11 */
    jss_false4,      /* 12 */
    jss_frac_digit,  /* 13 */
    jss_frac_pt,     /* 14 */
    jss_key_or_end,  /* 15 */
    jss_key_value,   /* 16 */
    jss_null1,       /* 17 */
    jss_null2,       /* 18 */
    jss_null3,       /* 19 */
    jss_num_digit,   /* 20 */
    jss_num_sign,    /* 21 */
    jss_num_zero,    /* 22 */
    jss_str_esc,     /* 23 */
    jss_str_quote,   /* 24 */
    jss_str_uhex0,   /* 25 */
    jss_str_uhex1,   /* 26 */
    jss_str_uhex2,   /* 27 */
    jss_str_uhex3,   /* 28 */
    jss_true1,       /* 29 */
    jss_true2,       /* 30 */
    jss_true3,       /* 31 */
    jss_skip_line,     /* 32 abandoned line (JSTRM_RECOVER_LINES) */
    jss_comment_start, /* 33 after / */
    jss_line_comment,  /* 34 */
    jss_block_comment, /* 35 */
    jss_block_star,    /* 36 a * in a block comment */
    jss_ident,         /* 37 unquoted key */
    jss_hex_first,     /* 38 after 0x */
    jss_hex_digit,     /* 39 */
    jss_frac_lead,     /* 40 a number that starts with . */
    jss_str_xhex0,     /* 41 \xHH escape */
    jss_str_xhex1,     /* 42 */
    jss_str_esc_cr,    /* 43 after backslash CR (line continuation) */
    jss_str_esc0,      /* 44 after \0 */
    jss_nan1,          /* 45 */
    jss_nan2,          /* 46 */
    jss_inf1,          /* 47 */
    jss_inf2,          /* 48 */
    jss_inf3,          /* 49 */
    jss_inf4,          /* 50 */
    jss_inf5,          /* 51 */
    jss_inf6,          /* 52 */
    jss_inf7,          /* 53 */
};

static const int literal_false[] = {'f', 'a', 'l', 's', 'e'};
static const int literal_true[] = {'t', 'r', 'u', 'e'};
static const int literal_null[] = {'n', 'u', 'l', 'l'};
static const int literal_nan[] = {'N', 'a', 'N'};
static const int literal_infinity[] = {'I', 'n', 'f', 'i', 'n', 'i', 't', 'y'};

static const char *jstrm_state_names[] = {
    "value",     "val_or_end", "after_elem", "after_key",  "after_value", "done",
    "exp_digit", "exp_sign",   "exp",        "false1",     "false2",      "false3",
    "false4",    "frac_digit", "frac_pt",    "key_or_end", "key_value",   "null1",
    "null2",     "null3",      "num_digit",  "num_sign",   "num_zero",    "str_esc",
    "str_quote", "str_uhex0",  "str_uhex1",  "str_uhex2",  "str_uhex3",   "true1",
    "true2",     "true3",      "skip_line",  "comment_start", "line_comment",
    "block_comment", "block_star", "ident",  "hex_first",   "hex_digit",
    "frac_lead", "str_xhex0",  "str_xhex1",  "str_esc_cr", "str_esc0",    "nan1",
    "nan2",      "inf1",       "inf2",       "inf3",       "inf4",        "inf5",
    "inf6",      "inf7",
};

#ifndef NELTS
#define NELTS(x) (sizeof(x) / sizeof(x[0]))
#endif

_Static_assert(jss_inf7 <= UINT8_MAX, "states must fit the uint8_t nesting stack");
_Static_assert(NELTS(jstrm_state_names) == jss_inf7 + 1,
               "jstrm_state_names must name every state");

const char *jstrm_state_name(const struct jstrm *pub)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    static const char invalid_state_name[] = "(invalid)";
    const char *result = invalid_state_name;
    if (self->state >= 0 && (size_t)self->state < NELTS(jstrm_state_names)) {
        result = jstrm_state_names[self->state];
    }
    return result;
}

/*
 * Initialize the JSTRM parser
 * The _vtab points to the SAX callbacks.
 * The _cargo is passed to each SAX callback.
 */
void jstrm_init(struct jstrm *pub, const struct jstrm_sax *vtab, void *cargo,
                unsigned flags)
{
    struct jstrm_impl *self = jstrm_impl(pub);
    memset(pub, 0, sizeof(*pub));
    self->vtab = vtab;
    self->buffer = NULL;
    self->cargo = cargo;
    char_vector_init(&self->strbuf);
    self->max_string = JSTRM_DEFAULT_MAX_STRING;
    self->c_locale = NULL;

    flags &= JSTRM_FLAGS_MASK; /* the rest belong to layered libraries */
    self->bad_flags = flags & ~JSTRM_KNOWN_FLAGS; /* reported by update or finish */
    flags &= JSTRM_KNOWN_FLAGS;
    if (flags & JSTRM_RECOVER_LINES) {
        flags |= JSTRM_JSONL;
    }
    if (flags & JSTRM_JSONL) {
        flags |= JSTRM_MULTI_VALUE;
    }
    self->flags = flags;
    self->quote = jstrm_quotation_mark;

    self->stack = self->stack_inline;
    self->stack_cap = JSTRM_INLINE_STACK;
    self->depth = 0;
    self->max_depth = JSTRM_DEFAULT_MAX_DEPTH;
    self->stack[0] = jss_done;
    if (flags & JSTRM_MULTI_VALUE) {
        /* between documents; jss_done starts each one */
        self->level = 0;
        self->state = jss_done;
    } else {
        self->level = 1;
        self->state = jss_value;
    }
    self->max_level = self->level;
    self->line_nbr = self->col_nbr =
        1; /* humans prefer 1-based line and column numbers */
    self->deferred.typ = jstrm_unknown;
}

void jstrm_set_max_string(struct jstrm *pub, size_t max_bytes)
{
    struct jstrm_impl *self = jstrm_impl(pub);
    self->max_string = max_bytes;
}

void jstrm_set_max_depth(struct jstrm *pub, unsigned max_depth)
{
    struct jstrm_impl *self = jstrm_impl(pub);
    self->max_depth = max_depth;
}

int jstrm_errors(const struct jstrm *pub)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    return self->errors;
}

size_t jstrm_warnings(const struct jstrm *pub)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    return self->warnings;
}

size_t jstrm_documents(const struct jstrm *pub)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    return self->documents;
}

unsigned jstrm_flags(const struct jstrm *pub)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    return self->flags;
}

void jstrm_position(const struct jstrm *pub, size_t *ofs, size_t *line, size_t *col)
{
    const struct jstrm_impl *self = jstrm_cimpl(pub);
    if (ofs != NULL) *ofs = self->buffer_abs_ofs + self->char_ofs;
    if (line != NULL) *line = self->line_nbr;
    if (col != NULL) *col = self->col_nbr;
}

const char *jstrm_version_string(void) { return JSTRM_VERSION_STRING; }

unsigned jstrm_version(void) { return JSTRM_VERSION; }

void jstrm_free(void *p) { JSTRM_FREE(p); }

const char *jstrm_strerror(int err)
{
    switch (err) {
        case jstrm_err_ok: return "no error";
        case jstrm_err_key_not_string: return "object key is not a string";
        case jstrm_err_utf8_decode: return "invalid UTF-8";
        case jstrm_err_nomem: return "out of memory";
        case jstrm_err_utf16_decode: return "unpaired UTF-16 surrogate escape";
        case jstrm_err_str_no_quot: return "string is missing a quotation mark";
        case jstrm_err_nest_too_deep: return "nested too deeply";
        case jstrm_err_syntax: return "syntax error";
        case jstrm_err_num_insane: return "number is too long";
        case jstrm_err_cancel: return "cancelled by a callback";
        case jstrm_err_array_mismatch: return "mismatched ]";
        case jstrm_err_object_mismatch: return "mismatched }";
        case jstrm_err_str_too_long: return "string is too long";
        case jstrm_err_internal: return "internal error";
        case jstrm_err_flags: return "unknown flags";
        default: return "unknown error";
    }
}

/* results of jstrm_utf8_decode other than a code point */
enum { UTF8_INVALID = -1, UTF8_INCOMPLETE = -2 };

/*
 * Decode one UTF-8 code point from the avail (> 0) bytes at p, following the
 * Unicode Standard's well-formed byte sequences (table 3-7): no overlong forms,
 * no surrogates, nothing above U+10FFFF.
 *
 * Returns the code point and sets *width to its length in bytes. Otherwise:
 *   UTF8_INVALID: *width is the length of the maximal invalid subpart, which
 *     is replaced by one U+FFFD (the Standard's recommended practice).
 *   UTF8_INCOMPLETE: all avail bytes are a valid prefix of a longer sequence;
 *     *width is avail.
 */
static int32_t jstrm_utf8_decode(const uint8_t *p, size_t avail, int *width)
{
    uint8_t b0 = p[0];
    if (b0 < 0x80) {
        *width = 1;
        return b0;
    }
    int need; /* number of trail bytes */
    int32_t cp;
    uint8_t lo = 0x80, hi = 0xbf; /* valid range for the first trail byte */
    if (0xc2 <= b0 && b0 <= 0xdf) {
        need = 1;
        cp = b0 & 0x1f;
    } else if (0xe0 <= b0 && b0 <= 0xef) {
        need = 2;
        cp = b0 & 0x0f;
        if (b0 == 0xe0) lo = 0xa0;      /* no overlong forms */
        else if (b0 == 0xed) hi = 0x9f; /* no surrogates */
    } else if (0xf0 <= b0 && b0 <= 0xf4) {
        need = 3;
        cp = b0 & 0x07;
        if (b0 == 0xf0) lo = 0x90;      /* no overlong forms */
        else if (b0 == 0xf4) hi = 0x8f; /* nothing above U+10FFFF */
    } else {
        *width = 1; /* a trail byte, or a byte that never appears in UTF-8 */
        return UTF8_INVALID;
    }
    for (int i = 1; i <= need; ++i) {
        if ((size_t)i >= avail) {
            *width = i;
            return UTF8_INCOMPLETE;
        }
        uint8_t b = p[i];
        if (b < lo || b > hi) {
            *width = i;
            return UTF8_INVALID;
        }
        lo = 0x80;
        hi = 0xbf;
        cp = (cp << 6) | (b & 0x3f);
    }
    *width = need + 1;
    return cp;
}

static const uint8_t *jstrm_string_run(const uint8_t *p, const uint8_t *end, int32_t quote,
                                       size_t *ncols)
{
    size_t n = 0;
    while (p < end) {
        uint8_t c = *p;
        if (c < 0x80) {
            if (c < 0x20 || c == '\\' || c == (uint8_t)quote) break;
            ++p;
        } else {
            int w;
            int32_t cp = jstrm_utf8_decode(p, (size_t)(end - p), &w);
            if (cp < 0) break; /* invalid or incomplete (UTF8_* are negative) */
            p += w;
        }
        ++n;
    }
    *ncols = n;
    return p;
}

/*
 * Append n bytes to v. Returns false, leaving v unchanged, if memory could not
 * be allocated.
 */
static bool jstrm_append_bytes(char_vector *v, const char *bytes, size_t n)
{
    size_t sz = v->size;
    if (n == 0) return true; /* (data may be NULL; NULL + 0 is undefined) */
    if (n > v->capacity - sz &&
        (n > SIZE_MAX - sz || !char_vector_try_reserve(v, sz + n))) {
        return false;
    }
    /* char elements need no construction, so copy the bytes in directly
     * (and skip the out-of-line resize: this runs for every string) */
    memcpy(v->data + sz, bytes, n);
    v->size = sz + n;
    return true;
}

/*
 * The end of the run of plain string characters starting at p: printable
 * ASCII other than \ and the quote, and complete, valid UTF-8 sequences.
 * *ncols receives the number of characters (code points) in the run.
 */
static const uint8_t *jstrm_string_run(const uint8_t *p, const uint8_t *end, int32_t quote,
                                       size_t *ncols);

/* number of bytes in the UTF-8 encoding of code point cp */
static size_t jstrm_utf8_len(int32_t cp)
{
    return cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
}

/*
 * Append the UTF-8 encoding of code point cp to v. Returns false if memory
 * could not be allocated.
 */
static bool jstrm_append_utf8(char_vector *v, int32_t cp)
{
    char b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (char)(0xc0 | (cp >> 6));
        b[1] = (char)(0x80 | (cp & 0x3f));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (char)(0xe0 | (cp >> 12));
        b[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        b[2] = (char)(0x80 | (cp & 0x3f));
        n = 3;
    } else {
        b[0] = (char)(0xf0 | (cp >> 18));
        b[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
        b[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
        b[3] = (char)(0x80 | (cp & 0x3f));
        n = 4;
    }
    return jstrm_append_bytes(v, b, n);
}

char *jstrm_utf8_to_json_string(const char *input, size_t input_sz, size_t *out_sz)
{
    char_vector v;
    char_vector_init(&v);
    const uint8_t *p = (const uint8_t *)input;
    const uint8_t *p_end = input_sz ? p + input_sz : p; /* (never NULL + 0) */
    char esc[16];
    const char *piece;
    int width;
    bool ok = input_sz < SIZE_MAX && char_vector_try_reserve(&v, input_sz + 1);
    while (ok && p != p_end) {
        int32_t cp = jstrm_utf8_decode(p, (size_t)(p_end - p), &width);
        p += width;
        if (cp < 0) {
            cp = REPLACEMENT_CODE_POINT;
        }
        switch (cp) {
            case '\b': piece = "\\b"; break;
            case '\f': piece = "\\f"; break;
            case '\n': piece = "\\n"; break;
            case '\r': piece = "\\r"; break;
            case '\t': piece = "\\t"; break;
            case '\\': piece = "\\\\"; break;
            case '"': piece = "\\\""; break;
            default:
                piece = esc;
                if (' ' <= cp && cp < 0x7f) {
                    esc[0] = (char)cp;
                    esc[1] = 0;
                } else if (cp < 0x10000) {
                    snprintf(esc, sizeof(esc), "\\u%04x", (unsigned)cp);
                } else {
                    /* outside the BMP: a UTF-16 surrogate pair (RFC 8259 section 7) */
                    cp -= 0x10000;
                    snprintf(esc, sizeof(esc), "\\u%04x\\u%04x",
                             (unsigned)(UTF16HIGHSTART + (cp >> 10)),
                             (unsigned)(UTF16LOSTART + (cp & 0x3ff)));
                }
                break;
        }
        ok = jstrm_append_bytes(&v, piece, strlen(piece));
    }
    size_t sz = char_vector_size(&v);
    ok = ok && jstrm_append_bytes(&v, "", 1); /* NUL terminator */
    if (!ok) {
        char_vector_fini(&v);
        if (out_sz != NULL) *out_sz = 0;
        return NULL;
    }
    if (out_sz != NULL) *out_sz = sz;
    return char_vector_begin(&v); /* the caller takes ownership of the data */
}

static void jstrm_abandon_document(struct jstrm_impl *self, size_t pos);

/*
 * Report an error at buffer offset pos. Returns true if parsing continues
 * normally (a warning), and false if the caller must stop processing the
 * current character: either the error is fatal (self->errors is set), or, with
 * JSTRM_RECOVER_LINES, the document was abandoned and the state reset.
 */
static bool jstrm_error_helper(struct jstrm_impl *self, size_t pos, const char *msg, int err)
{
    bool ok = true;
    if (self->vtab->parse_error_cb != NULL) {
        ok = (*self->vtab->parse_error_cb)(self->cargo, self->buffer_abs_ofs + pos,
                                           self->line_nbr, self->col_nbr, msg, err);
    }
    if (err == jstrm_err_ok) {
        return ok;
    }
    /* almost all errors are unrecoverable */
    bool recoverable = (err == jstrm_err_utf8_decode || err == jstrm_err_utf16_decode) &&
                       !(self->flags & JSTRM_STRICT_UNICODE);
    if (ok && recoverable) {
        ++self->warnings;
        return true;
    }
    if (ok && (self->flags & JSTRM_RECOVER_LINES) && err != jstrm_err_nomem &&
        err != jstrm_err_cancel && err != jstrm_err_internal && err != jstrm_err_flags) {
        ++self->warnings;
        jstrm_abandon_document(self, pos);
        return false;
    }
    ++self->errors;
    return false;
}

/*
 * NUL-terminate the string in strbuf for the benefit of callbacks, and set *sz
 * to its length (not counting the NUL). Returns false on a fatal error.
 */
static bool jstrm_terminate_strbuf(struct jstrm_impl *self, size_t *sz)
{
    *sz = char_vector_size(&self->strbuf);
    if (!jstrm_append_bytes(&self->strbuf, "", 1)) {
        return jstrm_error_helper(self, self->char_ofs, "out of memory", jstrm_err_nomem);
    }
    return true;
}

/*
 * Append code point cp to the string being parsed, enforcing max_string.
 * ofs is the position of the input character responsible, for error reports.
 * Returns false on a fatal error.
 */
static bool jstrm_strbuf_append(struct jstrm_impl *self, int32_t cp, size_t ofs)
{
    size_t sz = char_vector_size(&self->strbuf);
    size_t n = jstrm_utf8_len(cp);
    if (sz > self->max_string || n > self->max_string - sz) {
        return jstrm_error_helper(self, ofs, "string is longer than the configured maximum",
                                jstrm_err_str_too_long);
    }
    if (!jstrm_append_utf8(&self->strbuf, cp)) {
        return jstrm_error_helper(self, ofs, "out of memory", jstrm_err_nomem);
    }
    return true;
}

/*
 * Parsed values are held (deferred) until the state machine is certain they are
 * complete, and we know what to do with them. This method makes the appropriate
 * SAX callback, passing the deferred value.
 */
static bool jstrm_do_deferred(struct jstrm_impl *self)
{
    bool ok = true, cb_ok = true;
    if (self->deferred.typ == jstrm_unknown) {
        return ok;
    } else if (self->deferred.typ == jstrm_num_internal) {
        /*
         * Choose an appropriate integer representation
         */
        uint64_t mag = self->deferred.u.magnitude;
        if (self->deferred_int_sign >= 0) {
            if (mag <= (uint64_t)INT64_MAX) {
                self->deferred.u.int_value = (int64_t)mag;
                self->deferred.typ = jstrm_num_int;
            } else {
                self->deferred.u.unsigned_value = mag;
                self->deferred.typ = jstrm_num_unsigned;
            }
        } else if (mag <= (uint64_t)INT64_MAX + 1) {
            /* -mag, computed without overflowing on -2^63 */
            self->deferred.u.int_value = mag == 0 ? 0 : -(int64_t)(mag - 1) - 1;
            self->deferred.typ = jstrm_num_int;
        } else {
            self->deferred.u.double_value = -(double)mag; /* correctly rounded */
            self->deferred.typ = jstrm_num_double;
            /* over 19 digits (or hex): report full precision */
            self->deferred_precision = DBL_DECIMAL_DIG;
        }
    }
    switch (self->deferred.typ) {
        case jstrm_null:
            if (self->vtab->null_cb != NULL) {
                cb_ok = (*self->vtab->null_cb)(self->cargo);
            }
            break;
        case jstrm_boolean:
            if (self->vtab->boolean_cb != NULL) {
                cb_ok =
                    (*self->vtab->boolean_cb)(self->cargo, self->deferred.u.bool_value);
            }
            break;
        case jstrm_string:
            if (self->vtab->string_cb != NULL) {
                size_t sz;
                if (jstrm_terminate_strbuf(self, &sz)) {
                    cb_ok = (*self->vtab->string_cb)(self->cargo,
                                                     char_vector_begin(&self->strbuf), sz);
                } else {
                    ok = false;
                }
            }
            break;
        case jstrm_num_int:
            if (self->vtab->number_int_cb != NULL) {
                cb_ok =
                    (*self->vtab->number_int_cb)(self->cargo, self->deferred.u.int_value);
            }
            break;
        case jstrm_num_unsigned:
            if (self->vtab->number_unsigned_cb != NULL) {
                cb_ok = (*self->vtab->number_unsigned_cb)(
                    self->cargo, self->deferred.u.unsigned_value);
            }
            break;
        case jstrm_num_double:
            if (self->vtab->number_double_cb != NULL) {
                /* a double cannot carry more significant digits than this */
                int precision = self->deferred_precision < DBL_DECIMAL_DIG
                                    ? self->deferred_precision
                                    : DBL_DECIMAL_DIG;
                cb_ok = (*self->vtab->number_double_cb)(
                    self->cargo, self->deferred.u.double_value, precision);
            }
            break;
        case jstrm_num_internal:
        case jstrm_unknown:
            /*
             * Above, when type is jstrm_num_internal, every code path converts it to
             * another type. We returned on type jstrm_unknown. Therefore, getting
             * here would be a logic error.
             */
            assert(false);
            ok = jstrm_error_helper(self, self->char_ofs, "internal error: bad deferred type",
                                    jstrm_err_internal);
            break;
    }
    if (!cb_ok) {
        ok = jstrm_error_helper(self, self->char_ofs, "parser cancelled by a scalar callback",
                                jstrm_err_cancel);
    }
    self->deferred.typ = jstrm_unknown;
    return ok;
}

/*
 * Parsed keys (object property names) are also deferred a moment by the state
 * machine. This method makes the `key_cb` SAX callback, passing the deferred
 * string.
 */
static bool jstrm_do_deferred_key(struct jstrm_impl *self)
{
    bool ok = true;
    if (self->deferred.typ != jstrm_string) {
        ok = jstrm_error_helper(self, self->char_ofs,
                              "while expecting a key, the collected value "
                              "was not of the expected type",
                              jstrm_err_key_not_string);
    } else if (self->vtab->key_cb != NULL) {
        size_t sz;
        ok = jstrm_terminate_strbuf(self, &sz);
        if (ok) {
            if (!(*self->vtab->key_cb)(self->cargo, char_vector_begin(&self->strbuf), sz)) {
                ok = jstrm_error_helper(self, self->char_ofs, "parser cancelled by key callback",
                                        jstrm_err_cancel);
            }
        }
    }
    self->deferred.typ = jstrm_unknown;
    return ok;
}

/*
 * Convert the sz bytes of number text at str to the deferred double value.
 * The state machine has fully vetted the text, so a standard library call can
 * do the (correctly rounded) conversion. strtod_l with the "C" locale is used
 * because plain strtod obeys the program's locale, and in locales whose
 * decimal separator is a comma it would stop at the '.'.
 * ofs is the input position for error reports. Returns false on a fatal error.
 */
/*
 * Clinger's fast path: if the number's significant digits form an integer
 * m < 10^15 (exact in a double) and its decimal exponent e is within
 * [-22, 22] (10^|e| is exact too), then m * 10^e or m / 10^-e is a single
 * correctly rounded operation. Returns false if the number doesn't qualify.
 * Requires double arithmetic to be evaluated in double precision.
 */
static bool jstrm_fast_double(const char *s, size_t sz, double *out)
{
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD == 0
    static const double pow10[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                   1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                   1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    size_t i = 0;
    bool negative = false;
    if (i < sz && (s[i] == '-' || s[i] == '+')) negative = s[i++] == '-';
    uint64_t m = 0;
    int digits = 0;   /* significant digits in m */
    int scale = 0;    /* decimal exponent adjustment from the point */
    bool point = false;
    for (; i < sz; ++i) {
        char c = s[i];
        if (c == '.') {
            point = true;
        } else if ('0' <= c && c <= '9') {
            if (m == 0 && c == '0') {
                /* a leading zero is not significant */
            } else if (++digits > 15) {
                return false;
            } else {
                m = m * 10 + (uint64_t)(c - '0');
            }
            if (point) --scale;
        } else {
            break; /* e or E */
        }
    }
    int e = 0;
    if (i < sz) {
        ++i; /* e */
        bool eneg = false;
        if (i < sz && (s[i] == '-' || s[i] == '+')) eneg = s[i++] == '-';
        for (; i < sz; ++i) {
            e = e * 10 + (s[i] - '0');
            if (e > 400) return false; /* far outside the fast range */
        }
        if (eneg) e = -e;
    }
    e += scale;
    double d = (double)m;
    if (m == 0) {
        /* zero, whatever the exponent */
    } else if (0 <= e && e <= 22) {
        d *= pow10[e];
    } else if (-22 <= e && e < 0) {
        d /= pow10[-e];
    } else {
        return false;
    }
    *out = negative ? -d : d;
    return true;
#else
    (void)s, (void)sz, (void)out;
    return false;
#endif
}

static bool jstrm_convert_double(struct jstrm_impl *self, const char *str, size_t sz, size_t ofs)
{
    if (jstrm_fast_double(str, sz, &self->deferred.u.double_value)) return true;
    /* the INSANE_NUM_DIGITS checks keep vetted numbers well within this */
    char text[INSANE_NUM_DIGITS + 8];
    if (sz >= sizeof(text)) {
        return jstrm_error_helper(self, ofs, "internal error: number text too long",
                                jstrm_err_internal);
    }
    char *endp;
#if JSTRM_USE_STRTOD_L
    if (self->c_locale == NULL) {
        jstrm_locale loc = jstrm_new_c_locale();
        if (loc == (jstrm_locale)0) {
            return jstrm_error_helper(self, ofs, "out of memory", jstrm_err_nomem);
        }
        self->c_locale = (void *)loc;
    }
    memcpy(text, str, sz);
    text[sz] = 0;
    double val = jstrm_strtod_l(text, &endp, (jstrm_locale)self->c_locale);
#else
    /* write the number with the current locale's decimal point (possibly
     * several bytes, e.g. U+066B), which is what plain strtod expects */
    const char *dp = localeconv()->decimal_point;
    size_t dpl = dp != NULL ? strlen(dp) : 0;
    if (dpl == 0) dp = ".", dpl = 1;
    size_t n = 0;
    for (size_t i = 0; i < sz; ++i) {
        if (str[i] == '.') {
            if (n + dpl >= sizeof(text)) {
                return jstrm_error_helper(self, ofs, "internal error: number text too long",
                                          jstrm_err_internal);
            }
            memcpy(text + n, dp, dpl);
            n += dpl;
        } else {
            text[n++] = str[i];
        }
    }
    text[n] = 0;
    double val = strtod(text, &endp);
#endif
    if (*endp != 0) {
        return jstrm_error_helper(self, ofs, "internal error: strtod rejected a vetted number",
                                jstrm_err_internal);
    }
    self->deferred.u.double_value = val;
    return true;
}

/*
 * A line feed at input offset ofs. depth is the nesting level of the document
 * around it (0 between documents). Maintains the line/column numbers and
 * enforces the JSON Lines rule that a value may not span lines. Returns false
 * if the caller must stop processing the character (see jstrm_error_helper).
 */
static bool jstrm_line_feed(struct jstrm_impl *self, size_t ofs, unsigned depth)
{
    if ((self->flags & JSTRM_JSONL) && depth > 0) {
        if (!jstrm_error_helper(self, ofs, "a JSON Lines value may not span lines",
                                jstrm_err_syntax)) {
            return false; /* if the line was abandoned, that counted the line */
        }
    }
    self->col_nbr = 0; /* the loop increments it to 1 for the next character */
    ++self->line_nbr;
    self->need_newline = false;
    return true;
}

/* whitespace that JSON5 adds to JSON's (ECMAScript WhiteSpace and LineTerminator) */
static bool jstrm_is_json5_space(int32_t cp)
{
    switch (cp) {
        case 0x0b: case 0x0c: case 0xa0: case 0x1680: case 0x2028: case 0x2029:
        case 0x202f: case 0x205f: case 0x3000: case 0xfeff:
            return true;
        default:
            return 0x2000 <= cp && cp <= 0x200a;
    }
}

/* grow the nesting stack (slow path of jstrm_reserve_stack) */
static bool jstrm_grow_stack(struct jstrm_impl *self, size_t ofs)
{
    uint8_t *p = NULL;
    if (self->stack_cap <= UINT_MAX / 2) {
        unsigned cap = self->stack_cap * 2;
        if (self->stack == self->stack_inline) {
            p = (uint8_t *)JSTRM_MALLOC(cap);
            if (p != NULL) memcpy(p, self->stack_inline, self->stack_cap);
        } else {
            p = (uint8_t *)JSTRM_REALLOC(self->stack, cap);
        }
        if (p != NULL) {
            self->stack = p;
            self->stack_cap = cap;
            return true;
        }
    }
    jstrm_error_helper(self, ofs, "out of memory", jstrm_err_nomem);
    return false;
}

/*
 * Make room to push one state. Returns false after reporting a fatal error
 * (out of memory) at buffer offset ofs.
 */
static inline bool jstrm_reserve_stack(struct jstrm_impl *self, size_t ofs)
{
    return self->level + 1 < self->stack_cap || jstrm_grow_stack(self, ofs);
}

/*
 * The part of jstrm_is_ws for extensions, kept out of line so the common case
 * stays small enough to inline.
 */
static bool jstrm_is_ws_ext(struct jstrm_impl *self, int32_t code_point, size_t ofs)
{
    if (code_point == jstrm_newline) {
        jstrm_line_feed(self, ofs, self->level);
        return true;
    }
    if (code_point == jstrm_solidus && (self->flags & JSTRM_ALLOW_COMMENTS)) {
        /* remember the state to return to after the comment */
        if (!jstrm_reserve_stack(self, ofs)) return true;
        self->stack[self->level++] = (uint8_t)self->state;
        self->state = jss_comment_start;
        return true;
    }
    return (self->flags & JSTRM_JSON5_SYNTAX) && jstrm_is_json5_space(code_point);
}

/*
 * Returns true if code_point (at input offset ofs) is whitespace, or begins a
 * comment, in which case the comment states take over. Also maintains the
 * column/line numbers.
 */
static inline bool jstrm_is_ws(struct jstrm_impl *self, int32_t code_point, size_t ofs)
{
    if (code_point == ' ' || code_point == '\t' || code_point == '\r') {
        return true;
    }
    if (code_point == jstrm_newline ||
        (self->flags & (JSTRM_ALLOW_COMMENTS | JSTRM_JSON5_SYNTAX))) {
        return jstrm_is_ws_ext(self, code_point, ofs);
    }
    return false;
}

/* JSON5 unquoted keys: ASCII identifier characters, and any non-ASCII character */
static bool jstrm_is_ident_char(int32_t cp, bool first)
{
    if (('a' <= cp && cp <= 'z') || ('A' <= cp && cp <= 'Z') || cp == '_' || cp == '$') {
        return true;
    }
    if ('0' <= cp && cp <= '9') {
        return !first;
    }
    return cp >= 0x80 && !jstrm_is_json5_space(cp);
}

/* value of hex digit cp, or -1 */
static int jstrm_hex_value(int32_t cp)
{
    if ('0' <= cp && cp <= '9') return cp - '0';
    if ('a' <= cp && cp <= 'f') return cp - 'a' + 10;
    if ('A' <= cp && cp <= 'F') return cp - 'A' + 10;
    return -1;
}

/*
 * The top-level value ended: deliver its deferred scalar (if any) and tell
 * the client. Returns false on a fatal error.
 */
static bool jstrm_complete_document(struct jstrm_impl *self)
{
    if (!jstrm_do_deferred(self)) {
        return false;
    }
    ++self->documents;
    if (self->flags & JSTRM_JSONL) {
        self->need_newline = true;
    }
    if (self->vtab->end_document_cb != NULL &&
        !(*self->vtab->end_document_cb)(self->cargo, true)) {
        return jstrm_error_helper(self, self->char_ofs, "parser cancelled by end_document callback",
                                  jstrm_err_cancel);
    }
    return true;
}

/*
 * A value ended: return to the state that follows it. If that ends the
 * top-level value, the document is complete. Returns false on a fatal error.
 * (Comments, which are not values, pop the stack directly.)
 */
static inline bool jstrm_pop(struct jstrm_impl *self)
{
    assert(self->level != 0);
    self->state = self->stack[--self->level];
    return self->level != 0 || jstrm_complete_document(self);
}

/*
 * JSTRM_RECOVER_LINES: give up on the current document after an error at
 * buffer offset pos, and skip to the next line.
 */
static void jstrm_abandon_document(struct jstrm_impl *self, size_t pos)
{
    self->level = 0;
    self->depth = 0;
    self->stack[0] = jss_done;
    self->deferred.typ = jstrm_unknown;
    self->strbuf.size = 0; /* char needs no destructor */
    self->high_surrogate = 0;
    self->p_begin = NULL;
    self->need_newline = false;
    if (pos < self->buffer_sz && self->buffer[pos] == jstrm_newline) {
        /* the error was at the end of the line, which is consumed with it */
        self->state = jss_done;
        self->col_nbr = 0;
        ++self->line_nbr;
    } else {
        self->state = jss_skip_line;
    }
    if (self->vtab->end_document_cb != NULL &&
        !(*self->vtab->end_document_cb)(self->cargo, false)) {
        jstrm_error_helper(self, pos, "parser cancelled by end_document callback",
                           jstrm_err_cancel);
    }
}

/* number text (vetted by the state machine) that is a JSON5 hex integer */
static bool jstrm_is_hex_text(const char *s, size_t sz)
{
    size_t i = 0;
    if (i < sz && (s[i] == '-' || s[i] == '+')) ++i;
    return i + 1 < sz && s[i] == '0' && (s[i + 1] == 'x' || s[i + 1] == 'X');
}

/*
 * A hex integer too large for 64 bits, correctly rounded to a double. The first
 * 16 significant digits (61 to 64 bits) are kept exactly; any nonzero digit
 * after them sets the lowest bit, a sticky bit that makes round-to-nearest
 * correct, since a double keeps only 53 bits.
 */
static double jstrm_hex_to_double(const char *s, size_t sz)
{
    size_t i = 0;
    bool negative = false;
    if (s[i] == '-' || s[i] == '+') negative = s[i++] == '-';
    i += 2; /* 0x */
    while (i < sz && s[i] == '0') ++i;
    uint64_t m = 0;
    int kept = 0, dropped = 0;
    bool sticky = false;
    for (; i < sz; ++i) {
        int digit = jstrm_hex_value((unsigned char)s[i]);
        if (kept < 16) {
            m = m * 16 + (unsigned)digit;
            ++kept;
        } else {
            ++dropped;
            sticky = sticky || digit != 0;
        }
    }
    if (sticky) m |= 1;
    double d = ldexp((double)m, 4 * dropped);
    return negative ? -d : d;
}

/* begin a number whose first character is at p */
static void jstrm_begin_number(struct jstrm_impl *self, const uint8_t *p, int sign)
{
    assert(self->p_begin == NULL);
    self->p_begin = (char *)p;
    self->deferred.typ = jstrm_num_internal;
    self->deferred.u.magnitude = 0;
    self->deferred_int_sign = sign;
    self->deferred_precision = 0;
}

/*
 * The number in progress ends just before end (ofs is its buffer offset, for
 * error reports). Returns false if the caller must stop processing.
 */
static bool jstrm_end_number(struct jstrm_impl *self, const char *end, size_t ofs)
{
    assert(self->p_begin != NULL);
    if (self->deferred.typ == jstrm_num_double) {
        size_t sz = (size_t)(end - self->p_begin);
        if (jstrm_is_hex_text(self->p_begin, sz)) {
            self->deferred.u.double_value = jstrm_hex_to_double(self->p_begin, sz);
            /* hex digits say nothing about decimal precision */
            self->deferred_precision = DBL_DECIMAL_DIG;
        } else if (!jstrm_convert_double(self, self->p_begin, sz, ofs)) {
            return false;
        }
    } else {
        /* the sign is applied when the value is delivered (jstrm_do_deferred) */
        assert(self->deferred.typ == jstrm_num_internal);
    }
    self->p_begin = NULL;
    return jstrm_pop(self);
}

/* begin matching NaN or Infinity, whose first character is cp (N or I) */
static void jstrm_begin_literal(struct jstrm_impl *self, int32_t cp, int sign)
{
    self->deferred_int_sign = sign;
    self->state = cp == 'I' ? jss_inf1 : jss_nan1;
}

/* NaN or Infinity is complete: deliver it with the sign that preceded it */
static bool jstrm_end_literal(struct jstrm_impl *self, double magnitude)
{
    self->deferred.typ = jstrm_num_double;
    self->deferred.u.double_value = self->deferred_int_sign < 0 ? -magnitude : magnitude;
    self->deferred_precision = 0;
    return jstrm_pop(self);
}

/* begin a string (or key) delimited by quote */
static void jstrm_begin_string(struct jstrm_impl *self, int32_t quote)
{
    self->state = jss_str_quote;
    self->quote = quote;
    self->deferred.typ = jstrm_string;
    self->strbuf.size = 0; /* char needs no destructor */
}

/*
 * An escaped high surrogate (\uD800-\uDBFF) was not followed by an escaped low
 * surrogate. Report it, and put REPLACEMENT_CODE_POINT in the string in its place.
 * Returns false if the error callback cancelled parsing.
 */
static bool jstrm_unpaired_high_surrogate(struct jstrm_impl *self, size_t ofs)
{
    self->high_surrogate = 0;
    if (!jstrm_error_helper(self, ofs,
                          "an escaped high "
                          "surrogate was not followed by a low surrogate",
                          jstrm_err_utf16_decode)) {
        return false;
    }
    return jstrm_strbuf_append(self, REPLACEMENT_CODE_POINT, ofs);
}

static void jstrm_process(struct jstrm_impl *self, bool eof);

/* a reserved flag bit was given to jstrm_init: fatal, before any input */
static void jstrm_flags_error(struct jstrm_impl *self)
{
    (void)jstrm_error_helper(self, 0, "unknown flags", jstrm_err_flags); /* counts the error */
}

/*
 * Pass input into the parser. Immediately process as much of the input as
 * possible, making SAX callbacks at the appropriate times.
 */
bool jstrm_update(struct jstrm *pub, const char *input, size_t input_sz)
{
    struct jstrm_impl *self = jstrm_impl(pub);
    if (self->errors == 0 && self->bad_flags != 0) {
        jstrm_flags_error(self);
    }
    if (self->errors) {
        return false;  // goodbye
    }
    if (input_sz == 0) {
        return true;
    }
    size_t held = self->buffer == NULL ? 0 : self->buffer_sz;
    if (input_sz > SIZE_MAX - BLOCKSIZE - held) {
        jstrm_error_helper(self, held, "out of memory", jstrm_err_nomem);
        return false;
    }
    size_t sz = input_sz + held;
    size_t cap = sz + BLOCKSIZE - 1;
    cap &= ~(size_t)(BLOCKSIZE - 1);
    if (self->buffer == NULL || cap > self->buffer_cap) {
        ptrdiff_t begin_ofs = self->p_begin != NULL ? self->p_begin - self->buffer : -1;
        char *tmp = (char *)JSTRM_REALLOC(self->buffer, cap);
        if (tmp == NULL) {
            jstrm_error_helper(self, held, "out of memory", jstrm_err_nomem);
            return false;
        }
        if (begin_ofs >= 0) {
            /* relocate p_begin to the new allocation */
            self->p_begin = tmp + begin_ofs;
        }
        self->buffer = tmp;
        self->buffer_cap = cap;
    }
    memcpy(self->buffer + self->buffer_sz, input, input_sz);
    self->buffer_sz = sz;

    jstrm_process(self, false);
    return self->errors == 0;
}

/*
 * Run the buffered input through the state machine. Unless eof is true, a
 * multi-byte UTF-8 sequence that is cut off at the end of the buffer is left
 * in the buffer for the next call.
 *
 * Error handling: when jstrm_error_helper (or a helper that calls it) returns
 * false, the current character is abandoned with `continue`. The loop stops if
 * the error was fatal; with JSTRM_RECOVER_LINES the state has been reset.
 */
/*
 * Digit runs in a number may extend to just before the first character that
 * would make the number too long (the INSANE_NUM_DIGITS checks), or to the
 * end of the buffer.
 */
static inline const uint8_t *jstrm_digit_limit(const struct jstrm_impl *self, const uint8_t *p_end)
{
    const uint8_t *limit = (const uint8_t *)self->p_begin + INSANE_NUM_DIGITS + 1;
    return limit < p_end ? limit : p_end;
}

/*
 * In jstrm_process: the character at p (one byte wide) begins a run of
 * single-byte characters ending just before q, all handled. Advance the loop
 * past the run, keeping the byte offset and column in step.
 */
#define JSTRM_ADVANCE_RUN(q)                                                   \
    do {                                                                       \
        size_t extra_ = (size_t)((q) - p) - 1;                                 \
        width += (int)extra_;                                                  \
        bytes_processed += extra_;                                             \
        self->col_nbr += extra_;                                               \
    } while (0)

static void jstrm_process(struct jstrm_impl *self, bool eof)
{
    if (self->buffer == NULL) {
        return;
    }
    const unsigned flags = self->flags;
    uint8_t *p;
    uint8_t *p_end = (uint8_t *)self->buffer + self->buffer_sz;
    size_t bytes_processed = self->next_ofs;
    size_t char_ofs; /* offset in buffer of the code point being processed */
    self->tot_bytes_processed -= self->next_ofs;
    int width;
    int32_t code_point;
    int digit;

    for (p = (uint8_t *)self->buffer + self->next_ofs; !self->errors && p != p_end;
         p += width, ++self->col_nbr) {
        /*
         * decode UTF-8 to code_point
         */
        if (*p < 0x80) {
            code_point = *p; /* ASCII: the common case, decoded inline */
            width = 1;
        } else {
            code_point = jstrm_utf8_decode(p, (size_t)(p_end - p), &width);
        }
        if (code_point == UTF8_INCOMPLETE) {
            if (!eof) {
                break; /* wait for the rest of this sequence */
            }
            code_point = UTF8_INVALID; /* the input ended mid-sequence */
        }
        char_ofs = bytes_processed;
        self->char_ofs = char_ofs; /* for errors reported by helpers */
        bytes_processed += width;

        if (code_point < 0) {
            code_point = REPLACEMENT_CODE_POINT;
            if (self->state != jss_skip_line &&
                !jstrm_error_helper(self, char_ofs,
                                    "while expecting a lead byte, "
                                    "found a trail byte or an illegal UTF-8 sequence",
                                    jstrm_err_utf8_decode)) {
                continue;
            }
        }

        if (code_point == BYTE_ORDER_MARK && self->buffer_abs_ofs + char_ofs == 0) {
            /*
             * RFC 8259 section 8.1: parsers may ignore a byte order mark at
             * the start of the input. It does not count as a column (the loop
             * increment restores col_nbr), but byte offsets still include it.
             */
            --self->col_nbr;
            continue;
        }

        /*
         * handle the state machine
         */
    retain:
        switch (self->state) {
            case jss_key_value:
            case jss_key_or_end:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (code_point == jstrm_quotation_mark) {
                    jstrm_begin_string(self, jstrm_quotation_mark);
                } else if (code_point == jstrm_end_object &&
                           (self->state == jss_key_or_end ||
                            (flags & JSTRM_ALLOW_TRAILING_COMMAS))) {
                    /*
                     * double pop on an empty object (or after a trailing comma)
                     */
                    if (self->level < 2) {
                        if (!jstrm_error_helper(self, char_ofs, "mismatch }",
                                                jstrm_err_object_mismatch))
                            continue;
                    }
                    --self->depth;
                    if (self->vtab->end_object_cb != NULL &&
                        !(*self->vtab->end_object_cb)(self->cargo)) {
                        jstrm_error_helper(self, char_ofs,
                                           "parser cancelled by end_object callback",
                                           jstrm_err_cancel);
                        continue;
                    }
                    --self->level;
                    if (!jstrm_pop(self)) continue;
                } else if ((flags & JSTRM_JSON5_SYNTAX) && code_point == '\'') {
                    jstrm_begin_string(self, '\'');
                } else if ((flags & JSTRM_JSON5_SYNTAX) && jstrm_is_ident_char(code_point, true)) {
                    self->deferred.typ = jstrm_string;
                    self->strbuf.size = 0; /* char needs no destructor */
                    self->state = jss_ident;
                    if (!jstrm_strbuf_append(self, code_point, char_ofs)) continue;
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            self->state == jss_key_or_end
                                                ? "expected string (key) or } "
                                                : "expected string (key)",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_ident:
                if (jstrm_is_ident_char(code_point, false)) {
                    if (!jstrm_strbuf_append(self, code_point, char_ofs)) continue;
                } else {
                    if (!jstrm_pop(self)) continue;
                    goto retain;
                }
                break;
            case jss_value:
            case jss_val_or_end:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (code_point == jstrm_quotation_mark) {
                    jstrm_begin_string(self, jstrm_quotation_mark);
                } else if (code_point == jstrm_begin_array) {
                    if (self->depth >= self->max_depth) {
                        jstrm_error_helper(self, char_ofs, "array is nested too deeply",
                                           jstrm_err_nest_too_deep);
                        continue;
                    }
                    if (!jstrm_reserve_stack(self, char_ofs)) continue;
                    self->stack[self->level++] = jss_after_elem;
                    ++self->depth;
                    if (self->level > self->max_level) {
                        self->max_level = self->level;
                    }
                    self->state = jss_val_or_end;
                    if (self->vtab->start_array_cb != NULL) {
                        if (!(*self->vtab->start_array_cb)(self->cargo)) {
                            jstrm_error_helper(self, char_ofs,
                                               "parser cancelled by start_array callback",
                                               jstrm_err_cancel);
                            continue;
                        }
                    }
                } else if (code_point == jstrm_begin_object) {
                    if (self->depth >= self->max_depth) {
                        jstrm_error_helper(self, char_ofs, "object is nested too deeply",
                                           jstrm_err_nest_too_deep);
                        continue;
                    }
                    if (!jstrm_reserve_stack(self, char_ofs)) continue;
                    self->stack[self->level++] = jss_after_key;
                    ++self->depth;
                    if (self->level > self->max_level) {
                        self->max_level = self->level;
                    }
                    self->state = jss_key_or_end;
                    if (self->vtab->start_object_cb != NULL) {
                        if (!(*self->vtab->start_object_cb)(self->cargo)) {
                            jstrm_error_helper(self, char_ofs,
                                               "parser cancelled by start_object callback",
                                               jstrm_err_cancel);
                            continue;
                        }
                    }
                } else if (code_point == 'f') {
                    self->state = jss_false1;
                } else if (code_point == 'n') {
                    self->state = jss_null1;
                } else if (code_point == 't') {
                    self->state = jss_true1;
                } else if (code_point == '-') {
                    jstrm_begin_number(self, p, -1);
                    self->state = jss_num_sign;
                } else if (code_point == '0') {
                    jstrm_begin_number(self, p, 1);
                    self->state = jss_num_zero;
                } else if ('1' <= code_point && code_point <= '9') {
                    jstrm_begin_number(self, p, 1);
                    self->deferred.u.magnitude = (uint64_t)(code_point - '0');
                    self->deferred_precision = 1;
                    self->state = jss_num_digit;
                } else if (code_point == jstrm_end_array &&
                           (self->state == jss_val_or_end ||
                            ((flags & JSTRM_ALLOW_TRAILING_COMMAS) &&
                             self->stack[self->level - 1] == jss_after_elem))) {
                    /*
                     * double pop on an empty array (or after a trailing comma)
                     */
                    if (self->level < 2) {
                        if (!jstrm_error_helper(self, char_ofs, "mismatch ]",
                                                jstrm_err_array_mismatch))
                            continue;
                    }
                    --self->depth;
                    if (self->vtab->end_array_cb != NULL &&
                        !(*self->vtab->end_array_cb)(self->cargo)) {
                        jstrm_error_helper(self, char_ofs,
                                           "parser cancelled by end_array callback",
                                           jstrm_err_cancel);
                        continue;
                    }
                    --self->level;
                    if (!jstrm_pop(self)) continue;
                } else if ((flags & JSTRM_ALLOW_NAN_INF) &&
                           (code_point == 'N' || code_point == 'I')) {
                    jstrm_begin_literal(self, code_point, 1);
                } else if ((flags & JSTRM_JSON5_SYNTAX) && code_point == '\'') {
                    jstrm_begin_string(self, '\'');
                } else if ((flags & JSTRM_JSON5_SYNTAX) && code_point == '+') {
                    jstrm_begin_number(self, p, 1);
                    self->state = jss_num_sign;
                } else if ((flags & JSTRM_JSON5_SYNTAX) && code_point == '.') {
                    jstrm_begin_number(self, p, 1);
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_frac_lead;
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while looking for a value",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_num_sign:
                if (code_point == '0') {
                    self->deferred.u.magnitude = 0;
                    self->deferred_precision = 0;
                    self->state = jss_num_zero;
                } else if ('1' <= code_point && code_point <= '9') {
                    self->deferred.u.magnitude = (uint64_t)(code_point - '0');
                    self->deferred_precision = 1;
                    self->state = jss_num_digit;
                } else if ((flags & JSTRM_ALLOW_NAN_INF) &&
                           (code_point == 'N' || code_point == 'I')) {
                    self->p_begin = NULL; /* not a number after all */
                    jstrm_begin_literal(self, code_point, self->deferred_int_sign);
                } else if ((flags & JSTRM_JSON5_SYNTAX) && code_point == '.') {
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_frac_lead;
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a signed number",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_num_zero:
                if (code_point == '.') {
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_frac_pt;
                } else if (code_point == 'e' || code_point == 'E') {
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_exp;
                } else if ((flags & JSTRM_JSON5_SYNTAX) && (code_point == 'x' || code_point == 'X')) {
                    self->state = jss_hex_first;
                } else {
                    if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                    goto retain;
                }
                break;
            case jss_num_digit:
                if ('0' <= code_point && code_point <= '9') {
                    if (p - (uint8_t *)self->p_begin > INSANE_NUM_DIGITS) {
                        if (!jstrm_error_helper(self, char_ofs,
                                                "excessively "
                                                "long integer number",
                                                jstrm_err_num_insane))
                            continue;
                    } else {
                        /*
                         * This digit and the run of digits after it (up to
                         * the length limit, checked above for each one). The
                         * leading digit is nonzero, so every digit is
                         * significant.
                         */
                        const uint8_t *q = p;
                        const uint8_t *limit = jstrm_digit_limit(self, p_end);
                        uint64_t mag = self->deferred.u.magnitude;
                        bool too_big = self->deferred.typ == jstrm_num_double;
                        do {
                            unsigned d = (unsigned)(*q - '0');
                            if (too_big) {
                                /* strtod converts it at the end */
                            } else if (mag > (UINT64_MAX - d) / 10) {
                                /* too big for any integer callback */
                                too_big = true;
                            } else {
                                mag = mag * 10 + d;
                            }
                            ++q;
                        } while (q < limit && '0' <= *q && *q <= '9');
                        self->deferred.u.magnitude = mag;
                        if (too_big) self->deferred.typ = jstrm_num_double;
                        self->deferred_precision += (int)(q - p);
                        JSTRM_ADVANCE_RUN(q);
                    }
                } else if (code_point == '.') {
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_frac_pt;
                } else if (code_point == 'e' || code_point == 'E') {
                    self->deferred.typ = jstrm_num_double;
                    self->state = jss_exp;
                } else {
                    if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                    goto retain;
                }
                break;
            case jss_frac_pt:
            case jss_frac_lead:
                if ('0' <= code_point && code_point <= '9') {
                    if (self->deferred_precision || code_point != '0') {
                        ++self->deferred_precision;
                    }
                    self->state = jss_frac_digit;
                } else if (self->state == jss_frac_pt && (flags & JSTRM_JSON5_SYNTAX)) {
                    /* JSON5 allows a trailing decimal point: 5. or 5.e3 */
                    if (code_point == 'e' || code_point == 'E') {
                        self->state = jss_exp;
                    } else {
                        if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                        goto retain;
                    }
                } else {
                    if (!jstrm_error_helper(
                            self, char_ofs,
                            "floating point numbers "
                            "must have at least one digit after the decimal point",
                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_frac_digit:
                assert(self->p_begin != NULL && self->deferred.typ == jstrm_num_double);
                if ('0' <= code_point && code_point <= '9') {
                    if (p - (uint8_t *)self->p_begin > INSANE_NUM_DIGITS) {
                        if (self->deferred_precision || code_point != '0') {
                            ++self->deferred_precision;
                        }
                        if (!jstrm_error_helper(self, char_ofs,
                                                "excessively "
                                                "long number fraction",
                                                jstrm_err_num_insane))
                            continue;
                    } else {
                        /* this digit and the run after it; leading zeros of
                         * a fraction (0.001) are not significant */
                        const uint8_t *q = p;
                        const uint8_t *limit = jstrm_digit_limit(self, p_end);
                        int prec = self->deferred_precision;
                        do {
                            if (prec || *q != '0') ++prec;
                            ++q;
                        } while (q < limit && '0' <= *q && *q <= '9');
                        self->deferred_precision = prec;
                        JSTRM_ADVANCE_RUN(q);
                    }
                } else if (code_point == 'e' || code_point == 'E') {
                    self->state = jss_exp;
                } else {
                    if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                    goto retain;
                }
                break;
            case jss_exp:
                if (code_point == '+' || code_point == '-') {
                    self->state = jss_exp_sign;
                } else if ('0' <= code_point && code_point <= '9') {
                    self->state = jss_exp_digit;
                } else {
                    // parse error "2.7e" (missing at least 1 exponent digit)
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a number with an exponent",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_exp_sign:
                if ('0' <= code_point && code_point <= '9') {
                    self->state = jss_exp_digit;
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a number with a signed exponent",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_exp_digit:
                assert(self->p_begin != NULL && self->deferred.typ == jstrm_num_double);
                if ('0' <= code_point && code_point <= '9') {
                    if (p - (uint8_t *)self->p_begin > INSANE_NUM_DIGITS) {
                        if (!jstrm_error_helper(self, char_ofs,
                                                "excessively "
                                                "long number exponent",
                                                jstrm_err_num_insane))
                            continue;
                    } else {
                        const uint8_t *q = p + 1;
                        const uint8_t *limit = jstrm_digit_limit(self, p_end);
                        while (q < limit && '0' <= *q && *q <= '9') ++q;
                        JSTRM_ADVANCE_RUN(q);
                    }
                } else {
                    if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                    goto retain;
                }
                break;
            case jss_hex_first:
            case jss_hex_digit:
                digit = jstrm_hex_value(code_point);
                if (digit >= 0) {
                    /* deferred_precision counts significant hex digits */
                    if (self->deferred_precision || digit != 0) {
                        ++self->deferred_precision;
                    }
                    if (self->deferred_precision > 30 ||
                        p - (uint8_t *)self->p_begin > INSANE_NUM_DIGITS) {
                        if (!jstrm_error_helper(self, char_ofs,
                                                "excessively long hexadecimal number",
                                                jstrm_err_num_insane))
                            continue;
                    } else if (self->deferred.typ == jstrm_num_double) {
                        /* over 64 bits: converted from the text at the end */
                    } else if (self->deferred.u.magnitude >> 60 != 0) {
                        self->deferred.typ = jstrm_num_double;
                    } else {
                        self->deferred.u.magnitude =
                            self->deferred.u.magnitude * 16 + (unsigned)digit;
                    }
                    self->state = jss_hex_digit;
                } else if (self->state == jss_hex_digit) {
                    if (!jstrm_end_number(self, (char *)p, char_ofs)) continue;
                    goto retain;
                } else {
                    if (!jstrm_error_helper(self, char_ofs, "expected a hex digit after 0x",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_false1:
            case jss_false2:
            case jss_false3:
            case jss_false4:
                if (code_point == literal_false[self->state - jss_false1 + 1]) {
                    if (self->state == jss_false4) {
                        self->deferred.typ = jstrm_boolean;
                        self->deferred.u.bool_value = false;
                        if (!jstrm_pop(self)) continue;
                    } else {
                        ++self->state;
                    }
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a boolean",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_true1:
            case jss_true2:
            case jss_true3:
                if (code_point == literal_true[self->state - jss_true1 + 1]) {
                    if (self->state == jss_true3) {
                        self->deferred.typ = jstrm_boolean;
                        self->deferred.u.bool_value = true;
                        if (!jstrm_pop(self)) continue;
                    } else {
                        ++self->state;
                    }
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a boolean",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_null1:
            case jss_null2:
            case jss_null3:
                if (code_point == literal_null[self->state - jss_null1 + 1]) {
                    if (self->state == jss_null3) {
                        self->deferred.typ = jstrm_null;
                        if (!jstrm_pop(self)) continue;
                    } else {
                        ++self->state;
                    }
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error "
                                            "while parsing a null",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_nan1:
            case jss_nan2:
                if (code_point == literal_nan[self->state - jss_nan1 + 1]) {
                    if (self->state == jss_nan2) {
                        if (!jstrm_end_literal(self, NAN)) continue;
                    } else {
                        ++self->state;
                    }
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error while parsing NaN",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_inf1:
            case jss_inf2:
            case jss_inf3:
            case jss_inf4:
            case jss_inf5:
            case jss_inf6:
            case jss_inf7:
                if (code_point == literal_infinity[self->state - jss_inf1 + 1]) {
                    if (self->state == jss_inf7) {
                        if (!jstrm_end_literal(self, INFINITY)) continue;
                    } else {
                        ++self->state;
                    }
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "syntax error while parsing Infinity",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_str_quote:
                if (self->high_surrogate != 0 && code_point != jstrm_reverse_solidus) {
                    if (!jstrm_unpaired_high_surrogate(self, char_ofs)) continue;
                }
                if (code_point == jstrm_reverse_solidus) {
                    self->state = jss_str_esc;
                } else if (code_point == self->quote) {
                    if (!jstrm_pop(self)) continue;
                } else if (code_point < ' ' &&
                           (!(flags & JSTRM_JSON5_SYNTAX) || code_point == '\n' ||
                            code_point == '\r')) {
                    /* JSON5 strings may contain raw control characters, except line breaks */
                    if (!jstrm_error_helper(self, char_ofs,
                                            "control characters "
                                            "in a string must be escaped",
                                            jstrm_err_syntax))
                        continue;
                } else {
                    /*
                     * Fast path: append this character and the run of plain
                     * characters after it (printable ASCII other than \ and
                     * the closing quote, and complete, valid UTF-8 sequences)
                     * with one copy. Anything else ends the run and gets the
                     * per-character treatment above.
                     */
                    size_t ncols;
                    const uint8_t *q = jstrm_string_run(p + width, p_end, self->quote, &ncols);
                    size_t run = (size_t)(q - p);
                    size_t sz = char_vector_size(&self->strbuf);
                    int w0;
                    if (*p >= 0x80 && jstrm_utf8_decode(p, (size_t)(p_end - p), &w0) < 0) {
                        run = 0; /* invalid input replaced with U+FFFD: append that */
                    }
                    if (run != 0 && sz <= self->max_string && run <= self->max_string - sz) {
                        if (!jstrm_append_bytes(&self->strbuf, (const char *)p, run)) {
                            jstrm_error_helper(self, char_ofs, "out of memory", jstrm_err_nomem);
                            continue;
                        }
                        /* the loop advances past the first character */
                        bytes_processed += run - (size_t)width;
                        self->col_nbr += ncols;
                        width = (int)run;
                    } else if (!jstrm_strbuf_append(self, code_point, char_ofs)) {
                        continue;
                    }
                }
                break;
            case jss_str_esc:
                if (self->high_surrogate != 0 && code_point != jstrm_ue_unicode) {
                    if (!jstrm_unpaired_high_surrogate(self, char_ofs)) continue;
                }
                self->state = jss_str_quote; /* for most escapes */
                switch (code_point) {
                    case jstrm_quotation_mark:
                    case jstrm_reverse_solidus:
                    case jstrm_solidus:
                        if (!jstrm_strbuf_append(self, code_point, char_ofs)) continue;
                        break;
                    case jstrm_ue_backspace:
                        if (!jstrm_strbuf_append(self, '\b', char_ofs)) continue;
                        break;
                    case jstrm_ue_formfeed:
                        if (!jstrm_strbuf_append(self, '\f', char_ofs)) continue;
                        break;
                    case jstrm_ue_linefeed:
                        if (!jstrm_strbuf_append(self, '\n', char_ofs)) continue;
                        break;
                    case jstrm_ue_return:
                        if (!jstrm_strbuf_append(self, '\r', char_ofs)) continue;
                        break;
                    case jstrm_ue_tab:
                        if (!jstrm_strbuf_append(self, '\t', char_ofs)) continue;
                        break;
                    case jstrm_ue_unicode:
                        self->unicode = 0;
                        self->state = jss_str_uhex0;
                        break;
                    default:
                        if (!(flags & JSTRM_JSON5_SYNTAX) || ('1' <= code_point && code_point <= '9')) {
                            self->state = jss_str_esc;
                            if (!jstrm_error_helper(self, char_ofs,
                                                    "invalid escape "
                                                    "sequence",
                                                    jstrm_err_syntax))
                                continue;
                        } else if (code_point == 'v') {
                            if (!jstrm_strbuf_append(self, '\v', char_ofs)) continue;
                        } else if (code_point == '0') {
                            self->state = jss_str_esc0;
                            if (!jstrm_strbuf_append(self, 0, char_ofs)) continue;
                        } else if (code_point == 'x') {
                            self->unicode = 0;
                            self->state = jss_str_xhex0;
                        } else if (code_point == '\n') {
                            /* line continuation: the escaped line break is dropped */
                            if (!jstrm_line_feed(self, char_ofs, self->level)) continue;
                        } else if (code_point == '\r') {
                            self->state = jss_str_esc_cr;
                        } else if (code_point == 0x2028 || code_point == 0x2029) {
                            // line continuation
                        } else {
                            /* JSON5: any other character escapes to itself, e.g. \' */
                            if (!jstrm_strbuf_append(self, code_point, char_ofs)) continue;
                        }
                        break;
                }
                break;
            case jss_str_esc0:
                if ('0' <= code_point && code_point <= '9') {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "\\0 may not be followed by a digit",
                                            jstrm_err_syntax))
                        continue;
                } else {
                    self->state = jss_str_quote;
                    goto retain;
                }
                break;
            case jss_str_esc_cr:
                self->state = jss_str_quote;
                if (code_point == jstrm_newline) {
                    /* backslash CR LF is one line continuation */
                    if (!jstrm_line_feed(self, char_ofs, self->level)) continue;
                } else {
                    goto retain;
                }
                break;
            case jss_str_xhex0:
            case jss_str_xhex1:
                digit = jstrm_hex_value(code_point);
                if (digit < 0) {
                    if (!jstrm_error_helper(self, char_ofs, "invalid hex digit in \\x escape",
                                            jstrm_err_syntax))
                        continue;
                    break;
                }
                self->unicode = (self->unicode << 4) | digit;
                if (self->state == jss_str_xhex0) {
                    self->state = jss_str_xhex1;
                } else {
                    self->state = jss_str_quote;
                    if (!jstrm_strbuf_append(self, self->unicode, char_ofs)) continue;
                }
                break;
            case jss_str_uhex0:
            case jss_str_uhex1:
            case jss_str_uhex2:
            case jss_str_uhex3:
                digit = jstrm_hex_value(code_point);
                if (digit < 0) {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "invalid hex digit in "
                                            "unicode sequence",
                                            jstrm_err_syntax))
                        continue;
                    break;
                }
                self->unicode = (self->unicode << 4) | digit;
                if (self->state != jss_str_uhex3) {
                    ++self->state;
                    break;
                }
                /* all four hex digits are in; whatever happens, the escape is done */
                self->state = jss_str_quote;
                if (UTF16HIGHSTART <= self->unicode && self->unicode <= UTF16HIGHEND) {
                    if (self->high_surrogate != 0) {
                        /* the earlier high surrogate is unpaired */
                        if (!jstrm_unpaired_high_surrogate(self, char_ofs)) continue;
                    }
                    self->high_surrogate = self->unicode; /* wait for the low half */
                } else if (UTF16LOSTART <= self->unicode && self->unicode <= UTF16LOEND) {
                    if (self->high_surrogate != 0) {
                        code_point = (((self->high_surrogate >> 6 & 0xf) + 1) << 16) |
                                     (self->high_surrogate & 0x3f) << 10 |
                                     (self->unicode & 0x3ff);
                        self->high_surrogate = 0;
                        if (!jstrm_strbuf_append(self, code_point, char_ofs)) continue;
                    } else {
                        if (!jstrm_error_helper(self, char_ofs,
                                                "an escaped low "
                                                "surrogate must be preceded by a high surrogate",
                                                jstrm_err_utf16_decode))
                            continue;
                        if (!jstrm_strbuf_append(self, REPLACEMENT_CODE_POINT, char_ofs)) continue;
                    }
                } else {
                    if (self->high_surrogate != 0) {
                        /* e.g. \ud800A */
                        if (!jstrm_unpaired_high_surrogate(self, char_ofs)) continue;
                    }
                    if (!jstrm_strbuf_append(self, self->unicode, char_ofs)) continue;
                }
                break;
            case jss_done:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (flags & JSTRM_MULTI_VALUE) {
                    if (self->need_newline) {
                        jstrm_error_helper(self, char_ofs,
                                           "JSON Lines allows only one value per line",
                                           jstrm_err_syntax);
                        continue;
                    }
                    /* begin the next document */
                    self->stack[0] = jss_done;
                    self->level = 1;
                    if (self->max_level < 1) {
                        self->max_level = 1;
                    }
                    self->state = jss_value;
                    goto retain;
                } else {
                    if (!jstrm_error_helper(self, char_ofs,
                                            "unexpected character at end", jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_after_elem:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (code_point == jstrm_value_separator) {
                    if (!jstrm_do_deferred(self)) continue;
                    if (!jstrm_reserve_stack(self, char_ofs)) continue;
                    self->stack[self->level++] = jss_after_elem;
                    if (self->level > self->max_level) {
                        self->max_level = self->level;
                    }
                    self->state = jss_value;
                } else if (code_point == jstrm_end_array) {
                    if (!jstrm_do_deferred(self)) continue;
                    if (self->level < 1) {
                        if (!jstrm_error_helper(self, char_ofs, "mismatch ]",
                                                jstrm_err_array_mismatch))
                            continue;
                    }
                    --self->depth;
                    if (self->vtab->end_array_cb != NULL &&
                        !(*self->vtab->end_array_cb)(self->cargo)) {
                        jstrm_error_helper(self, char_ofs,
                                           "parser cancelled by end_array callback",
                                           jstrm_err_cancel);
                        continue;
                    }
                    if (!jstrm_pop(self)) continue;
                } else {
                    if (!jstrm_error_helper(self, char_ofs, "expecting ] or ,",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_after_key:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (code_point == jstrm_name_separator) {
                    if (!jstrm_do_deferred_key(self)) continue;
                    if (!jstrm_reserve_stack(self, char_ofs)) continue;
                    self->stack[self->level++] = jss_after_value;
                    if (self->level > self->max_level) {
                        self->max_level = self->level;
                    }
                    self->state = jss_value;
                } else {
                    if (!jstrm_error_helper(self, char_ofs, "expected : after key",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_after_value:
                if (jstrm_is_ws(self, code_point, char_ofs)) {
                    // do nothing
                } else if (code_point == jstrm_value_separator) {
                    if (!jstrm_do_deferred(self)) continue;
                    if (!jstrm_reserve_stack(self, char_ofs)) continue;
                    self->stack[self->level++] = jss_after_key;
                    if (self->level > self->max_level) {
                        self->max_level = self->level;
                    }
                    self->state = jss_key_value;
                } else if (code_point == jstrm_end_object) {
                    if (!jstrm_do_deferred(self)) continue;
                    if (self->level < 1) {
                        if (!jstrm_error_helper(self, char_ofs, "mismatch }",
                                                jstrm_err_object_mismatch))
                            continue;
                    }
                    --self->depth;
                    if (self->vtab->end_object_cb != NULL &&
                        !(*self->vtab->end_object_cb)(self->cargo)) {
                        jstrm_error_helper(self, char_ofs,
                                           "parser cancelled by end_object callback",
                                           jstrm_err_cancel);
                        continue;
                    }
                    if (!jstrm_pop(self)) continue;
                } else {
                    if (!jstrm_error_helper(self, char_ofs, "expected } or ,",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_comment_start:
                if (code_point == jstrm_solidus) {
                    self->state = jss_line_comment;
                } else if (code_point == '*') {
                    self->state = jss_block_comment;
                } else {
                    if (!jstrm_error_helper(self, char_ofs, "expected / or * to begin a comment",
                                            jstrm_err_syntax))
                        continue;
                }
                break;
            case jss_line_comment:
                if (code_point == jstrm_newline) {
                    /* the comment ends; the line feed is whitespace after it */
                    self->state = self->stack[--self->level];
                    goto retain;
                }
                break;
            case jss_block_comment:
            case jss_block_star:
                if (code_point == '/' && self->state == jss_block_star) {
                    self->state = self->stack[--self->level];
                } else if (code_point == '*') {
                    self->state = jss_block_star;
                } else {
                    self->state = jss_block_comment;
                    if (code_point == jstrm_newline) {
                        /* the comment's level on the stack is not part of the document */
                        if (!jstrm_line_feed(self, char_ofs, self->level - 1)) continue;
                    }
                }
                break;
            case jss_skip_line:
                if (code_point == jstrm_newline) {
                    self->state = jss_done;
                    self->col_nbr = 0;
                    ++self->line_nbr;
                }
                break;
            default:
                assert(false);
                jstrm_error_helper(self, char_ofs, "internal error: invalid parser state",
                                   jstrm_err_internal);
                continue;
        }
    }

    /*
     * Consume bytes processed. We're finished with them.
     * However, if p_begin is non-NULL, make sure we don't scroll it out of the
     * buffer.
     */
    self->tot_bytes_processed += bytes_processed;
    size_t bytes_to_move;
    if (self->p_begin == NULL) {
        assert(bytes_processed <= self->buffer_sz);
        bytes_to_move = self->buffer_sz - bytes_processed;
        self->next_ofs = 0;
    } else {
        assert(self->p_begin >= self->buffer &&
               (size_t)(self->p_begin - self->buffer) <= bytes_processed);
        bytes_to_move = (size_t)(self->buffer + self->buffer_sz - self->p_begin);
        self->next_ofs = bytes_processed - (size_t)(self->p_begin - self->buffer);
    }
    size_t shift_distance = self->buffer_sz - bytes_to_move;
    if (shift_distance != 0) {
        if (bytes_to_move != 0) {
            memmove(self->buffer, self->buffer + shift_distance, bytes_to_move);
        }
        /* adjust p_begin so it points at the same byte of input in the buffer */
        if (self->p_begin != NULL) {
            self->p_begin -= shift_distance;
        }
        self->buffer_abs_ofs += shift_distance;
    }
    self->buffer_sz = bytes_to_move;
}

/*
 * The input is finished: end a number or line comment that was waiting for the
 * next character, and report a document left incomplete.
 */
static void jstrm_end_of_input(struct jstrm_impl *self)
{
    size_t pos = self->buffer_sz; /* buffer offset just past the input */
    self->char_ofs = pos;
    switch (self->state) {
        case jss_frac_pt:
            if (!(self->flags & JSTRM_JSON5_SYNTAX)) {
                break; /* 5. is incomplete */
            }
            /* fall through */
        case jss_num_zero:
        case jss_num_digit:
        case jss_frac_digit:
        case jss_exp_digit:
        case jss_hex_digit:
            /* In these states p_begin is set, so the number's text is still buffered. */
            if (!jstrm_end_number(self, self->buffer + self->buffer_sz, pos)) {
                return;
            }
            break;
        case jss_line_comment:
            self->state = self->stack[--self->level];
            break;
        case jss_skip_line:
            self->state = jss_done;
            break;
        default:
            break;
    }
    if (self->state != jss_done) {
        bool in_comment = self->state == jss_block_comment || self->state == jss_block_star;
        jstrm_error_helper(self, pos, in_comment ? "unterminated comment" : "unexpected end of input",
                           jstrm_err_syntax);
        if (self->errors == 0) {
            self->state = jss_done; /* the document was abandoned */
        }
    }
}

/*
 * When input data is finished, this method makes any final deferred callbacks,
 * and releases any resources held by the parser.
 */
bool jstrm_finish(struct jstrm *pub)
{
    struct jstrm_impl *self = jstrm_impl(pub);
    if (self->errors == 0 && self->bad_flags != 0) {
        jstrm_flags_error(self);
    }
    /*
     * Decode anything still buffered. This only happens when the input ended
     * in the middle of a multi-byte UTF-8 sequence, which is reported now.
     */
    if (self->errors == 0) {
        jstrm_process(self, true);
    }
    if (self->errors == 0) {
        jstrm_end_of_input(self);
    }
    bool ok = self->errors == 0;
    self->deferred.typ = jstrm_unknown;
    char_vector_fini(&self->strbuf);
    char_vector_init(&self->strbuf);
    if (self->stack != self->stack_inline) JSTRM_FREE(self->stack);
    self->stack = self->stack_inline;
    self->stack_cap = JSTRM_INLINE_STACK;
    JSTRM_FREE(self->buffer);
    self->buffer = NULL;
    self->buffer_sz = self->buffer_cap = 0;
    self->p_begin = NULL;
#if JSTRM_USE_STRTOD_L
    if (self->c_locale != NULL) {
        jstrm_free_locale((jstrm_locale)self->c_locale);
        self->c_locale = NULL;
    }
#endif
    return ok;
}
