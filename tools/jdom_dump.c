/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * jdom_dump: parse JSON with jdom and write each document back out, one per
 * line (or pretty-printed with -p). Exits 0 if the input parsed without fatal
 * errors, 1 otherwise, so it also serves as a JSONTestSuite client for jdom.
 *
 * Usage: jdom_dump [-p] [-a] [-q] [-b bufsize] [-x flag,...] [-c depth] [FILE|-]
 *   -p  pretty-print          -a  escape non-ASCII
 *   -q  parse only, no output -b  read size (default 4096)
 *   -x  jstrm flags and jdom options (see flag_names below)
 *   -c  write a clone of each document limited to depth container levels
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jdom.h"
#include "prog_util.h"

static const struct {
    const char *name;
    unsigned flag;
} flag_names[] = {
    {"multi", JSTRM_MULTI_VALUE},
    {"jsonl", JSTRM_JSONL},
    {"recover", JSTRM_RECOVER_LINES},
    {"comments", JSTRM_ALLOW_COMMENTS},
    {"trailing-commas", JSTRM_ALLOW_TRAILING_COMMAS},
    {"nan-inf", JSTRM_ALLOW_NAN_INF},
    {"json5-syntax", JSTRM_JSON5_SYNTAX},
    {"strict-unicode", JSTRM_STRICT_UNICODE},
    {"jsonc", JSTRM_JSONC},
    {"json5", JSTRM_JSON5},
    {"dup-keep-last", JDOM_DUP_KEEP_LAST},
    {"dup-keep-first", JDOM_DUP_KEEP_FIRST},
    {"dup-last-wins", JDOM_DUP_LAST_WINS},
    {"dup-first-wins", JDOM_DUP_FIRST_WINS},
    {"dup-error", JDOM_DUP_ERROR},
};

static const struct {
    const char *name;
    unsigned flag;
} write_names[] = {
    {"sort-keys", JDOM_WRITE_SORT_KEYS},
    {"shortest", JDOM_WRITE_SHORTEST},
    {"nonfinite-error", JDOM_WRITE_NONFINITE_ERROR},
    {"nonfinite-json5", JDOM_WRITE_NONFINITE_JSON5},
    {"escape-slash", JDOM_WRITE_ESCAPE_SLASH},
    {"escape-html", JDOM_WRITE_ESCAPE_HTML},
    {"escape-js", JDOM_WRITE_ESCAPE_JS},
    {"crlf", JDOM_WRITE_CRLF},
};
#define NELTS(x) (sizeof(x) / sizeof(x[0]))

struct options {
    unsigned write_flags;
    bool quiet;
    bool clone;
    unsigned clone_depth;
};

static bool parse_flags(const char *arg, unsigned *flags)
{
    while (*arg) {
        size_t len = strcspn(arg, ",");
        size_t i;
        for (i = 0; i < NELTS(flag_names); ++i) {
            if (strlen(flag_names[i].name) == len && strncmp(arg, flag_names[i].name, len) == 0) {
                if (strncmp(arg, "dup-", 4) == 0) {
                    *flags &= ~JDOM_DUP_MASK; /* the last duplicate policy given counts */
                }
                *flags |= flag_names[i].flag;
                break;
            }
        }
        if (i == NELTS(flag_names)) {
            fprintf(stderr, "unknown flag \"%.*s\". Supported values are:", (int)len, arg);
            for (i = 0; i < NELTS(flag_names); ++i) fprintf(stderr, " %s", flag_names[i].name);
            fprintf(stderr, "\n");
            return false;
        }
        arg += len;
        if (*arg == ',') ++arg;
    }
    return true;
}

static bool parse_write_flags(const char *arg, unsigned *flags)
{
    while (*arg) {
        size_t len = strcspn(arg, ",");
        size_t i;
        for (i = 0; i < NELTS(write_names); ++i) {
            if (strlen(write_names[i].name) == len && strncmp(arg, write_names[i].name, len) == 0) {
                if (strncmp(arg, "nonfinite-", 10) == 0) *flags &= ~JDOM_WRITE_NONFINITE_MASK;
                *flags |= write_names[i].flag;
                break;
            }
        }
        if (i == NELTS(write_names)) {
            fprintf(stderr, "unknown write option \"%.*s\". Supported values are:", (int)len, arg);
            for (i = 0; i < NELTS(write_names); ++i) fprintf(stderr, " %s", write_names[i].name);
            fprintf(stderr, "\n");
            return false;
        }
        arg += len;
        if (*arg == ',') ++arg;
    }
    return true;
}

static bool to_stdout(void *cargo, const char *bytes, size_t n)
{
    (void)cargo;
    return fwrite(bytes, 1, n, stdout) == n;
}

static bool on_document(void *cargo, const struct jdom_match *m)
{
    const struct jdom_doc *doc = m->doc;
    const struct options *o = cargo;
    if (o->quiet) return true;
    const struct jdom_value *root = jdom_root(doc);
    struct jdom_doc *copy = NULL;
    if (o->clone) {
        copy = jdom_clone(root, o->clone_depth);
        if (copy == NULL) return false;
        root = jdom_root(copy);
    }
    /* one document per line; the line break follows the output's style */
    bool ok = jdom_write(root, o->write_flags | JDOM_WRITE_FINAL_NEWLINE, to_stdout, NULL);
    if (!ok) fprintf(stderr, "document %zu: write failed\n", jdom_doc_index(doc));
    if (copy != NULL && jdom_doc_truncated(copy) != 0) {
        fprintf(stderr, "document %zu: %zu containers truncated\n", jdom_doc_index(doc),
                jdom_doc_truncated(copy));
    }
    jdom_doc_free(copy);
    return ok;
}

int main(int argc, char *argv[])
{
    struct options o = {0, false, false, 0};
    unsigned flags = 0;
    size_t bufsize = 4096;
    int opt;
    struct prog_opt st = PROG_OPT_INIT;
    prog_binary_stdio();
    while ((opt = prog_getopt(argc, argv, "pi:aw:qb:x:c:", &st)) != -1) {
        switch (opt) {
            case 'p':
                o.write_flags = (o.write_flags & ~JDOM_WRITE_INDENT_MASK) | JDOM_WRITE_PRETTY;
                break;
            case 'i': {
                unsigned indent = strcmp(st.arg, "t") == 0 ? JDOM_WRITE_TABS
                                                          : (unsigned)strtoul(st.arg, NULL, 10);
                if (indent > 8 && indent != JDOM_WRITE_TABS) {
                    fprintf(stderr, "-i takes 0-8 (spaces) or t (tabs)\n");
                    return 2;
                }
                o.write_flags = (o.write_flags & ~JDOM_WRITE_INDENT_MASK) | indent;
                break;
            }
            case 'w':
                if (!parse_write_flags(st.arg, &o.write_flags)) return 2;
                break;
            case 'a': o.write_flags |= JDOM_WRITE_ASCII; break;
            case 'q': o.quiet = true; break;
            case 'b': bufsize = strtoul(st.arg, NULL, 0); break;
            case 'x':
                if (!parse_flags(st.arg, &flags)) return 2;
                break;
            case 'c':
                o.clone = true;
                o.clone_depth = (unsigned)strtoul(st.arg, NULL, 0);
                break;
            default:
                fprintf(stderr, "usage: %s [-p] [-i indent] [-a] [-w option,...] [-q] [-b bufsize] [-x flag,...]\n"
                        "       [-c depth] [FILE|-]\n",
                        argv[0]);
                return 2;
        }
    }
    if (bufsize == 0) bufsize = 4096;
    int fd = 0;
    if (st.ind < argc && strcmp(argv[st.ind], "-") != 0) {
        fd = prog_open(argv[st.ind]);
        if (fd < 0) {
            fprintf(stderr, "%s: %s\n", argv[st.ind], strerror(errno));
            return 2;
        }
    }
    char *buf = malloc(bufsize);
    if (buf == NULL) return 2;
    struct jdom_parser p;
    jdom_parser_init(&p, flags);
    jdom_parser_match(&p, ".", 0, on_document, &o, NULL);
    bool ok = true;
    for (;;) {
        ptrdiff_t n = prog_read(fd, buf, bufsize);
        if (n < 0) {
            fprintf(stderr, "read: %s\n", strerror(errno));
            ok = false;
            break;
        }
        if (n == 0 || !jdom_parser_update(&p, buf, (size_t)n)) break;
    }
    ok = jdom_parser_finish(&p) && ok;
    const struct jdom_error *e = jdom_parser_error(&p);
    if (e->code != 0) {
        fprintf(stderr, "error %d at offset %zu (line %zu, column %zu): %s\n", e->code, e->offset,
                e->line, e->col, e->message);
    }
    if (jdom_parser_skipped(&p) != 0) {
        fprintf(stderr, "%zu lines skipped\n", jdom_parser_skipped(&p));
    }
    free(buf);
    if (fd != 0) prog_close(fd);
    return ok ? 0 : 1;
}
