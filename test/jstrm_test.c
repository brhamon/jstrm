/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * jstrm_test - regression and chunk-boundary tests for the jstrm parser.
 *
 * Every input is parsed once as a single buffer, then again fed in chunks of
 * many different sizes. Each parse records its SAX callbacks (including error
 * callbacks with their positions) as a text event log. A streaming parser must
 * produce byte-identical logs no matter how the input is split.
 *
 * Usage: jstrm_test [FILE...]
 *   With no arguments, only the built-in cases run. Files named y_* must parse
 *   cleanly; files named n_* must fail; others need only be chunk-consistent.
 */
#include <inttypes.h>
#include <locale.h>
#include <stdarg.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jstrm.h"

/* -------------------------------------------------------------- allocation */

/*
 * jstrm is compiled with JSTRM_MALLOC/JSTRM_REALLOC/JSTRM_FREE pointing here (see the
 * Makefile), so tests can count its allocations and make the Nth one fail.
 */
static long alloc_count;     /* allocations attempted since the last reset */
static long alloc_fail_at;   /* fail the allocation with this count; 0 = never */

void *test_malloc(size_t sz)
{
    if (++alloc_count == alloc_fail_at) return NULL;
    return malloc(sz);
}

void *test_realloc(void *ptr, size_t sz)
{
    if (++alloc_count == alloc_fail_at) return NULL;
    return realloc(ptr, sz);
}

void test_free(void *ptr) { free(ptr); }

/* ---------------------------------------------------------------- event log */

struct log {
    char *buf;
    size_t sz;
    size_t cap;
    int warnings_seen;
    long events; /* callbacks so far */
};

static long cancel_at; /* if nonzero, the callback for this event returns false */

/* count a callback; returns its result */
static bool next_event(struct log *lg) { return ++lg->events != cancel_at; }

static void log_append(struct log *lg, const char *fmt, ...)
{
    va_list ap;
    for (;;) {
        size_t avail = lg->cap - lg->sz;
        va_start(ap, fmt);
        /* the buffer starts out NULL, and NULL + 0 is undefined */
        int n = vsnprintf(lg->buf != NULL ? lg->buf + lg->sz : NULL, avail, fmt, ap);
        va_end(ap);
        if (n < 0) abort();
        if ((size_t)n < avail) {
            lg->sz += (size_t)n;
            return;
        }
        lg->cap = lg->cap * 2 + (size_t)n + 64;
        lg->buf = realloc(lg->buf, lg->cap);
        if (lg->buf == NULL) abort();
    }
}

static void log_bytes(struct log *lg, char tag, const char *s, size_t sz)
{
    log_append(lg, "%c\"", tag);
    for (size_t i = 0; i < sz; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == '"' || c == '\\' || c >= 0x7f) {
            log_append(lg, "\\x%02x", c);
        } else {
            log_append(lg, "%c", c);
        }
    }
    log_append(lg, "\" ");
}

static bool cb_null(void *c) { log_append(c, "n "); return next_event(c); }
static bool cb_bool(void *c, bool v) { log_append(c, v ? "t " : "f "); return next_event(c); }
static bool cb_int(void *c, int64_t v) { log_append(c, "i%" PRId64 " ", v); return next_event(c); }
static bool cb_uns(void *c, uint64_t v) { log_append(c, "u%" PRIu64 " ", v); return next_event(c); }
static bool cb_dbl(void *c, double v, int prec)
{
    /* format like the "C" locale even when the locale tests change LC_NUMERIC */
    char num[64];
    if (isnan(v)) {
        /* spelled the same everywhere (MSVC's printf gives "-nan(ind)") */
        snprintf(num, sizeof(num), "%snan", signbit(v) ? "-" : "");
    } else {
        snprintf(num, sizeof(num), "%.17g", v);
    }
    for (char *q = num; *q; ++q) {
        if (*q == ',') *q = '.';
    }
    log_append(c, "d%s/%d ", num, prec);
    return next_event(c);
}
static bool cb_sobj(void *c) { log_append(c, "{ "); return next_event(c); }
static bool cb_eobj(void *c) { log_append(c, "} "); return next_event(c); }
static bool cb_sarr(void *c) { log_append(c, "[ "); return next_event(c); }
static bool cb_earr(void *c) { log_append(c, "] "); return next_event(c); }
static bool cb_key(void *c, const char *s, size_t sz)
{
    if (s[sz] != 0) log_append(c, "UNTERMINATED ");
    log_bytes(c, 'k', s, sz);
    return next_event(c);
}
static bool cb_str(void *c, const char *s, size_t sz)
{
    if (s[sz] != 0) log_append(c, "UNTERMINATED ");
    log_bytes(c, 's', s, sz);
    return next_event(c);
}
static bool cb_err(void *c, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    (void)msg;
    log_append(c, "E%d@%zu:%zu:%zu ", err, ofs, line, col);
    return next_event(c);
}

static bool log_documents; /* log end_document: D (complete) or X (abandoned) */
static bool cb_doc(void *c, bool complete)
{
    if (log_documents) log_append(c, complete ? "D " : "X ");
    return next_event(c);
}

static const struct jstrm_sax log_sax = {
    cb_null, cb_bool, cb_int, cb_uns, cb_dbl, cb_sobj,
    cb_eobj, cb_sarr, cb_earr, cb_key, cb_str, cb_err, cb_doc,
};

/* ------------------------------------------------------------------ parsing */

struct result {
    struct log log;
    bool ok;
    size_t warnings;
    bool update_lied; /* jstrm_update returned true although a fatal error occurred */
};

static void result_fini(struct result *r) { free(r->log.buf); }

static size_t max_string; /* if nonzero, passed to jstrm_set_max_string */
static unsigned parse_flags; /* passed to jstrm_init */
static unsigned max_depth; /* if nonzero, passed to jstrm_set_max_depth */

/*
 * Parse input, feeding it in chunks of `chunk` bytes (0 means all at once).
 */
static struct result parse(const char *input, size_t sz, size_t chunk)
{
    struct result r;
    memset(&r, 0, sizeof(r));
    struct jstrm p;
    jstrm_init(&p, &log_sax, &r.log, parse_flags);
    if (max_string != 0) jstrm_set_max_string(&p, max_string);
    if (max_depth != 0) jstrm_set_max_depth(&p, max_depth);
    if (chunk == 0) chunk = sz ? sz : 1;
    bool ok = true;
    for (size_t ofs = 0; ok && ofs < sz; ofs += chunk) {
        size_t n = sz - ofs < chunk ? sz - ofs : chunk;
        ok = jstrm_update(&p, input + ofs, n);
        if (ok && jstrm_errors(&p)) r.update_lied = true;
    }
    if (ok) {
        ok = jstrm_finish(&p);
    } else {
        jstrm_finish(&p); /* release resources */
    }
    r.ok = ok;
    r.warnings = jstrm_warnings(&p);
    log_append(&r.log, ok ? "OK" : "FAIL");
    return r;
}

/* ------------------------------------------------------------------ checks */

static int nbr_checks, nbr_failures;

static void fail(const char *name, const char *fmt, ...)
{
    va_list ap;
    ++nbr_failures;
    fprintf(stderr, "FAIL %s: ", name);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/*
 * Parse whole, then at many chunk sizes; every log must match the whole parse.
 * Returns the whole-buffer result (caller must result_fini it).
 */
static struct result check_chunking(const char *name, const char *input, size_t sz)
{
    static const size_t big_sizes[] = {31, 64, 127, 4095, 4096, 4097};
    struct result whole = parse(input, sz, 0);
    ++nbr_checks;
    if (whole.update_lied) {
        fail(name, "jstrm_update returned true after a fatal error");
    }
    size_t max_small = sz < 17 ? sz : 17;
    size_t nbig = sizeof(big_sizes) / sizeof(big_sizes[0]);
    for (size_t i = 0; i < max_small + nbig; ++i) {
        size_t chunk = i < max_small ? i + 1 : big_sizes[i - max_small];
        if (chunk >= sz && i >= max_small) break;
        struct result r = parse(input, sz, chunk);
        ++nbr_checks;
        if (r.log.sz != whole.log.sz || memcmp(r.log.buf, whole.log.buf, r.log.sz) != 0) {
            fail(name, "chunk size %zu differs from whole-buffer parse\n"
                 "  whole: %.*s\n  chunk: %.*s",
                 chunk, (int)whole.log.sz, whole.log.buf, (int)r.log.sz, r.log.buf);
            result_fini(&r);
            break; /* one report per input is enough */
        }
        result_fini(&r);
    }
    return whole;
}

/* -------------------------------------------------------- built-in cases */

struct tcase {
    const char *name;
    const char *input;
    const char *expect; /* exact whole-buffer event log */
};

static const struct tcase cases[] = {
    /* basics */
    {"empty array", "[]", "[ ] OK"},
    {"empty object", "{}", "{ } OK"},
    {"nested empties", "[[],{},[{}]]", "[ [ ] { } [ { } ] ] OK"},
    {"scalars", "[null,true,false,0,-1,12,\"x\"]",
     "[ n t f i0 i-1 i12 s\"x\" ] OK"},
    {"object", "{\"a\":1,\"b\":[2]}", "{ k\"a\" i1 k\"b\" [ i2 ] } OK"},
    {"top-level number", "  42  ", "i42 OK"},
    {"top-level float", "1.5", "d1.5/2 OK"},
    {"exponent", "[1e2,2.5E-1]", "[ d100/1 d0.25/2 ] OK"},
    {"leading-zero fraction", "[0.5,-0.25]", "[ d0.5/1 d-0.25/2 ] OK"},
    {"exponent sign without digit", "[1e+]", "[ E7@4:1:5 FAIL"},
    {"above 32 bits", "[4294967296]", "[ i4294967296 ] OK"},

    /* F: 64-bit integers */
    {"int64 exact", "[9007199254740993]", "[ i9007199254740993 ] OK"},
    {"int64 max", "[9223372036854775807]", "[ i9223372036854775807 ] OK"},
    {"int64 min", "[-9223372036854775808]", "[ i-9223372036854775808 ] OK"},
    {"int64 max+1", "[9223372036854775808]", "[ u9223372036854775808 ] OK"},
    {"uint64 max", "[18446744073709551615]", "[ u18446744073709551615 ] OK"},
    {"uint64 max+1", "[18446744073709551616]", "[ d1.8446744073709552e+19/17 ] OK"},
    {"int64 min-1", "[-9223372036854775809]", "[ d-9.2233720368547758e+18/17 ] OK"},
    {"uint64 overflow by one digit", "[99999999999999999999]", "[ d1e+20/17 ] OK"},
    {"negative uint64 max", "[-18446744073709551615]", "[ d-1.8446744073709552e+19/17 ] OK"},
    {"negative zero integer", "[-0]", "[ i0 ] OK"},

    /* A: multi-byte UTF-8 (chunking splits these) */
    {"utf8 2-byte", "[\"h\xc3\xa9llo\"]", "[ s\"h\\xc3\\xa9llo\" ] OK"},
    {"utf8 4-byte", "[\"\xf0\x9f\x98\x80\"]", "[ s\"\\xf0\\x9f\\x98\\x80\" ] OK"},
    {"utf8 after number", "[12345,\"\xe2\x82\xac\"]",
     "[ i12345 s\"\\xe2\\x82\\xac\" ] OK"},

    /* C, D: unpaired surrogates are recoverable; replaced with U+FFFD */
    {"lone high then quote", "[\"\\ud800\",1]",
     "[ E4@8:1:9 s\"\\xef\\xbf\\xbd\" i1 ] OK"},
    {"lone high then char", "[\"\\ud800x\"]",
     "[ E4@8:1:9 s\"\\xef\\xbf\\xbdx\" ] OK"},
    {"lone high then escape", "[\"\\ud800\\n\"]",
     "[ E4@9:1:10 s\"\\xef\\xbf\\xbd\\x0a\" ] OK"},
    {"high then high then low", "[\"\\ud800\\ud800\\udc00\"]",
     "[ E4@13:1:14 s\"\\xef\\xbf\\xbd\\xf0\\x90\\x80\\x80\" ] OK"},
    {"lone low", "[\"\\udc00x\"]", "[ E4@7:1:8 s\"\\xef\\xbf\\xbdx\" ] OK"},
    {"valid pair", "[\"\\ud83d\\ude00\"]", "[ s\"\\xf0\\x9f\\x98\\x80\" ] OK"},

    /* E: integers too large for __int128 must not overflow */
    {"40-digit int", "[1234567890123456789012345678901234567890]",
     "[ d1.2345678901234568e+39/17 ] OK"},
    {"40-digit neg int", "[-1234567890123456789012345678901234567890]",
     "[ d-1.2345678901234568e+39/17 ] OK"},

    {"high then non-surrogate escape", "[\"\\ud800\\u0041\"]",
     "[ E4@13:1:14 s\"\\xef\\xbf\\xbdA\" ] OK"},
    {"high in key", "{\"\\ud800\":1}", "{ E4@8:1:9 k\"\\xef\\xbf\\xbd\" i1 } OK"},

    /* invalid UTF-8 is recoverable; replaced with U+FFFD */
    {"invalid utf8 byte", "[\"a\xff" "b\"]", "[ E2@3:1:4 s\"a\\xef\\xbf\\xbdb\" ] OK"},

    /* malformed UTF-8: each maximal invalid subpart becomes one U+FFFD */
    {"overlong NUL", "[\"\xc0\x80\"]",
     "[ E2@2:1:3 E2@3:1:4 s\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ] OK"},
    {"encoded surrogate", "[\"\xed\xa0\x80\"]",
     "[ E2@2:1:3 E2@3:1:4 E2@4:1:5 s\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ] OK"},
    {"above U+10FFFF", "[\"\xf4\x90\x80\x80\"]",
     "[ E2@2:1:3 E2@3:1:4 E2@4:1:5 E2@5:1:6 s\"\\xef\\xbf\\xbd\\xef\\xbf\\xbd"
     "\\xef\\xbf\\xbd\\xef\\xbf\\xbd\" ] OK"},
    {"truncated sequence mid-string", "[\"\xe2\x82\"]",
     "[ E2@2:1:3 s\"\\xef\\xbf\\xbd\" ] OK"},
    {"max code point", "[\"\xf4\x8f\xbf\xbf\"]", "[ s\"\\xf4\\x8f\\xbf\\xbf\" ] OK"},

    /* strings may contain NUL; the length is what counts */
    {"embedded NUL", "[\"a\\u0000b\"]", "[ s\"a\\x00b\" ] OK"},
    {"empty string and key", "{\"\":\"\"}", "{ k\"\" s\"\" } OK"},

    /* A: UTF-8 cut off by the end of input is still reported */
    {"truncated utf8 at eof", "\"ab\xc3", "E2@3:1:4 E7@4:1:5 FAIL"},

    /* E: integers too large for __int128 must not overflow */
    {"21-digit int", "[123456789012345678901]", "[ d1.2345678901234568e+20/17 ] OK"},
    {"20-digit int", "[12345678901234567890]", "[ u12345678901234567890 ] OK"},

    /* negative integer ending the input */
    {"top-level negative", "-42", "i-42 OK"},
    {"top-level negative big", "-99999999999", "i-99999999999 OK"},

    /* a UTF-8 byte order mark is skipped only at the very start */
    {"leading BOM", "\xef\xbb\xbf{}", "{ } OK"},
    {"leading BOM, scalar", "\xef\xbb\xbf" "42", "i42 OK"},
    {"BOM only", "\xef\xbb\xbf", "E7@3:1:1 FAIL"},
    {"BOM: offsets count it, columns don't", "\xef\xbb\xbf[x]", "[ E7@4:1:2 FAIL"},
    {"second BOM", "\xef\xbb\xbf\xef\xbb\xbf{}", "E7@3:1:1 FAIL"},
    {"BOM after whitespace", " \xef\xbb\xbf{}", "E7@1:1:2 FAIL"},
    {"BOM inside a string", "[\"\xef\xbb\xbf\"]", "[ s\"\\xef\\xbb\\xbf\" ] OK"},
    {"BOM between values", "[1,\xef\xbb\xbf" "2]", "[ i1 E7@3:1:4 FAIL"},

    /* column numbers restart at 1 after a newline */
    {"column after newline", "[\n x]", "[ E7@3:2:2 FAIL"},

    /* G and general syntax errors */
    {"bad literal", "[tru]", "[ E7@4:1:5 FAIL"},
    /* the end of input is reported where the document is incomplete */
    {"unterminated", "[1,", "[ i1 E7@3:1:4 FAIL"}, /* the comma completes the 1 */
    {"unterminated after value", "[1", "[ E7@2:1:3 FAIL"},
    {"unterminated string", "[\"abc", "[ E7@5:1:6 FAIL"},
    {"empty input", "", "E7@0:1:1 FAIL"},
    {"whitespace only", " \n", "E7@2:2:1 FAIL"},
    {"value after the document", "[] 1", "[ ] E7@3:1:4 FAIL"},
    {"top-level scalar before junk", "1 x", "i1 E7@2:1:3 FAIL"},
    {"mismatched close", "{\"a\":1]", "{ k\"a\" E7@6:1:7 FAIL"},
};

/* ---------------------------------------------------------- extension flags */

struct fcase {
    const char *name;
    unsigned flags;
    const char *input;
    const char *expect; /* whole-buffer event log, with D/X for end_document */
};

#define MULTI JSTRM_MULTI_VALUE
#define JSONL JSTRM_JSONL
#define RECOVER JSTRM_RECOVER_LINES
#define COMMENTS JSTRM_ALLOW_COMMENTS
#define TRAILING JSTRM_ALLOW_TRAILING_COMMAS
#define NANINF JSTRM_ALLOW_NAN_INF
#define STRICTU JSTRM_STRICT_UNICODE

static const struct fcase flag_cases[] = {
    /* strict RFC 8259: exactly one document, no extensions */
    {"strict: one document", 0, "[1]", "[ i1 ] D OK"},
    {"strict: second value", 0, "1 2", "i1 D E7@2:1:3 FAIL"},
    {"strict: comment", 0, "[1]//x", "[ i1 ] D E7@3:1:4 FAIL"},
    {"strict: trailing comma", 0, "[1,]", "[ i1 E7@3:1:4 FAIL"},
    {"strict: NaN", 0, "[NaN]", "[ E7@1:1:2 FAIL"},
    {"strict: -Infinity", 0, "-Infinity", "E7@1:1:2 FAIL"},
    {"strict: single quotes", 0, "['a']", "[ E7@1:1:2 FAIL"},
    {"strict: unquoted key", 0, "{a:1}", "{ E7@1:1:2 FAIL"},
    {"strict: hex", 0, "[0x1]", "[ E7@2:1:3 FAIL"},
    {"strict: leading +", 0, "[+1]", "[ E7@1:1:2 FAIL"},
    {"strict: trailing point", 0, "[1.]", "[ E7@3:1:4 FAIL"},
    {"strict: \\'", 0, "[\"\\'\"]", "[ E7@3:1:4 FAIL"},
    {"strict: vertical tab", 0, "[\v1]", "[ E7@1:1:2 FAIL"},

    /* several top-level values */
    {"multi: empty", MULTI, "", "OK"},
    {"multi: whitespace only", MULTI, " \n ", "OK"},
    {"multi: concatenated", MULTI, "[1][2]{}\"s\"", "[ i1 ] D [ i2 ] D { } D s\"s\" D OK"},
    {"multi: numbers", MULTI, "1 2\n3", "i1 D i2 D i3 D OK"},
    {"multi: literals", MULTI, "true false null", "t D f D n D OK"},
    {"multi: incomplete last", MULTI, "[1] [2", "[ i1 ] D [ E7@6:1:7 FAIL"},
    {"multi: junk", MULTI, "1 ]", "i1 D E7@2:1:3 FAIL"},

    /* JSON Lines */
    {"jsonl: records", JSONL, "{\"a\":1}\n[2]\n3\n", "{ k\"a\" i1 } D [ i2 ] D i3 D OK"},
    {"jsonl: blank lines, CRLF", JSONL, "1\r\n\r\n2", "i1 D i2 D OK"},
    {"jsonl: two values on a line", JSONL, "1 2\n", "i1 D E7@2:1:3 FAIL"},
    {"jsonl: value spans lines", JSONL, "[1,\n2]", "[ i1 E7@3:1:4 FAIL"},

    /* JSON Lines with recovery */
    {"recover: bad line", RECOVER, "[1]\n[2,x]\n[3]\n", "[ i1 ] D [ i2 E7@7:2:4 X [ i3 ] D OK"},
    {"recover: error at end of line", RECOVER, "[1\n[2]", "[ E7@2:1:3 X [ i2 ] D OK"},
    {"recover: two values on a line", RECOVER, "1 2 3\n4", "i1 D E7@2:1:3 X i4 D OK"},
    {"recover: unterminated last line", RECOVER, "[1]\n[2", "[ i1 ] D [ E7@6:2:3 X OK"},
    {"recover: line numbers continue", RECOVER, "x\ny\n[z]", "E7@0:1:1 X E7@2:2:1 X [ E7@5:3:2 X OK"},
    {"recover: invalid UTF-8 is a warning", RECOVER, "[\"\xff\"]",
     "[ E2@2:1:3 s\"\\xef\\xbf\\xbd\" ] D OK"},
    {"recover: strict unicode", RECOVER | STRICTU, "[\"\xff\"]\n1", "[ E2@2:1:3 X i1 D OK"},
    {"recover: bad UTF-8 in a skipped line", RECOVER | STRICTU, "x\xff\n1", "E7@0:1:1 X i1 D OK"},

    /* strict Unicode */
    {"strict unicode: bad UTF-8", STRICTU, "[\"\xff\"]", "[ E2@2:1:3 FAIL"},
    {"strict unicode: lone surrogate", STRICTU, "[\"\\ud800\"]", "[ E4@8:1:9 FAIL"},
    {"strict unicode: valid", STRICTU, "[\"\\ud83d\\ude00\xc3\xa9\"]",
     "[ s\"\\xf0\\x9f\\x98\\x80\\xc3\\xa9\" ] D OK"},

    /* comments */
    {"comments: line", COMMENTS, "// head\n[1, // one\n2]// tail", "[ i1 i2 ] D OK"},
    {"comments: block", COMMENTS, "/* a */[/**/1/* b\n*/,2 /***/]", "[ i1 i2 ] D OK"},
    {"comments: in object", COMMENTS, "{/*k*/\"a\"/*c*/:/*v*/1/*e*/}", "{ k\"a\" i1 } D OK"},
    {"comments: line numbers", COMMENTS, "/*\n\n*/ x", "E7@7:3:4 FAIL"},

    /* CRLF line endings (Windows): only LF ends a line; CR is whitespace, one column */
    {"crlf: whitespace", 0, "{\r\n  \"a\": [1,\r\n    2]\r\n}\r\n", "{ k\"a\" [ i1 i2 ] } D OK"},
    {"crlf: error position", 0, "[1,\r\n2,\r\n]", "[ i1 i2 E7@9:3:1 FAIL"},
    {"crlf: CR is a column", 0, "[1,\r]", "[ i1 E7@4:1:5 FAIL"},
    {"crlf: multi", MULTI, "1\r\n2\r\n", "i1 D i2 D OK"},
    {"crlf: comments", COMMENTS, "// head\r\n[1, // one\r\n2 /* a\r\nb */]\r\n", "[ i1 i2 ] D OK"},
    {"crlf: comment line numbers", COMMENTS, "/*\r\n\r\n*/ x", "E7@9:3:4 FAIL"},
    {"crlf: jsonl value spans lines", JSONL, "[1,\r\n2]", "[ i1 E7@4:1:5 FAIL"},
    {"crlf: recover bad line", RECOVER, "[1]\r\n[2,x]\r\n[3]\r\n",
     "[ i1 ] D [ i2 E7@8:2:4 X [ i3 ] D OK"},
    {"crlf: recover error at end of line", RECOVER, "[1\r\n[2]", "[ E7@3:1:4 X [ i2 ] D OK"},
    {"comments: unterminated block", COMMENTS, "[1]/* x", "[ i1 ] D E7@7:1:8 FAIL"},
    {"comments: line comment at end", COMMENTS, "1 //", "i1 D OK"},
    {"comments: after a number", COMMENTS, "1//c", "i1 D OK"},
    {"comments: lone slash", COMMENTS, "[1 /x]", "[ E7@4:1:5 FAIL"},
    {"comments: slash at end", COMMENTS, "1/", "i1 D E7@2:1:3 FAIL"},
    {"comments: not in strings", COMMENTS, "\"a//b\"", "s\"a//b\" D OK"},
    {"comments: jsonl", JSONL | COMMENTS, "1 // c\n2 /* x */\n", "i1 D i2 D OK"},
    {"comments: jsonl block between values", JSONL | COMMENTS, "1/*\n*/2", "i1 D i2 D OK"},
    {"comments: jsonl block inside value", JSONL | COMMENTS, "[1,/*\n*/2]", "[ i1 E7@5:1:6 FAIL"},

    /* trailing commas */
    {"trailing: array", TRAILING, "[1,2,]", "[ i1 i2 ] D OK"},
    {"trailing: object", TRAILING, "{\"a\":1,}", "{ k\"a\" i1 } D OK"},
    {"trailing: nested", TRAILING, "[[1,],{\"a\":[],},]", "[ [ i1 ] { k\"a\" [ ] } ] D OK"},
    {"trailing: empty array", TRAILING, "[,]", "[ E7@1:1:2 FAIL"},
    {"trailing: two commas", TRAILING, "[1,,]", "[ i1 E7@3:1:4 FAIL"},
    {"trailing: empty object", TRAILING, "{,}", "{ E7@1:1:2 FAIL"},
    {"trailing: top level", TRAILING, "1,", "i1 D E7@1:1:2 FAIL"},

    /* NaN and Infinity */
    {"nan-inf", NANINF, "[NaN,Infinity,-Infinity]", "[ dnan/0 dinf/0 d-inf/0 ] D OK"},
    {"nan-inf: top level", NANINF, "Infinity", "dinf/0 D OK"},
    {"nan-inf: -NaN", NANINF, "-NaN", "d-nan/0 D OK"},
    {"nan-inf: misspelled", NANINF, "[Inf]", "[ E7@4:1:5 FAIL"},
    {"nan-inf: case matters", NANINF, "[nan]", "[ E7@2:1:3 FAIL"},
    {"nan-inf: + needs JSON5", NANINF, "[+Infinity]", "[ E7@1:1:2 FAIL"},

    /* JSON5 */
    {"json5: single quotes", JSTRM_JSON5, "['a\"b','it\\'s']", "[ s\"a\\x22b\" s\"it's\" ] D OK"},
    {"json5: unquoted keys", JSTRM_JSON5, "{a:1, $_b2 :2, \xc3\xa9t\xc3\xa9:3}",
     "{ k\"a\" i1 k\"$_b2\" i2 k\"\\xc3\\xa9t\\xc3\\xa9\" i3 } D OK"},
    {"json5: key ended by NBSP", JSTRM_JSON5, "{a\xc2\xa0:1}", "{ k\"a\" i1 } D OK"},
    {"json5: key starts with digit", JSTRM_JSON5, "{1:2}", "{ E7@1:1:2 FAIL"},
    {"json5: unquoted value", JSTRM_JSON5, "{a:b}", "{ k\"a\" E7@3:1:4 FAIL"},
    {"json5: hex", JSTRM_JSON5, "[0x1F,-0XfF,0x0,0x00ff,0xFFFFFFFFFFFFFFFF,0x10000000000000000]",
     "[ i31 i-255 i0 i255 u18446744073709551615 d1.8446744073709552e+19/17 ] D OK"},
    {"json5: hex at end", JSTRM_JSON5, "0x10", "i16 D OK"},
    /* hex over 64 bits is rounded from the text: exact ties go to even, and a
     * nonzero digit past the first 16 (the sticky bit) rounds up */
    {"json5: hex tie", JSTRM_JSON5, "[0x10000000000000800,0x10000000000000801,0x10000000000001800]",
     "[ d1.8446744073709552e+19/17 d1.8446744073709556e+19/17 d1.844674407370956e+19/17 ] D OK"},
    {"json5: hex far sticky", JSTRM_JSON5,
     "[0x10000000000000800000000000,-0x10000000000000800000000001]",
     "[ d1.2676506002282294e+30/17 d-1.2676506002282297e+30/17 ] D OK"},
    {"json5: hex double precision is full", JSTRM_JSON5, "[-0xA118446744073709,0x1000000000000000000]",
     "[ d-1.1608103249861097e+19/17 d4.7223664828696452e+21/17 ] D OK"},
    {"json5: hex int64 bounds", JSTRM_JSON5, "[-0x8000000000000000,-0x8000000000000001,0x8000000000000000]",
     "[ i-9223372036854775808 d-9.2233720368547758e+18/17 u9223372036854775808 ] D OK"},
    {"json5: 0x alone", JSTRM_JSON5, "[0x]", "[ E7@3:1:4 FAIL"},
    {"json5: hex too long", JSTRM_JSON5, "0x1000000000000000000000000000000",
     "E8@32:1:33 FAIL"},
    {"json5: numbers", JSTRM_JSON5, "[+1,.5,5.,-.5e1,+.25,1.e2]",
     "[ i1 d0.5/1 d5/1 d-5/1 d0.25/2 d100/1 ] D OK"},
    {"json5: trailing point at end", JSTRM_JSON5, "5.", "d5/1 D OK"},
    {"json5: lone point", JSTRM_JSON5, "[.]", "[ E7@2:1:3 FAIL"},
    {"json5: signed NaN and Infinity", JSTRM_JSON5, "[+Infinity,-NaN]", "[ dinf/0 d-nan/0 ] D OK"},
    {"json5: escapes", JSTRM_JSON5, "'\\v\\0\\x41\\a\\\"'", "s\"\\x0b\\x00Aa\\x22\" D OK"},
    {"json5: \\0 then digit", JSTRM_JSON5, "'\\01'", "E7@3:1:4 FAIL"},
    {"json5: \\1", JSTRM_JSON5, "'\\1'", "E7@2:1:3 FAIL"},
    {"json5: bad \\x", JSTRM_JSON5, "'\\x4g'", "E7@4:1:5 FAIL"},
    {"json5: line continuations", JSTRM_JSON5, "'a\\\nb\\\r\nc\\\rd\\\xe2\x80\xa8" "e'",
     "s\"abcde\" D OK"},
    {"json5: continuation counts lines", JSTRM_JSON5, "'a\\\nb' x", "s\"ab\" D E7@7:2:4 FAIL"},
    {"json5: raw tab in string", JSTRM_JSON5, "'a\tb'", "s\"a\\x09b\" D OK"},
    {"json5: raw newline in string", JSTRM_JSON5, "'a\nb'", "E7@2:1:3 FAIL"},
    {"json5: whitespace", JSTRM_JSON5, "\v\f\xc2\xa0[1,\xe2\x80\xa8" "2]\xe3\x80\x80\xef\xbb\xbf",
     "[ i1 i2 ] D OK"},
    {"json5: spec example", JSTRM_JSON5,
     "{\n"
     "  // comments\n"
     "  unquoted: 'and you can quote me on that',\n"
     "  singleQuotes: 'I can use \"double quotes\" here',\n"
     "  lineBreaks: \"Look, Mom! \\\nNo \\\\n's!\",\n"
     "  hexadecimal: 0xdecaf,\n"
     "  leadingDecimalPoint: .8675309, andTrailing: 8675309.,\n"
     "  positiveSign: +1,\n"
     "  trailingComma: 'in objects', andIn: ['arrays',],\n"
     "  \"backwardsCompatible\": \"with JSON\",\n"
     "}\n",
     "{ k\"unquoted\" s\"and you can quote me on that\" k\"singleQuotes\" "
     "s\"I can use \\x22double quotes\\x22 here\" k\"lineBreaks\" s\"Look, Mom! No \\x5cn's!\" "
     "k\"hexadecimal\" i912559 k\"leadingDecimalPoint\" d0.86753089999999999/7 "
     "k\"andTrailing\" d8675309/7 k\"positiveSign\" i1 k\"trailingComma\" s\"in objects\" "
     "k\"andIn\" [ s\"arrays\" ] k\"backwardsCompatible\" s\"with JSON\" } D OK"},
};

/* --------------------------------------------------------- cancellation */

struct ccase {
    const char *name;
    unsigned flags;
    long cancel_at; /* event number whose callback returns false */
    const char *input;
    const char *expect;
};

/* the cancellation is reported at the character being processed, whatever the chunking */
static const struct ccase cancel_cases[] = {
    {"cancel at start_array", 0, 1, "[1]", "[ E9@0:1:1 FAIL"},
    {"cancel at a scalar", 0, 2, "[1,2]", "[ i1 E9@2:1:3 FAIL"},
    {"cancel at end_array", 0, 3, "[1]", "[ i1 ] E9@2:1:3 FAIL"},
    {"cancel at a key", 0, 2, "{\"a\":1}", "{ k\"a\" E9@4:1:5 FAIL"},
    {"cancel at end_document", MULTI, 4, "[1] [2]", "[ i1 ] D E9@2:1:3 FAIL"},
    {"cancel at a top-level scalar's end_document", MULTI, 2, "1 2", "i1 D E9@1:1:2 FAIL"},
    {"cancel at end_document at end of input", MULTI, 4, "1 2", "i1 D i2 D E9@3:1:4 FAIL"},
    {"cancel at an abandoned document", RECOVER, 3, "[x\n1", "[ E7@1:1:2 X E9@1:1:2 FAIL"},
    {"error callback makes a warning fatal", 0, 2, "[\"\xff\"]", "[ E2@2:1:3 FAIL"},
};

/* ---------------------------------------------------------------- files */
/* ---------------------------------------------------------------- files */

static char *read_file(const char *path, size_t *sz)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return NULL;
    char *buf = NULL;
    size_t cap = 0, n = 0, got;
    do {
        if (n == cap) {
            cap = cap * 2 + 4096;
            buf = realloc(buf, cap);
            if (buf == NULL) abort();
        }
        got = fread(buf + n, 1, cap - n, f);
        n += got;
    } while (got != 0);
    fclose(f);
    *sz = n;
    return buf;
}

/* ------------------------------------------- jstrm_utf8_to_json_string */

static void check_json_string(const char *input, size_t sz, const char *expect)
{
    size_t out_sz = 0;
    char *out = jstrm_utf8_to_json_string(input, sz, &out_sz);
    ++nbr_checks;
    if (out == NULL) {
        fail("jstrm_utf8_to_json_string", "returned false for \"%s\"", expect);
    } else if (out_sz != strlen(expect) || strcmp(out, expect) != 0) {
        fail("jstrm_utf8_to_json_string", "expected \"%s\" got \"%s\"", expect, out);
    }
    jstrm_free(out);
}

static void json_string_tests(void)
{
    check_json_string("", 0, "");
    check_json_string("plain", 5, "plain");
    check_json_string("q\"b\\s/", 6, "q\\\"b\\\\s/");
    check_json_string("\b\f\n\r\t", 5, "\\b\\f\\n\\r\\t");
    check_json_string("\x01\x7f", 2, "\\u0001\\u007f");
    check_json_string("a\0b", 3, "a\\u0000b");
    check_json_string("\xc3\xa9", 2, "\\u00e9");
    check_json_string("\xf0\x9f\x98\x80", 4, "\\ud83d\\ude00");
    check_json_string("\xff", 1, "\\ufffd");
    /* NULL input with length 0, and no length wanted */
    char *out = jstrm_utf8_to_json_string(NULL, 0, NULL);
    ++nbr_checks;
    if (out == NULL || out[0] != 0) fail("jstrm_utf8_to_json_string", "NULL input");
    jstrm_free(out);
}

/* ------------------------------------------------- flags and opaque storage */

static void check_flags(unsigned given, unsigned expect)
{
    static const struct jstrm_sax none = {0};
    struct jstrm p;
    jstrm_init(&p, &none, NULL, given);
    ++nbr_checks;
    if (jstrm_flags(&p) != expect) {
        fail("jstrm_flags", "given %#x: got %#x, expected %#x", given, jstrm_flags(&p), expect);
    }
    jstrm_finish(&p);
}

static void flags_tests(void)
{
    check_flags(0, 0);
    check_flags(JSTRM_JSON5, JSTRM_JSON5);
    check_flags(JSTRM_JSONL, JSTRM_JSONL | JSTRM_MULTI_VALUE);
    check_flags(JSTRM_RECOVER_LINES, JSTRM_RECOVER_LINES | JSTRM_JSONL | JSTRM_MULTI_VALUE);
    /* bits above JSTRM_FLAGS_MASK belong to jdom and are dropped */
    check_flags(0xffff0000u | JSTRM_STRICT_UNICODE, JSTRM_STRICT_UNICODE);
    /* reserved jstrm bits (8-15): a fatal jstrm_err_flags from the first
     * update or finish, even with JSTRM_RECOVER_LINES */
    static const unsigned reserved[] = {1u << 8, 1u << 15, JSTRM_RECOVER_LINES | (1u << 9)};
    for (size_t i = 0; i < sizeof(reserved) / sizeof(reserved[0]); ++i) {
        for (int with_update = 0; with_update <= 1; ++with_update) {
            static const struct jstrm_sax none = {0};
            struct jstrm p;
            jstrm_init(&p, &none, NULL, reserved[i]);
            bool updated = with_update ? jstrm_update(&p, "1", 1) : false;
            bool finished = jstrm_finish(&p);
            ++nbr_checks;
            if (updated || finished || jstrm_errors(&p) != 1 || jstrm_documents(&p) != 0) {
                fail("reserved flags", "%#x (update %d): parsed anyway", reserved[i], with_update);
            }
        }
    }
    ++nbr_checks;
    if (strcmp(jstrm_strerror(jstrm_err_flags), "unknown flags") != 0) fail("strerror", "flags");
    /* the fixed storage is part of the ABI: its size changes only with the major version */
    ++nbr_checks;
    if (sizeof(struct jstrm) != JSTRM_STORAGE_SIZE) fail("storage", "sizeof(struct jstrm) changed");
}

/* ------------------------------------------------------ string length limit */

static void max_string_tests(void)
{
    static const struct tcase limited[] = {
        {"at the limit", "[\"abcd\"]", "[ s\"abcd\" ] OK"},
        {"over the limit", "[\"abcd\",\"abcde\"]", "[ s\"abcd\" E12@13:1:14 FAIL"},
        {"multi-byte at the limit", "[\"\xc3\xa9\xc3\xa9\"]", "[ s\"\\xc3\\xa9\\xc3\\xa9\" ] OK"},
        {"multi-byte over the limit", "[\"a\xc3\xa9\xc3\xa9\"]", "[ E12@5:1:5 FAIL"},
        {"escape over the limit", "[\"abcd\\n\"]", "[ E12@7:1:8 FAIL"},
        {"key over the limit", "{\"abcde\":1}", "{ E12@6:1:7 FAIL"},
    };
    max_string = 4;
    for (size_t i = 0; i < sizeof(limited) / sizeof(limited[0]); ++i) {
        const struct tcase *tc = &limited[i];
        struct result r = check_chunking(tc->name, tc->input, strlen(tc->input));
        ++nbr_checks;
        if (strlen(tc->expect) != r.log.sz || memcmp(tc->expect, r.log.buf, r.log.sz) != 0) {
            fail(tc->name, "\n  expected: %s\n  got:      %.*s", tc->expect,
                 (int)r.log.sz, r.log.buf);
        }
        result_fini(&r);
    }
    max_string = 0;
}

/* ------------------------------------------------------------ nesting depth */

static void check_case(const char *name, const char *input, const char *expect);

/* n levels: arrays "[[...1...]]", or objects {"k":{"k":...1...}} */
static char *nested(size_t n, bool objects, size_t *sz)
{
    size_t open = objects ? 5 : 1;
    char *s = malloc(n * (open + 1) + 2);
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        memcpy(s + k, objects ? "{\"k\":" : "[", open);
        k += open;
    }
    s[k++] = '1';
    for (size_t i = 0; i < n; ++i) s[k++] = objects ? '}' : ']';
    s[k] = 0;
    *sz = k;
    return s;
}

/* expect: NULL for success, else the error tag, e.g. "E6@1024:" */
static void check_depth(const char *name, size_t n, bool objects, const char *expect)
{
    size_t sz;
    char *doc = nested(n, objects, &sz);
    struct result r = check_chunking(name, doc, sz);
    ++nbr_checks;
    if (expect == NULL ? !r.ok : (r.ok || strstr(r.log.buf, expect) == NULL)) {
        fail(name, "depth %zu (%s): expected %s, got %.60s ... %s", n,
             objects ? "objects" : "arrays", expect ? expect : "success",
             r.log.buf, r.log.sz > 20 ? r.log.buf + r.log.sz - 20 : "");
    }
    result_fini(&r);
    free(doc);
}

static void depth_tests(void)
{
    char e[32];
    /* default limit: JSTRM_DEFAULT_MAX_DEPTH */
    check_depth("default limit, arrays", JSTRM_DEFAULT_MAX_DEPTH, false, NULL);
    snprintf(e, sizeof(e), "E6@%u:", JSTRM_DEFAULT_MAX_DEPTH);
    check_depth("default limit + 1, arrays", JSTRM_DEFAULT_MAX_DEPTH + 1, false, e);
    check_depth("default limit, objects", JSTRM_DEFAULT_MAX_DEPTH, true, NULL);
    snprintf(e, sizeof(e), "E6@%u:", JSTRM_DEFAULT_MAX_DEPTH * 5);
    check_depth("default limit + 1, objects", JSTRM_DEFAULT_MAX_DEPTH + 1, true, e);

    /* a small limit, including a comment at the deepest level */
    static const struct tcase limit3[] = {
        {"depth 3", "[[[1]]]", "[ [ [ i1 ] ] ] OK"},
        {"depth 4", "[[[[1]]]]", "[ [ [ E6@3:1:4 FAIL"},
        {"depth 3 objects", "{\"a\":{\"b\":{}}}", "{ k\"a\" { k\"b\" { } } } OK"},
        {"depth 4 mixed", "{\"a\":[{\"b\":[]}]}", "{ k\"a\" [ { k\"b\" E6@11:1:12 FAIL"},
        {"siblings don't add", "[[[1]],[[2]],[[3]]]", "[ [ [ i1 ] ] [ [ i2 ] ] [ [ i3 ] ] ] OK"},
    };
    max_depth = 3;
    for (size_t i = 0; i < sizeof(limit3) / sizeof(limit3[0]); ++i) {
        check_case(limit3[i].name, limit3[i].input, limit3[i].expect);
    }
    log_documents = true;
    parse_flags = JSTRM_JSONC;
    check_case("comment at the limit", "[[[/*c*/1//x\n]]]", "[ [ [ i1 ] ] ] D OK");
    parse_flags = JSTRM_MULTI_VALUE;
    check_case("depth resets between documents", "[[[1]]] [[[2]]]",
               "[ [ [ i1 ] ] ] D [ [ [ i2 ] ] ] D OK");
    parse_flags = JSTRM_RECOVER_LINES;
    check_case("depth resets after an abandoned line", "[[[[1]]]]\n[[[2]]]\n",
               "[ [ [ E6@3:1:4 X [ [ [ i2 ] ] ] D OK");
    parse_flags = 0;
    log_documents = false;
    max_depth = 1;
    check_case("depth 0 and 1", "[1]", "[ i1 ] OK");
    check_case("depth 2 with limit 1", "[[]]", "[ E6@1:1:2 FAIL");

    /* no limit: deep input grows the stack on the heap */
    max_depth = UINT_MAX;
    check_depth("unlimited, 100000 arrays", 100000, false, NULL);
    check_depth("unlimited, 20000 objects", 20000, true, NULL);
    max_depth = 0;
}

/* ----------------------------------------------------------- double values */

static bool dbl_seen;
static double dbl_value;

static bool capture_double(void *cargo, double v, int prec)
{
    (void)cargo, (void)prec;
    dbl_seen = true;
    dbl_value = v;
    return true;
}

static const struct jstrm_sax capture_sax = {.number_double_cb = capture_double};

/* tiny deterministic generator, so failures reproduce */
static uint64_t rng_state = 0x9e3779b97f4a7c15u;
static uint64_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return rng_state;
}

/*
 * Every double jstrm delivers must be bit-identical to strtod's result in the
 * C locale (the fast path must never differ). Numbers of many shapes: up to
 * 19 significant digits, leading and trailing zeros, exponents near the fast
 * path's limits, and halfway cases.
 */
static void double_value_tests(void)
{
    char num[64], doc[80];
    int failures = 0;
    for (int k = 0; k < 300000 && failures < 5; ++k) {
        size_t n = 0;
        if (rng() % 3 == 0) num[n++] = '-';
        int ndig = 1 + (int)(rng() % 19);
        int point = (int)(rng() % (unsigned)(ndig + 1)); /* digits before the point */
        if (point == 0) num[n++] = '0';
        for (int d = 0; d < ndig; ++d) {
            if (d == point) num[n++] = '.';
            unsigned r = (unsigned)(rng() % 10);
            num[n++] = (char)('0' + ((d == 0 && point > 0 && r == 0) ? 1 + rng() % 9 : r));
        }
        if (point == ndig && rng() % 2) {
            num[n++] = '.';
            num[n++] = (char)('0' + rng() % 10);
        }
        bool has_frac = memchr(num, '.', n) != NULL;
        if (!has_frac || rng() % 2) {
            int e = (int)(rng() % 70) - 35;
            n += (size_t)snprintf(num + n, sizeof(num) - n, "%s%d", rng() % 2 ? "e" : "E", e);
        }
        num[n] = 0;
        int dl = snprintf(doc, sizeof(doc), "[%s]", num);
        struct jstrm p;
        dbl_seen = false;
        jstrm_init(&p, &capture_sax, NULL, 0);
        jstrm_update(&p, doc, (size_t)dl);
        bool ok = jstrm_finish(&p);
        if (!ok) continue; /* e.g. too many digits for an integer: delivered as int */
        if (!dbl_seen) continue;
        double expect = strtod(num, NULL); /* tests run in the C locale */
        ++nbr_checks;
        if (memcmp(&expect, &dbl_value, sizeof(double)) != 0) {
            ++failures;
            fail("double value", "%s: got %.17g, strtod gives %.17g", num, dbl_value, expect);
        }
    }
}

/* ------------------------------------------------------ allocation failure */

/*
 * Make each allocation jstrm performs fail in turn. Every run must fail cleanly
 * with jstrm_err_nomem, with no crash or leak (ASan checks the latter).
 */
static void alloc_failure_tests(void)
{
    /* long enough strings and chunks to grow strbuf and the input buffer */
    char doc[12000];
    size_t n = 0;
    n += (size_t)snprintf(doc + n, sizeof(doc) - n, "{\"key\":[1.5,\"");
    while (n < 9000) doc[n++] = 'x';
    n += (size_t)snprintf(doc + n, sizeof(doc) - n, "\",\"\\u00e9\"],\"k2\":-2.5e3}");
    /* and nesting deep enough to move the stack to the heap and grow it there */
    n += (size_t)snprintf(doc + n, sizeof(doc) - n, " ");
    doc[n - 1] = 0;
    n -= 1;
    doc[n - 1] = ','; /* replace the final } with ,"deep":[[[...]]]} */
    n += (size_t)snprintf(doc + n, sizeof(doc) - n, "\"deep\":");
    for (int i = 0; i < 300; ++i) doc[n++] = '[';
    for (int i = 0; i < 300; ++i) doc[n++] = ']';
    doc[n++] = '}';
    doc[n] = 0;
    static const size_t chunks[] = {0, 7, 5000};

    for (size_t c = 0; c < sizeof(chunks) / sizeof(chunks[0]); ++c) {
        alloc_count = 0;
        alloc_fail_at = 0;
        struct result r = parse(doc, n, chunks[c]);
        long total = alloc_count;
        ++nbr_checks;
        if (!r.ok || total == 0) {
            fail("alloc baseline", "chunk %zu: ok=%d allocations=%ld", chunks[c], r.ok, total);
        }
        result_fini(&r);
        for (long k = 1; k <= total; ++k) {
            alloc_count = 0;
            alloc_fail_at = k;
            r = parse(doc, n, chunks[c]);
            ++nbr_checks;
            if (r.ok || strstr(r.log.buf, "E3@") == NULL) {
                fail("alloc failure", "chunk %zu, allocation %ld of %ld: %s", chunks[c], k,
                     total, r.ok ? "parse succeeded" : "no jstrm_err_nomem reported");
            }
            result_fini(&r);
        }
    }

    /* jstrm_utf8_to_json_string */
    for (long k = 1; k <= 3; ++k) {
        size_t out_sz = 99;
        alloc_count = 0;
        alloc_fail_at = k;
        char *out = jstrm_utf8_to_json_string("abc\"def\xc3\xa9", 9, &out_sz);
        bool ok = out != NULL;
        ++nbr_checks;
        if (alloc_count >= k && (ok || out != NULL || out_sz != 0)) {
            fail("jstrm_utf8_to_json_string", "allocation %ld failed but ok=%d", k, ok);
        }
        if (ok) jstrm_free(out);
    }
    alloc_fail_at = 0;
}

/* ------------------------------------------------------------- locale */

/*
 * Numbers must parse the same in a locale whose decimal separator is a comma.
 * Skipped if no such locale is installed (one can be built into a private
 * directory with localedef and selected with LOCPATH; `make test-locale` does).
 * Windows accepts the POSIX-style names from Windows 10 1803 on; the last two
 * are its own names, for older systems.
 */
static void locale_tests(void)
{
    static const char *names[] = {"de_DE.UTF-8", "de_DE.utf8", "de_DE", "fr_FR.UTF-8",
                                  "fr_FR.utf8", "nl_NL.UTF-8", "ru_RU.UTF-8",
                                  "de-DE", "German_Germany.1252"};
    const char *found = NULL;
    for (size_t i = 0; found == NULL && i < sizeof(names) / sizeof(names[0]); ++i) {
        if (setlocale(LC_NUMERIC, names[i]) != NULL &&
            strcmp(localeconv()->decimal_point, ",") == 0) {
            found = names[i];
        }
    }
    if (found == NULL) {
        setlocale(LC_NUMERIC, "C");
        printf("locale test skipped: no decimal-comma locale installed\n");
        return;
    }
    printf("locale test in %s\n", found);
    /* prove the locale is hostile: plain strtod stops at the '.' */
    char *endp;
    double v = strtod("1.5", &endp);
    ++nbr_checks;
    if (v != 1.0 || *endp != '.') {
        fail("locale", "strtod is unexpectedly unaffected by %s", found);
    }
    static const struct tcase tc = {"decimal-comma locale", "[1.5,-2.5e1,0.125]",
                                    "[ d1.5/2 d-25/2 d0.125/3 ] OK"};
    struct result r = check_chunking(tc.name, tc.input, strlen(tc.input));
    ++nbr_checks;
    if (strlen(tc.expect) != r.log.sz || memcmp(tc.expect, r.log.buf, r.log.sz) != 0) {
        fail(tc.name, "(%s)\n  expected: %s\n  got:      %.*s", found, tc.expect,
             (int)r.log.sz, r.log.buf);
    }
    result_fini(&r);
    setlocale(LC_NUMERIC, "C");
}

/* check one input against its expected event log */
static void check_case(const char *name, const char *input, const char *expect)
{
    struct result r = check_chunking(name, input, strlen(input));
    ++nbr_checks;
    if (strlen(expect) != r.log.sz || memcmp(expect, r.log.buf, r.log.sz) != 0) {
        fail(name, "\n  expected: %s\n  got:      %.*s", expect, (int)r.log.sz, r.log.buf);
    }
    result_fini(&r);
}

int main(int argc, char *argv[])
{
    ++nbr_checks;
    if (jstrm_version() != JSTRM_VERSION || strcmp(jstrm_version_string(), JSTRM_VERSION_STRING) != 0) {
        fail("version", "library %s (%u), header %s", jstrm_version_string(), jstrm_version(),
             JSTRM_VERSION_STRING);
    }
    json_string_tests();
    flags_tests();
    max_string_tests();
    depth_tests();
    double_value_tests();
    alloc_failure_tests();
    locale_tests();
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        check_case(cases[i].name, cases[i].input, cases[i].expect);
    }
    log_documents = true;
    for (size_t i = 0; i < sizeof(flag_cases) / sizeof(flag_cases[0]); ++i) {
        parse_flags = flag_cases[i].flags;
        check_case(flag_cases[i].name, flag_cases[i].input, flag_cases[i].expect);
    }
    for (size_t i = 0; i < sizeof(cancel_cases) / sizeof(cancel_cases[0]); ++i) {
        parse_flags = cancel_cases[i].flags;
        cancel_at = cancel_cases[i].cancel_at;
        check_case(cancel_cases[i].name, cancel_cases[i].input, cancel_cases[i].expect);
    }
    cancel_at = 0;
    parse_flags = 0;
    log_documents = false;
    for (int i = 1; i < argc; ++i) {
        size_t sz;
        char *buf = read_file(argv[i], &sz);
        if (buf == NULL) {
            fail(argv[i], "cannot read");
            continue;
        }
        struct result r = check_chunking(argv[i], buf, sz);
        const char *base = strrchr(argv[i], '/');
        base = base ? base + 1 : argv[i];
        ++nbr_checks;
        if (base[0] == 'y' && base[1] == '_' && (!r.ok || r.warnings)) {
            fail(argv[i], "expected clean parse; ok=%d warnings=%zu", r.ok, r.warnings);
        } else if (base[0] == 'n' && base[1] == '_' && r.ok) {
            fail(argv[i], "expected parse failure");
        }
        result_fini(&r);
        free(buf);
    }
    printf("%d checks, %d failures\n", nbr_checks, nbr_failures);
    return nbr_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
