/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include "jstrm.h"
#include <stdio.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>


static bool my_null(void *cargo)
{
    (void)cargo; /* unused */
    printf("cb: null\n");
    return true;
}

static bool my_boolean(void *cargo, bool val)
{
    (void)cargo; /* unused */
    printf("cb: %s\n", val ? "true" : "false");
    return true;
}

static bool my_number_int(void *cargo, int64_t val)
{
    (void)cargo; /* unused */
    printf("cb: (int)%" PRId64 "\n", val);
    return true;
}

static bool my_number_unsigned(void *cargo, uint64_t val)
{
    (void)cargo; /* unused */
    printf("cb: (unsigned)%" PRIu64 "\n", val);
    return true;
}

static bool my_number_double(void *cargo, double val,
                             int precision)
{
    (void)cargo; /* unused */
    printf("cb: (double)%.*g\n", precision > 0 ? precision : 1, val);
    return true;
}

static bool my_start_object(void *cargo)
{
    (void)cargo; /* unused */
    printf("cb: {\n");
    return true;
}

static bool my_end_object(void *cargo)
{
    (void)cargo; /* unused */
    printf("cb: }\n");
    return true;
}

static bool my_start_array(void *cargo)
{
    (void)cargo; /* unused */
    printf("cb: [\n");
    return true;
}

static bool my_end_array(void *cargo)
{
    (void)cargo; /* unused */
    printf("cb: ]\n");
    return true;
}

/* strings are borrowed: valid only until the callback returns */
static bool my_key(void *cargo, const char *name, size_t sz)
{
    (void)cargo; /* unused */
    printf("cb: key=\"%.*s\"\n", (int)sz, name);
    return true;
}

static bool my_string(void *cargo, const char *str, size_t sz)
{
    (void)cargo; /* unused */
    printf("cb: string=\"%.*s\"\n", (int)sz, str);
    return true;
}

static bool my_parse_error(void *cargo,
                           size_t ofs,
                           size_t line_nbr,
                           size_t col_nbr,
                           const char *msg,
                           int err)
{
    (void)cargo; /* unused */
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
    char buf[8];
    size_t nbr_of_bytes;
    /* binary mode: on Windows, text mode would alter the input */
    FILE *f = fopen(fname, "rb");
    if (f == NULL) {
        perror(fname);
        return false;
    }
    struct jstrm jstrm;
    bool ok = true;
    jstrm_init(&jstrm, &my_sax, NULL, 0);
    /* a tiny buffer, to show that input may be split anywhere */
    while (ok && (nbr_of_bytes = fread(buf, 1, sizeof(buf), f)) != 0) {
        ok = jstrm_update(&jstrm, buf, nbr_of_bytes);
    }
    if (ferror(f)) {
        perror(fname);
        ok = false;
    }
    fclose(f);
    /* always call jstrm_finish: it releases the parser's resources */
    ok = jstrm_finish(&jstrm) && ok;
    if (!ok || jstrm_warnings(&jstrm)) {
        fprintf(stderr, "%s: %s, %d errors, %zu warnings\n", fname, ok ? "OK" : "FAIL",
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
