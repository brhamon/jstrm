/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * echo_jdom: read JSON with jdom and write it back out compactly.
 *
 *   usage: echo_jdom [-d DEPTH] [FILE]
 *
 * The same program as echo_jstrm.c, written with jdom: reads FILE, or
 * standard input, which may hold any number of JSON values (concatenated, or
 * one per line), and writes each on a line of its own with no whitespace.
 * For valid input its output is the same as echo_jstrm's:
 *
 *   $ printf '{ "a": [1, 2.50, "x\\u0041"] }  [ ]' | echo_jdom
 *   {"a":[1,2.5,"xA"]}
 *   []
 *
 * What it shows about jdom:
 *   - the streaming parser: input fed in chunks, and the pattern ".",
 *     whose callback receives each document as soon as it is complete, so
 *     only one document is in memory at a time, however long the input
 *   - documents passed to the callback are borrowed: use them there, and
 *     jdom frees them when the callback returns
 *   - jdom_write, which writes a whole tree through an output callback
 *   - writer options: compact output, non-ASCII escaped, and an error for a
 *     number that overflowed to infinity
 *   - the parser's error, with its position, after jdom_parser_finish
 *
 * Compared with echo_jstrm.c: no callbacks per value and no state of its
 * own, but each document is built in memory before it is written, and a
 * document that has an error isn't written at all.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jdom.h"

/* What the callback needs, passed to it as cargo. */
struct echo {
    const char *name; /* the input's name, for error messages */
    bool wrote;        /* some of the current document has been written */
    bool write_failed;
};

/* jdom_write's output callback: it gets the text in pieces. */
static bool write_out(void *cargo, const char *bytes, size_t n)
{
    struct echo *e = (struct echo *)cargo;
    e->wrote = true;
    return fwrite(bytes, 1, n, stdout) == n;
}

/*
 * The writer options:
 *   - no JDOM_WRITE_INDENT: compact, with no whitespace
 *   - JDOM_WRITE_ASCII: non-ASCII characters as \uXXXX escapes, as
 *     jstrm_utf8_to_json_string writes them for echo_jstrm
 *   - JDOM_WRITE_NONFINITE_ERROR: 1e400 overflows to infinity, which JSON
 *     can't express; fail rather than write null (the default)
 *   - JDOM_WRITE_FINAL_NEWLINE: end the document's line
 * Doubles are written with the precision they were read with (2.50 as 2.5),
 * and always as doubles (1.0, never 1).
 */
#define WRITE_FLAGS (JDOM_WRITE_ASCII | JDOM_WRITE_NONFINITE_ERROR | JDOM_WRITE_FINAL_NEWLINE)

/* The "." match: called with each document as soon as it is complete. The
 * document is borrowed: it is freed when this returns, so it's written out
 * here. m->value is its root (m->doc is the document itself). */
static bool on_document(void *cargo, const struct jdom_match *m)
{
    struct echo *e = (struct echo *)cargo;
    e->wrote = false;
    if (!jdom_write(m->value, WRITE_FLAGS, write_out, e)) {
        /* the output failed, or a number was too large: stop parsing, which
         * jdom_parser_finish reports as a cancelled parse. The writer buffers
         * its output, but part of a large document may be out already: end
         * its line, so the message doesn't trail it. */
        if (e->wrote) putchar('\n');
        e->write_failed = true;
        return false;
    }
    return true;
}

static int usage(void)
{
    fputs("usage: echo_jdom [-d DEPTH] [FILE]\n", stderr);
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

    /* jdom options share the flags word with jstrm's: JSTRM_MULTI_VALUE
     * accepts any number of documents. The pattern "." asks for each whole
     * document. The writer walks the tree without recursion, so a deep
     * document is no problem for it either. */
    struct jdom_parser parser;
    jdom_parser_init(&parser, JSTRM_MULTI_VALUE);
    jdom_parser_match(&parser, ".", 0, on_document, &e, NULL);
    jdom_parser_set_max_depth(&parser, (unsigned)depth);

    /* Feed the input as it comes; a document may be split anywhere between
     * chunks. jdom_parser_update returns false once the parse has failed. */
    char buf[65536];
    bool ok = true;
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0) ok = jdom_parser_update(&parser, buf, n);
    bool read_failed = ferror(in) != 0;
    if (read_failed) perror(e.name);
    if (in != stdin) fclose(in);
    /* Always finish: it reports input that ended too soon and frees the
     * parser's memory. */
    ok = jdom_parser_finish(&parser) && ok && !read_failed;

    /* flush first, so on a terminal the documents come before any message */
    bool out_failed = fflush(stdout) != 0 || ferror(stdout);
    const struct jdom_error *err = jdom_parser_error(&parser);
    if (out_failed) {
        perror("output");
        ok = false;
    } else if (e.write_failed) {
        /* jdom_write failed, but not for the output: it met an infinity */
        fprintf(stderr, "%s: a number is too large for a double\n", e.name);
    } else if (err->code != 0) {
        fprintf(stderr, "%s:%zu:%zu: %s\n", e.name, err->line, err->col, err->message);
    }
    return ok ? 0 : 1;
}
