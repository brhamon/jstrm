/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * sse_jdom: print the text of a streamed chat response as it arrives.
 *
 *   usage: sse_jdom [-p PATTERN] [-e EVENT] [FILE]
 *
 * Chat APIs stream their answers as Server-Sent Events (SSE): each event is
 * a few "data:" lines holding one JSON object, and a blank line ends it.
 * sse_jdom reads such a stream from FILE or standard input, removes the SSE
 * framing, and gives each event's JSON to one jdom streaming parser. A match
 * prints every string found at PATTERN as soon as its event arrives.
 *
 *   OpenAI Chat Completions (the default pattern):
 *     curl -sN https://.../chat/completions ... | sse_jdom
 *     each event is a chunk like {"choices":[{"delta":{"content":"Hel"}}]},
 *     and "data: [DONE]" ends the stream
 *
 *   OpenAI Responses API, whose events are named:
 *     ... | sse_jdom -e response.output_text.delta -p .delta
 *     only events named response.output_text.delta are parsed, and each
 *     has the next piece of text in "delta"
 *
 *   -p PATTERN  print the strings at this jq path in each event's JSON
 *               (default .choices[].delta.content)
 *   -e EVENT    parse only events with this name (the SSE "event:" field;
 *               an event without one is named "message")
 *
 * What it shows about jdom:
 *   - a pattern given by the user: jdom_parser_match reports a bad one with
 *     its position
 *   - one parser for the whole stream (JSTRM_MULTI_VALUE), with the matched
 *     strings printed as soon as each event is parsed; jdom_parser_documents
 *     checks that each event held exactly one JSON value
 *   - strings may contain NUL bytes (\u0000): jdom_get_string gives the length
 *
 * The SSE rules followed (from the HTML standard): lines end with LF, CRLF,
 * or CR; a line starting with ':' is a comment; "data:" lines are joined
 * with newlines; one space after the colon is dropped; a blank line ends the
 * event; an event without data is ignored; an unfinished event at the end of
 * the input is dropped. The "id" and "retry" fields don't matter here.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jdom.h"

/* ------------------------------------------------------------ buffers */

struct buf {
    char *p;
    size_t n, cap;
};

static bool buf_add(struct buf *b, const char *s, size_t n)
{
    if (b->cap - b->n < n) {
        size_t cap = b->cap ? b->cap : 256;
        while (cap - b->n < n) {
            if (cap > (size_t)-1 / 2) return false;
            cap *= 2;
        }
        char *p = (char *)realloc(b->p, cap);
        if (p == NULL) return false;
        b->p = p;
        b->cap = cap;
    }
    if (n != 0) memcpy(b->p + b->n, s, n);
    b->n += n;
    return true;
}

/* ---------------------------------------------------------------- state */

struct sse {
    const char *only_event;    /* -e, or NULL for every event */
    struct jdom_parser parser; /* one for the whole stream */
    struct buf line;           /* the line being read */
    struct buf data;           /* the event's data so far */
    bool in_event;             /* a line of the event has been read */
    bool has_data;             /* the event has had a data line */
    char event[128];           /* the event's name */
    bool event_too_long;       /* ... or it was too long to keep */
    size_t line_no;            /* of the line being read, from 1 */
    size_t event_line;         /* where the event began */
    bool done;                 /* "data: [DONE]" was seen */
    bool failed;
    bool printed;              /* text was written since the last line break */
};

/* The match: a piece of text. Print it at once, so it appears as the
 * response streams in. */
static bool print_text(void *cargo, const struct jdom_match *m)
{
    struct sse *s = (struct sse *)cargo;
    size_t len = 0;
    const char *text = jdom_get_string(m->value, &len);
    if (text == NULL) return true; /* not a string: null, or a missing piece */
    fwrite(text, 1, len, stdout);
    fflush(stdout);
    s->printed = true;
    return true;
}

static void fail(struct sse *s, const char *what)
{
    if (s->printed) { /* end the text's line, so the message doesn't trail it */
        putchar('\n');
        fflush(stdout);
        s->printed = false;
    }
    fprintf(stderr, "event at line %zu: %s\n", s->event_line, what);
    s->failed = true;
}

/* A blank line: the event is complete. */
static void dispatch(struct sse *s)
{
    bool wanted = s->has_data && (s->only_event == NULL ||
                                  (!s->event_too_long && strcmp(s->event, s->only_event) == 0));
    if (wanted) {
        s->data.n -= 1; /* the newline after the last data line */
        if (s->data.n == 6 && memcmp(s->data.p, "[DONE]", 6) == 0) {
            s->done = true; /* Chat Completions' end of stream; not JSON */
        } else {
            /* one JSON value per event: the newline ends a number, and the
             * document count says whether there was exactly one value */
            size_t before = jdom_parser_documents(&s->parser);
            if (!jdom_parser_update(&s->parser, s->data.p, s->data.n) ||
                !jdom_parser_update(&s->parser, "\n", 1)) {
                fail(s, jdom_parser_error(&s->parser)->message);
            } else if (jdom_parser_documents(&s->parser) != before + 1) {
                fail(s, "the data is not one JSON value");
            }
        }
    }
    s->data.n = 0;
    s->in_event = s->has_data = s->event_too_long = false;
    strcpy(s->event, "message");
}

/* One complete line, without its line ending. */
static void process_line(struct sse *s)
{
    const char *line = s->line.p;
    size_t len = s->line.n;
    if (s->line_no == 1 && len >= 3 && memcmp(line, "\xEF\xBB\xBF", 3) == 0) {
        line += 3; /* a byte order mark at the start of the stream */
        len -= 3;
    }
    if (len == 0) {
        dispatch(s);
        return;
    }
    if (!s->in_event) {
        s->in_event = true;
        s->event_line = s->line_no;
    }
    if (line[0] == ':') return; /* a comment, such as a keep-alive */
    const char *colon = (const char *)memchr(line, ':', len);
    size_t name_len = colon != NULL ? (size_t)(colon - line) : len;
    const char *value = colon != NULL ? colon + 1 : line + len;
    size_t value_len = (size_t)(line + len - value);
    if (value_len > 0 && value[0] == ' ') {
        ++value;
        --value_len;
    }
    if (name_len == 4 && memcmp(line, "data", 4) == 0) {
        if (!buf_add(&s->data, value, value_len) || !buf_add(&s->data, "\n", 1)) {
            fail(s, "out of memory");
            return;
        }
        s->has_data = true;
    } else if (name_len == 5 && memcmp(line, "event", 5) == 0) {
        /* a name too long to keep can't be the one -e asks for */
        s->event_too_long = value_len >= sizeof(s->event) || memchr(value, 0, value_len) != NULL;
        if (!s->event_too_long) {
            memcpy(s->event, value, value_len);
            s->event[value_len] = 0;
        }
    }
}

/* Split the input into lines; a line may span reads. */
static void read_stream(struct sse *s, FILE *in)
{
    char chunk[4096];
    bool after_cr = false; /* the last byte ended a line with CR */
    size_t n;
    s->line_no = 1;
    while (!s->done && !s->failed && (n = fread(chunk, 1, sizeof(chunk), in)) > 0) {
        for (size_t i = 0; i < n && !s->done && !s->failed; ++i) {
            char c = chunk[i];
            if (c == '\n' && after_cr) { /* the LF of a CRLF */
                after_cr = false;
                continue;
            }
            after_cr = c == '\r';
            if (c == '\r' || c == '\n') {
                process_line(s);
                s->line.n = 0;
                ++s->line_no;
            } else if (!buf_add(&s->line, &c, 1)) {
                fail(s, "out of memory");
            }
        }
    }
    if (ferror(in)) {
        perror("read");
        s->failed = true;
    }
}

static int usage(void)
{
    fputs("usage: sse_jdom [-p PATTERN] [-e EVENT] [FILE]\n", stderr);
    return 2;
}

int main(int argc, char *argv[])
{
    const char *pattern = ".choices[].delta.content";
    const char *only_event = NULL;
    int i = 1;
    for (; i + 1 < argc && argv[i][0] == '-' && argv[i][1] != 0 && argv[i][2] == 0; i += 2) {
        if (argv[i][1] == 'p') {
            pattern = argv[i + 1];
        } else if (argv[i][1] == 'e') {
            only_event = argv[i + 1];
        } else {
            return usage();
        }
    }
    if (argc - i > 1 || (i < argc && argv[i][0] == '-')) return usage();

    static struct sse s; /* static: zeroed, and kept off the stack */
    s.only_event = only_event;
    strcpy(s.event, "message");
    jdom_parser_init(&s.parser, JSTRM_MULTI_VALUE);
    struct jdom_error err;
    if (jdom_parser_match(&s.parser, pattern, 0, print_text, &s, &err) < 0) {
        fprintf(stderr, "pattern %s, column %zu: %s\n", pattern, err.col, err.message);
        jdom_parser_finish(&s.parser);
        return 2;
    }

    FILE *in = stdin;
    if (i < argc) {
        /* binary mode: SSE line endings are handled here, whatever they are */
        in = fopen(argv[i], "rb");
        if (in == NULL) {
            perror(argv[i]);
            jdom_parser_finish(&s.parser);
            return 1;
        }
    }
    read_stream(&s, in);
    if (in != stdin) fclose(in);
    /* always finish: it frees the parser (each event was complete already) */
    if (!jdom_parser_finish(&s.parser) && !s.failed) fail(&s, jdom_parser_error(&s.parser)->message);
    if (s.printed) putchar('\n');
    free(s.line.p);
    free(s.data.p);
    if (fflush(stdout) != 0 || ferror(stdout)) {
        perror("output");
        return 1;
    }
    return s.failed ? 1 : 0;
}
