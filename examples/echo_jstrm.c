/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * echo_jstrm: read JSON with jstrm and write it back out compactly.
 *
 *   usage: echo_jstrm [-d DEPTH] [FILE]
 *
 * Reads FILE, or standard input, which may hold any number of JSON values
 * (concatenated, or one per line), and writes each on a line of its own with
 * no whitespace:
 *
 *   $ printf '{ "a": [1, 2.50, "x\\u0041"] }  [ ]' | echo_jstrm
 *   {"a":[1,2.5,"xA"]}
 *   []
 *
 * What it shows about jstrm:
 *   - feeding the parser input in chunks as it arrives, and finishing it
 *   - writing output from the callbacks, with state kept in the cargo pointer
 *   - re-escaping strings with jstrm_utf8_to_json_string (callbacks get them
 *     unescaped) and printing numbers so that they keep their kind
 *   - reporting errors with their position, and stopping the parse from a
 *     callback that can't go on
 *   - any depth of nesting: the state is one flag however deep the input
 *     goes, so the depth limit (jstrm_set_max_depth, -d) can be raised
 *     freely; jstrm reports input nested deeper than the limit as an error
 */
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jstrm.h"

/* The state, passed to every callback as cargo. Compact JSON needs a comma
 * before a value or key exactly when something already ends at this level:
 * a value, or a closed container. Opening a container, writing a key (with
 * its colon) and starting a new document reset that. */
struct echo {
    const char *name; /* the input's name, for error messages */
    bool need_comma;  /* the last thing written completed a value */
    bool in_document; /* part of a document is on the current line */
};

/* Called before writing a value or a key. */
static void separate(struct echo *e)
{
    if (e->need_comma) putchar(',');
    e->in_document = true;
}

static bool on_null(void *cargo)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    fputs("null", stdout);
    e->need_comma = true;
    return true;
}

static bool on_boolean(void *cargo, bool value)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    fputs(value ? "true" : "false", stdout);
    e->need_comma = true;
    return true;
}

static bool on_int(void *cargo, int64_t value)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    printf("%" PRId64, value);
    e->need_comma = true;
    return true;
}

/* integers above INT64_MAX, up to UINT64_MAX */
static bool on_unsigned(void *cargo, uint64_t value)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    printf("%" PRIu64, value);
    e->need_comma = true;
    return true;
}

/* Any other number. precision is the count of significant digits in the
 * input, so %.*g writes as many as were read. */
static bool on_double(void *cargo, double value, int precision)
{
    struct echo *e = (struct echo *)cargo;
    if (!isfinite(value)) {
        /* 1e400 overflows to infinity, which JSON can't express: give up,
         * which jstrm reports to on_error as a cancelled parse */
        fprintf(stderr, "%s: a number is too large for a double\n", e->name);
        return false;
    }
    char text[40];
    snprintf(text, sizeof(text), "%.*g", precision, value);
    /* %g drops a fraction of zeros, so 1.0 becomes 1. Add ".0" back, so that a
     * reader still sees a floating-point number rather than an integer. This
     * relies on the "C" locale's decimal point: the program never calls
     * setlocale, so that's the one in effect. */
    if (strpbrk(text, ".e") == NULL) strcat(text, ".0");
    separate(e);
    fputs(text, stdout);
    e->need_comma = true;
    return true;
}

static bool on_start_object(void *cargo)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    putchar('{');
    e->need_comma = false;
    return true;
}

static bool on_end_object(void *cargo)
{
    struct echo *e = (struct echo *)cargo;
    putchar('}');
    e->need_comma = true;
    return true;
}

static bool on_start_array(void *cargo)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    putchar('[');
    e->need_comma = false;
    return true;
}

static bool on_end_array(void *cargo)
{
    struct echo *e = (struct echo *)cargo;
    putchar(']');
    e->need_comma = true;
    return true;
}

/* Strings arrive unescaped, and are only borrowed: str is valid until the
 * callback returns, which is all the time needed to write it out. sz is the
 * length; the string may contain NUL bytes (from \u0000). */
static bool write_string(const char *str, size_t sz)
{
    size_t len;
    char *escaped = jstrm_utf8_to_json_string(str, sz, &len);
    if (escaped == NULL) return false; /* out of memory: cancel the parse */
    putchar('"');
    fwrite(escaped, 1, len, stdout);
    putchar('"');
    jstrm_free(escaped); /* memory from jstrm goes back to jstrm */
    return true;
}

static bool on_key(void *cargo, const char *key, size_t sz)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    if (!write_string(key, sz)) return false;
    putchar(':');
    e->need_comma = false; /* the value follows the colon directly */
    return true;
}

static bool on_string(void *cargo, const char *str, size_t sz)
{
    struct echo *e = (struct echo *)cargo;
    separate(e);
    if (!write_string(str, sz)) return false;
    e->need_comma = true;
    return true;
}

/* After each top-level value: end its line. */
static bool on_end_document(void *cargo, bool complete)
{
    struct echo *e = (struct echo *)cargo;
    (void)complete; /* always true without JSTRM_RECOVER_LINES */
    putchar('\n');
    e->need_comma = false;
    e->in_document = false;
    return true;
}

/* Every error and warning comes here. Without JSTRM_RECOVER_LINES the
 * errors are fatal; the warnings (invalid UTF-8, replaced with U+FFFD) are
 * reported and the parse goes on. */
static bool on_error(void *cargo, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    struct echo *e = (struct echo *)cargo;
    (void)ofs;
    (void)err;
    if (e->in_document) {
        /* end the partial output's line, so the message doesn't trail it */
        putchar('\n');
        e->in_document = false;
    }
    fflush(stdout); /* so the output comes before the message, on a terminal */
    fprintf(stderr, "%s:%zu:%zu: %s\n", e->name, line, col, msg);
    return true;
}

static const struct jstrm_sax echo_sax = {
    on_null,         on_boolean,      on_int,      on_unsigned,  on_double,
    on_start_object, on_end_object,   on_start_array, on_end_array, on_key,
    on_string,       on_error,        on_end_document,
};

static int usage(void)
{
    fputs("usage: echo_jstrm [-d DEPTH] [FILE]\n", stderr);
    return 2;
}

int main(int argc, char *argv[])
{
    unsigned long depth = JSTRM_DEFAULT_MAX_DEPTH;
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-d") == 0) {
        char *end;
        depth = strtoul(argv[i + 1], &end, 10);
        if (*end != 0 || depth == 0 || depth > 1000000000) return usage();
        i += 2;
    }
    if (argc - i > 1 || (i < argc && argv[i][0] == '-')) return usage();

    struct echo e = {"<stdin>", false, false};
    FILE *in = stdin;
    if (i < argc) {
        e.name = argv[i];
        /* binary mode, so Windows passes the bytes through unchanged; standard
         * input stays in text mode, which is harmless for JSON */
        in = fopen(argv[i], "rb");
        if (in == NULL) {
            perror(argv[i]);
            return 1;
        }
    }

    struct jstrm parser;
    jstrm_init(&parser, &echo_sax, &e, JSTRM_MULTI_VALUE);
    jstrm_set_max_depth(&parser, (unsigned)depth);

    /* Feed the input as it comes. A value may be split anywhere between
     * chunks; jstrm picks up where it left off. jstrm_update returns false
     * once the parse has failed, and then there's no point reading on. */
    char buf[65536];
    bool ok = true;
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) ok = jstrm_update(&parser, buf, n);
    if (ferror(in)) {
        perror(e.name);
        ok = false;
    }
    if (in != stdin) fclose(in);
    /* Always finish: it reports input that ended too soon (an unclosed
     * array, say) and releases what the parser allocated. */
    ok = jstrm_finish(&parser) && ok;

    if (fflush(stdout) != 0 || ferror(stdout)) {
        perror("output");
        ok = false;
    }
    return ok ? 0 : 1;
}
