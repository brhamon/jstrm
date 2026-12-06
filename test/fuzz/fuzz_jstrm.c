/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * fuzz_jstrm - libFuzzer harness for the jstrm parser.
 *
 * Input layout:
 *   byte 0: jstrm_init flags (the eight JSTRM_* flag bits, used as is)
 *   byte 1: bits 0-3: chunk size - 1 for the chunked parse
 *           bit 4:    small string limit (jstrm_set_max_string(8))
 *           bit 5:    a callback cancels parsing at event number byte 2
 *           bit 6:    allocation number byte 2 + 1 fails
 *   byte 2: event or allocation number (used if bit 5 or 6 is set)
 *   rest:   the text to parse (inputs shorter than 3 bytes are ignored)
 *
 * Besides crashes, leaks, and undefined behavior (found by the sanitizers),
 * these are treated as bugs, reported with abort():
 *   - the event log differs between the whole-buffer and chunked parses
 *   - callbacks out of order: a key where no key is expected, a value where a
 *     key is expected, mismatched ends, a document that ends inside a
 *     container, more than one document without JSTRM_MULTI_VALUE
 *   - a string or key that is not NUL-terminated, not valid UTF-8, or longer
 *     than the string limit
 *   - NaN or Infinity without JSTRM_ALLOW_NAN_INF, or a precision out of range
 *   - jstrm_finish/jstrm_update results inconsistent with the error count, or
 *     a document count that disagrees with the end_document callbacks
 *   - an allocation failure that is not reported as jstrm_err_nomem
 *
 * Build with `make fuzz_jstrm` (clang, libFuzzer) or `make fuzz_replay` (any
 * compiler; runs the harness over files named on the command line).
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../jstrm.h"

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "fuzz_jstrm: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            abort();                                                           \
        }                                                                      \
    } while (0)

/* ------------------------------------------------------------- allocation */

/* jstrm is compiled with JSTRM_MALLOC etc. pointing here (see the Makefile) */
static long alloc_count;
static long alloc_fail_at; /* 0 = never */
static bool alloc_failed;

void *fuzz_malloc(size_t sz)
{
    if (++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return malloc(sz);
}

void *fuzz_realloc(void *p, size_t sz)
{
    if (++alloc_count == alloc_fail_at) {
        alloc_failed = true;
        return NULL;
    }
    return realloc(p, sz);
}

void fuzz_free(void *p) { free(p); }

/* ------------------------------------------------------- one parse's state */

struct run {
    unsigned flags;
    size_t max_string;
    long events;
    long cancel_at; /* 0 = never */
    size_t input_sz;

    char *log; /* event log, compared between parses */
    size_t log_sz, log_cap;

    /* callback order validation */
    char kind[JSTRM_DEFAULT_MAX_DEPTH + 2]; /* 'a' or 'o' for each open container */
    bool expect_key[JSTRM_DEFAULT_MAX_DEPTH + 2];
    int depth;
    size_t docs_complete;
    bool saw_nomem;
};

static void log_raw(struct run *r, const void *p, size_t n)
{
    if (r->log_sz + n > r->log_cap) {
        r->log_cap = (r->log_sz + n) * 2 + 256;
        r->log = realloc(r->log, r->log_cap);
        CHECK(r->log != NULL, "out of memory in the harness");
    }
    memcpy(r->log + r->log_sz, p, n);
    r->log_sz += n;
}

static void log_tag(struct run *r, char tag) { log_raw(r, &tag, 1); }

/* every callback counts as an event; returns false to cancel at cancel_at */
static bool event(struct run *r) { return ++r->events != r->cancel_at; }

/* well-formed UTF-8 (Unicode table 3-7) */
static bool valid_utf8(const unsigned char *s, size_t n)
{
    size_t i = 0;
    while (i < n) {
        unsigned char b = s[i];
        size_t need;
        unsigned char lo = 0x80, hi = 0xbf;
        if (b < 0x80) {
            ++i;
            continue;
        } else if (b >= 0xc2 && b <= 0xdf) {
            need = 1;
        } else if (b >= 0xe0 && b <= 0xef) {
            need = 2;
            if (b == 0xe0) lo = 0xa0;
            if (b == 0xed) hi = 0x9f;
        } else if (b >= 0xf0 && b <= 0xf4) {
            need = 3;
            if (b == 0xf0) lo = 0x90;
            if (b == 0xf4) hi = 0x8f;
        } else {
            return false;
        }
        if (n - i <= need) return false;
        for (size_t k = 1; k <= need; ++k) {
            if (s[i + k] < lo || s[i + k] > hi) return false;
            lo = 0x80;
            hi = 0xbf;
        }
        i += need + 1;
    }
    return true;
}

/* a value (scalar or container) begins */
static void value_begins(struct run *r)
{
    if (r->depth == 0) {
        CHECK((r->flags & (JSTRM_MULTI_VALUE | JSTRM_JSONL | JSTRM_RECOVER_LINES)) ||
                  r->docs_complete == 0,
              "a second document without JSTRM_MULTI_VALUE");
    } else if (r->kind[r->depth - 1] == 'o') {
        CHECK(!r->expect_key[r->depth - 1], "a value where a key was expected");
        r->expect_key[r->depth - 1] = true;
    }
}

static void push(struct run *r, char kind)
{
    value_begins(r);
    CHECK(r->depth < (int)JSTRM_DEFAULT_MAX_DEPTH, "nesting deeper than the limit");
    r->kind[r->depth] = kind;
    r->expect_key[r->depth] = true;
    ++r->depth;
}

static void pop(struct run *r, char kind)
{
    CHECK(r->depth > 0 && r->kind[r->depth - 1] == kind, "mismatched end callback");
    if (kind == 'o') CHECK(r->expect_key[r->depth - 1], "object ended after a key");
    --r->depth;
}

static void check_string(struct run *r, const char *s, size_t sz)
{
    CHECK(s[sz] == 0, "string not NUL-terminated");
    CHECK(sz <= r->max_string, "string longer than the limit");
    CHECK(valid_utf8((const unsigned char *)s, sz), "string is not valid UTF-8");
}

static bool cb_null(void *c)
{
    struct run *r = c;
    value_begins(r);
    log_tag(r, 'n');
    return event(r);
}

static bool cb_bool(void *c, bool v)
{
    struct run *r = c;
    value_begins(r);
    log_tag(r, v ? 't' : 'f');
    return event(r);
}

static bool cb_int(void *c, int64_t v)
{
    struct run *r = c;
    value_begins(r);
    log_tag(r, 'i');
    log_raw(r, &v, sizeof(v));
    return event(r);
}

static bool cb_uns(void *c, uint64_t v)
{
    struct run *r = c;
    value_begins(r);
    CHECK(v > INT64_MAX, "unsigned callback for a value that fits int64_t");
    log_tag(r, 'u');
    log_raw(r, &v, sizeof(v));
    return event(r);
}

static bool cb_dbl(void *c, double v, int prec)
{
    struct run *r = c;
    value_begins(r);
    CHECK(prec >= 0 && prec <= 17, "precision out of range");
    /* (infinity is possible in strict mode too: 1e999 overflows) */
    CHECK(!isnan(v) || (r->flags & JSTRM_ALLOW_NAN_INF), "NaN without JSTRM_ALLOW_NAN_INF");
    log_tag(r, 'd');
    log_raw(r, &v, sizeof(v));
    log_raw(r, &prec, sizeof(prec));
    return event(r);
}

static bool cb_sobj(void *c)
{
    struct run *r = c;
    push(r, 'o');
    log_tag(r, '{');
    return event(r);
}

static bool cb_eobj(void *c)
{
    struct run *r = c;
    pop(r, 'o');
    log_tag(r, '}');
    return event(r);
}

static bool cb_sarr(void *c)
{
    struct run *r = c;
    push(r, 'a');
    log_tag(r, '[');
    return event(r);
}

static bool cb_earr(void *c)
{
    struct run *r = c;
    pop(r, 'a');
    log_tag(r, ']');
    return event(r);
}

static bool cb_key(void *c, const char *s, size_t sz)
{
    struct run *r = c;
    CHECK(r->depth > 0 && r->kind[r->depth - 1] == 'o' && r->expect_key[r->depth - 1],
          "a key where none was expected");
    r->expect_key[r->depth - 1] = false;
    check_string(r, s, sz);
    log_tag(r, 'k');
    log_raw(r, &sz, sizeof(sz));
    log_raw(r, s, sz);
    return event(r);
}

static bool cb_str(void *c, const char *s, size_t sz)
{
    struct run *r = c;
    value_begins(r);
    check_string(r, s, sz);
    log_tag(r, 's');
    log_raw(r, &sz, sizeof(sz));
    log_raw(r, s, sz);
    return event(r);
}

static bool cb_err(void *c, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    struct run *r = c;
    CHECK(msg != NULL && *msg != 0, "empty error message");
    CHECK(err > jstrm_err_ok && err <= jstrm_err_internal, "unknown error code");
    CHECK(err != jstrm_err_internal, "internal error reported");
    CHECK(ofs <= r->input_sz, "error offset past the end of input");
    CHECK(line >= 1, "line number 0");
    if (err == jstrm_err_nomem) r->saw_nomem = true;
    log_tag(r, 'E');
    log_raw(r, &err, sizeof(err));
    log_raw(r, &ofs, sizeof(ofs));
    log_raw(r, &line, sizeof(line));
    log_raw(r, &col, sizeof(col));
    return event(r);
}

static bool cb_doc(void *c, bool complete)
{
    struct run *r = c;
    if (complete) {
        CHECK(r->depth == 0, "document completed inside a container");
        ++r->docs_complete;
    } else {
        CHECK(r->flags & JSTRM_RECOVER_LINES, "document abandoned without JSTRM_RECOVER_LINES");
        r->depth = 0; /* discard the abandoned document's open containers */
    }
    log_tag(r, complete ? 'D' : 'X');
    return event(r);
}

static const struct jstrm_sax sax = {
    cb_null, cb_bool, cb_int, cb_uns, cb_dbl, cb_sobj, cb_eobj,
    cb_sarr, cb_earr, cb_key, cb_str, cb_err, cb_doc,
};

/*
 * Parse text in chunks of `chunk` bytes (0 = all at once), validating the
 * callbacks. The caller frees r->log.
 */
static void parse(struct run *r, const uint8_t *text, size_t sz, size_t chunk)
{
    struct jstrm p;
    jstrm_init(&p, &sax, r, r->flags);
    if (r->max_string != JSTRM_DEFAULT_MAX_STRING) jstrm_set_max_string(&p, r->max_string);
    if (chunk == 0) chunk = sz ? sz : 1;
    bool update_ok = true;
    for (size_t ofs = 0; update_ok && ofs < sz; ofs += chunk) {
        size_t n = sz - ofs < chunk ? sz - ofs : chunk;
        update_ok = jstrm_update(&p, (const char *)text + ofs, n);
        CHECK(update_ok == (jstrm_errors(&p) == 0), "jstrm_update result disagrees with errors");
    }
    bool ok = jstrm_finish(&p);
    CHECK(ok == (jstrm_errors(&p) == 0), "jstrm_finish result disagrees with errors");
    CHECK(jstrm_documents(&p) == r->docs_complete, "document count disagrees with callbacks");
    if (ok) {
        CHECK(r->depth == 0, "successful parse ended inside a container");
        if (!(r->flags & (JSTRM_MULTI_VALUE | JSTRM_JSONL | JSTRM_RECOVER_LINES))) {
            CHECK(r->docs_complete == 1, "successful strict parse without exactly one document");
        }
    }
    log_tag(r, ok ? 'O' : 'F');
}

static void run_init(struct run *r, unsigned flags, size_t max_string, long cancel_at,
                     size_t input_sz)
{
    memset(r, 0, sizeof(*r));
    r->flags = flags;
    r->max_string = max_string;
    r->cancel_at = cancel_at;
    r->input_sz = input_sz;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    if (size < 3) return 0;
    unsigned flags = data[0];
    unsigned config = data[1];
    long number = data[2];
    const uint8_t *text = data + 3;
    size_t sz = size - 3;

    size_t chunk = (config & 15) + 1;
    size_t max_string = (config & 16) ? 8 : JSTRM_DEFAULT_MAX_STRING;
    long cancel_at = (config & 32) ? number + 1 : 0;

    /* 1, 2: whole-buffer and chunked parses must produce the same events */
    struct run whole, chunked;
    alloc_count = 0;
    alloc_fail_at = 0;
    run_init(&whole, flags, max_string, cancel_at, sz);
    parse(&whole, text, sz, 0);
    run_init(&chunked, flags, max_string, cancel_at, sz);
    parse(&chunked, text, sz, chunk);
    if (whole.log_sz != chunked.log_sz || memcmp(whole.log, chunked.log, whole.log_sz) != 0) {
        size_t i = 0;
        while (i < whole.log_sz && i < chunked.log_sz && whole.log[i] == chunked.log[i]) ++i;
        fprintf(stderr,
                "fuzz_jstrm: chunk size %zu changed the events (%zu vs %zu log bytes, "
                "first difference at log byte %zu)\n",
                chunk, whole.log_sz, chunked.log_sz, i);
        abort();
    }
    free(whole.log);
    free(chunked.log);

    /* 3: an allocation failure must be reported as jstrm_err_nomem */
    if (config & 64) {
        struct run r;
        alloc_count = 0;
        alloc_fail_at = number + 1;
        alloc_failed = false;
        run_init(&r, flags, max_string, 0, sz);
        parse(&r, text, sz, chunk);
        if (alloc_failed) {
            CHECK(r.saw_nomem, "allocation failure not reported as jstrm_err_nomem");
            CHECK(r.log[r.log_sz - 1] == 'F', "parse succeeded despite an allocation failure");
        }
        free(r.log);
        alloc_fail_at = 0;
    }
    return 0;
}

#ifdef FUZZ_REPLAY
/* without libFuzzer: run each file named on the command line once */
int main(int argc, char *argv[])
{
    for (int i = 1; i < argc; ++i) {
        FILE *f = fopen(argv[i], "rb");
        if (f == NULL) {
            perror(argv[i]);
            return 1;
        }
        uint8_t *buf = NULL;
        size_t n = 0, cap = 0, got;
        do {
            if (n == cap) {
                cap = cap * 2 + 4096;
                buf = realloc(buf, cap);
                if (buf == NULL) return 1;
            }
            got = fread(buf + n, 1, cap - n, f);
            n += got;
        } while (got != 0);
        fclose(f);
        LLVMFuzzerTestOneInput(buf, n);
        free(buf);
    }
    printf("fuzz_replay: %d inputs OK\n", argc - 1);
    return 0;
}
#endif
