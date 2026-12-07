/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../jstrm.h"
#include "../tools/prog_util.h"

static bool progress_counter = false;
static bool verbose = false;
static bool compact_output = true;
static unsigned parser_flags = 0; /* JSTRM_* extension flags (-x) */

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
};

extern struct jstrm_sax minimal_sax;
extern struct jstrm_sax flatten_sax;
extern void *new_flatten_sax_context(bool);
extern void *new_minimal_sax_context(bool);
extern void dump_minimal_sax_context(void *);

typedef void *(*new_sax_context_fn)(bool);
typedef void (*dump_sax_context_fn)(void *);

struct sax_entry {
    const char *name;
    const struct jstrm_sax *sax;
    new_sax_context_fn new_sax_context;
    dump_sax_context_fn dump_sax_context;
};

static const struct sax_entry sax_table[] = {
    {"minimal", &minimal_sax, &new_minimal_sax_context, &dump_minimal_sax_context},
    {"flatten", &flatten_sax, &new_flatten_sax_context, NULL},
};
#define NELTS(x) (sizeof(x) / sizeof(x[0]))

/* parse a comma-separated list of flag names (see flag_names) */
static bool parse_flags(const char *arg, unsigned *flags)
{
    while (*arg) {
        size_t len = strcspn(arg, ",");
        size_t i;
        for (i = 0; i < NELTS(flag_names); ++i) {
            if (strlen(flag_names[i].name) == len && strncmp(arg, flag_names[i].name, len) == 0) {
                *flags |= flag_names[i].flag;
                break;
            }
        }
        if (i == NELTS(flag_names)) {
            fprintf(stderr, "unknown flag \"%.*s\". Supported values are:", (int)len, arg);
            for (i = 0; i < NELTS(flag_names); ++i) {
                fprintf(stderr, " %s", flag_names[i].name);
            }
            fprintf(stderr, "\n");
            return false;
        }
        arg += len;
        if (*arg == ',') {
            ++arg;
        }
    }
    return true;
}

static bool do_fd(const struct jstrm_sax *sax, new_sax_context_fn new_ctx,
                  dump_sax_context_fn dump_fn, size_t bufsize, int fd)
{
    char *buf = (char *)malloc(bufsize);
    ptrdiff_t nbr_of_bytes;
    struct jstrm jstrm;
    void *cargo = NULL;
    size_t total_bytes = 0;
    bool ok = false;
    if (buf == NULL) {
        fprintf(stderr, "out of memory\n");
        return false;
    }
    if (new_ctx) {
        cargo = (*new_ctx)(compact_output);
    }
    jstrm_init(&jstrm, sax, cargo, parser_flags);
    do {
        nbr_of_bytes = prog_read(fd, buf, bufsize);
        if (nbr_of_bytes < 0) {
            fprintf(stderr, "\nerror reading stdin\n%s\n", strerror(errno));
            break;
        } else if (nbr_of_bytes == 0) {
            if (progress_counter) {
                fprintf(stderr, " done\n");
            }
            break;
        }
        ok = jstrm_update(&jstrm, buf, (size_t)nbr_of_bytes);
        if (ok) {
            total_bytes += (size_t)nbr_of_bytes;
            if (progress_counter) {
                fprintf(stderr, "%16zu bytes processed\r", total_bytes);
                fflush(stderr);
            }
        }
    } while (ok && nbr_of_bytes != 0);
    /* always call jstrm_finish: it releases the parser's memory, even after an error */
    ok = jstrm_finish(&jstrm) && ok;
    free(buf);
    if (!ok) {
        printf("\n"); /* end any partial output */
    }
    if (verbose && dump_fn) {
        (*dump_fn)(cargo);
    }
    free(cargo);
    if (verbose && (jstrm_errors(&jstrm) || jstrm_warnings(&jstrm))) {
        fprintf(stderr, "FAIL: %d errors, %zu warnings\n", jstrm_errors(&jstrm),
                jstrm_warnings(&jstrm));
    }
    return ok;
}

static bool do_one(const struct jstrm_sax *sax, new_sax_context_fn new_ctx,
                   dump_sax_context_fn dump_fn, const char *fname, size_t bufsize)
{
    bool result = false;
    static const char test_dir[] = "test/data";
    char *pathbuf=NULL;
    size_t pathbuf_sz;
    int fd;
    fd = prog_open(fname);
    if (fd < 0) {
        pathbuf_sz = sizeof(test_dir) + strlen(fname) + 1;
        pathbuf = (char*)malloc(pathbuf_sz);
        if (pathbuf != NULL) {
            if (snprintf(pathbuf, pathbuf_sz, "%s/%s", test_dir, fname) == (int)pathbuf_sz - 1) {
                fd = prog_open(pathbuf);
            }
        }
    }
    if (fd < 0) {
        fprintf(stderr, "failed to open %s\n%s\n", fname, strerror(errno));
    } else {
        result = do_fd(sax, new_ctx, dump_fn, bufsize, fd);
        prog_close(fd);
    }
    free(pathbuf);
    return result;
}

static bool do_stdin(const struct jstrm_sax *sax, new_sax_context_fn new_ctx,
                     dump_sax_context_fn dump_fn, size_t bufsize)
{
    return do_fd(sax, new_ctx, dump_fn, bufsize, 0);
}

int main(int argc, char *argv[])
{
    int opt;
    const char *sax_name = "minimal";
    size_t bufsize = 4096;
    char *endp;
    unsigned long long tmp;
    struct prog_opt st = PROG_OPT_INIT;

    prog_binary_stdio();
    while ((opt = prog_getopt(argc, argv, ":s:b:x:Pvp", &st)) != -1) {
        switch (opt) {
            case 's':
                sax_name = st.arg;
                break;
            case 'b':
                tmp = strtoul(st.arg, &endp, 0);
                if (*st.arg != 0 && *endp == 0) {
                    bufsize = tmp;
                } else {
                    fprintf(stderr,
                            "warning: unable to parse buffer size. Using default.\n");
                }
                break;
            case 'x':
                if (!parse_flags(st.arg, &parser_flags)) {
                    exit(EXIT_FAILURE);
                }
                break;
            case 'P':
                progress_counter = true;
                break;
            case 'v':
                verbose = true;
                break;
            case 'p':
                compact_output = false;
                break;
            default:
                fprintf(stderr, "Usage: %s [-s sax_parser][-b bufsize][-x flag,...] FILE...\n",
                        argv[0]);
                exit(EXIT_FAILURE);
        }
    }
    const struct sax_entry *si_end = sax_table + NELTS(sax_table);
    const struct sax_entry *si;
    opt = 0;
    for (si = sax_table; si != si_end; ++si) {
        if (strcmp(sax_name, si->name) == 0) {
            opt = 1;
            break;
        }
    }
    if (!opt) {
        opt = 0;
        fprintf(stderr, "unknown sax_parser \"%s\". Supported values are: ", sax_name);
        for (si = sax_table; si != si_end; ++si) {
            if (opt) {
                fprintf(stderr, ", ");
            } else {
                opt = 1;
            }
            fprintf(stderr, "%s", si->name);
        }
        fprintf(stderr, "\n");
        exit(EXIT_FAILURE);
    }

    bool ok = false;
    if ((argc - st.ind == 1) && (strcmp(argv[st.ind], "-") == 0)) {
        ok = do_stdin(si->sax, si->new_sax_context, si->dump_sax_context, bufsize);
    } else {
        int i;
        for (i = st.ind; i < argc; ++i) {
            if (verbose) {
                fprintf(stderr, "==== %s ====\n", argv[i]);
            }
            if (!do_one(si->sax, si->new_sax_context, si->dump_sax_context, argv[i], bufsize)) break;
        }
        ok = i == argc;
    }
    if (verbose && !ok) {
        fprintf(stderr, "EXIT_FAILURE\n");
    }
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
