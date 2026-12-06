/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include "jstrm.h"
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>

static bool my_null(void *cargo __attribute__((unused)))
{
    printf("cb: null\n");
    return true;
}

static bool my_boolean(void *cargo __attribute__((unused)), bool val)
{
    printf("cb: %s\n", val ? "true" : "false");
    return true;
}

static bool my_number_int(void *cargo __attribute__((unused)), int64_t val)
{
    printf("cb: (int)%" PRId64 "\n", val);
    return true;
}

static bool my_number_unsigned(void *cargo __attribute__((unused)), uint64_t val)
{
    printf("cb: (unsigned)%" PRIu64 "\n", val);
    return true;
}

static bool my_number_double(void *cargo __attribute__((unused)), double val,
                             int precision)
{
    printf("cb: (double)%.*g\n", precision > 0 ? precision : 1, val);
    return true;
}

static bool my_start_object(void *cargo __attribute__((unused)))
{
    printf("cb: {\n");
    return true;
}

static bool my_end_object(void *cargo __attribute__((unused)))
{
    printf("cb: }\n");
    return true;
}

static bool my_start_array(void *cargo __attribute__((unused)))
{
    printf("cb: [\n");
    return true;
}

static bool my_end_array(void *cargo __attribute__((unused)))
{
    printf("cb: ]\n");
    return true;
}

/* strings are borrowed: valid only until the callback returns */
static bool my_key(void *cargo __attribute__((unused)), const char *name, size_t sz)
{
    printf("cb: key=\"%.*s\"\n", (int)sz, name);
    return true;
}

static bool my_string(void *cargo __attribute__((unused)), const char *str, size_t sz)
{
    printf("cb: string=\"%.*s\"\n", (int)sz, str);
    return true;
}

static bool my_parse_error(void *cargo __attribute__((unused)),
                           size_t ofs,
                           size_t line_nbr,
                           size_t col_nbr,
                           const char *msg,
                           int err)
{
    fprintf(stderr, "err %d: ofs=%zu l=%zu c=%zu %s\n", err, ofs, line_nbr, col_nbr, msg);
    return true;
}

static const struct jstrm_sax my_sax = {
    my_null,
    my_boolean,
    my_number_int,
    my_number_unsigned,
    my_number_double,
    my_start_object,
    my_end_object,
    my_start_array,
    my_end_array,
    my_key,
    my_string,
    my_parse_error,
    NULL /* end_document_cb: not needed for a single document */
};

static bool do_one(const char *fname)
{
    int fd;
    char buf[8];
    ssize_t nbr_of_bytes;
    fd = open(fname, O_EXCL | O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "failed to open %s\n%s\n", fname, strerror(errno));
        return false;
    }
    struct jstrm jstrm;
    bool ok = true;
    jstrm_init(&jstrm, &my_sax, NULL, 0);
    /* a tiny buffer, to show that input may be split anywhere */
    while (ok && (nbr_of_bytes = read(fd, buf, sizeof(buf))) != 0) {
        if (nbr_of_bytes < 0) {
            fprintf(stderr, "error reading %s\n%s\n", fname, strerror(errno));
            ok = false;
            break;
        }
        ok = jstrm_update(&jstrm, buf, (size_t)nbr_of_bytes);
    }
    close(fd);
    /* always call jstrm_finish: it releases the parser's resources */
    ok = jstrm_finish(&jstrm) && ok;
    if (!ok || jstrm_warnings(&jstrm)) {
        fprintf(stderr, "%s: %s, %d errors, %d warnings\n", fname, ok ? "OK" : "FAIL",
                jstrm_errors(&jstrm), jstrm_warnings(&jstrm));
    }
    return ok;
}

int main(int argc, char *argv[])
{
    int i;
    bool ok = true;
    for (i = 1; i < argc; ++i) {
        ok = do_one(argv[i]) && ok;
    }
    return ok ? 0 : 1;
}