/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * ghruns_jdom: list GitHub Actions runs, filtered, using jdom.
 *
 * The same program as ghruns_jstrm.c, written with the DOM instead of
 * callbacks: read all of `gh run list --json ...` into memory, parse it into
 * a document, walk the array of runs, and print the runs that pass the
 * filters. The output is the same as ghruns_jstrm's.
 *
 *   gh run list --json conclusion,createdAt,databaseId,displayTitle,event,\
 *   headBranch,headSha,name,number,startedAt,status,updatedAt,url,\
 *   workflowDatabaseId,workflowName | ghruns_jdom head_branch=main event=push
 *
 *   usage: ghruns_jdom [FIELD=VALUE ...] [FILE]
 *
 * What it shows about jdom:
 *   - parsing a whole buffer with jdom_parse, and reporting where it failed
 *   - checking a value's type, and walking an array with begin/end pointers
 *   - looking up object members by key; the strings stay in the document,
 *     so nothing is copied
 *   - the accessors accept NULL (a missing member) and say whether the
 *     value had the type asked for, so absent or odd fields need no
 *     special cases
 *   - one jdom_doc_free releases the whole tree
 *
 * Compared with ghruns_jstrm.c: no parse state and no copies, but the whole
 * input and its tree are in memory at once.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jdom.h"

/* ----------------------------------------------------------------- fields */

/* The fields a filter may name: gh's key, and its name in snake_case (as the
 * members of struct run in ghruns_jstrm.c, so both programs take the same
 * filters). */
enum field_type { FIELD_STRING, FIELD_INT };

struct field {
    const char *json_name;
    const char *c_name;
    enum field_type type;
};

static const struct field fields[] = {
    {"conclusion", "conclusion", FIELD_STRING},
    {"createdAt", "created_at", FIELD_STRING},
    {"databaseId", "database_id", FIELD_INT},
    {"displayTitle", "display_title", FIELD_STRING},
    {"event", "event", FIELD_STRING},
    {"headBranch", "head_branch", FIELD_STRING},
    {"headSha", "head_sha", FIELD_STRING},
    {"name", "name", FIELD_STRING},
    {"number", "number", FIELD_INT},
    {"startedAt", "started_at", FIELD_STRING},
    {"status", "status", FIELD_STRING},
    {"updatedAt", "updated_at", FIELD_STRING},
    {"url", "url", FIELD_STRING},
    {"workflowDatabaseId", "workflow_database_id", FIELD_INT},
    {"workflowName", "workflow_name", FIELD_STRING},
};
#define NFIELDS (sizeof(fields) / sizeof(fields[0]))

/* ------------------------------------------------------ reading the input */

/* Member values of a run object. jdom_object_get returns NULL for a missing
 * key, and the accessors accept NULL, so these need no checks of their own. */
static const char *member_string(const struct jdom_value *run, const char *key)
{
    const char *str = jdom_get_string(jdom_object_get(run, key), NULL);
    return str != NULL ? str : ""; /* missing, null, or not a string */
}

static int64_t member_int(const struct jdom_value *run, const char *key)
{
    int64_t value = 0;
    jdom_get_int64(jdom_object_get(run, key), &value); /* leaves 0 if it isn't an integer */
    return value;
}

/* ---------------------------------------------------------------- filters */

struct filter {
    const struct field *field;
    const char *value;
};

static bool matches(const struct filter *flt, const struct jdom_value *run)
{
    if (flt->field->type == FIELD_INT) {
        char text[24];
        snprintf(text, sizeof(text), "%" PRId64, member_int(run, flt->field->json_name));
        return strcmp(text, flt->value) == 0;
    }
    return strcmp(member_string(run, flt->field->json_name), flt->value) == 0;
}

static void show_run(const struct jdom_value *run)
{
    /* a run that hasn't finished has an empty conclusion: show its status */
    const char *result = member_string(run, "conclusion");
    if (result[0] == 0) result = member_string(run, "status");
    if (result[0] == 0) result = "?";
    printf("%-6" PRId64 " %-10s %-18s %-16s %s  %s\n", member_int(run, "number"), result,
           member_string(run, "event"), member_string(run, "headBranch"),
           member_string(run, "createdAt"), member_string(run, "displayTitle"));
}

/* Walk the array of runs, showing those that pass every filter. */
static bool show_runs(const struct jdom_value *root, const struct filter *filters, int nfilters)
{
    if (jdom_type(root) != JDOM_ARRAY) {
        fputs("the input is not an array\n", stderr);
        return false;
    }
    size_t seen = 0, shown = 0;
    bool ok = true;
    for (const struct jdom_value *run = jdom_array_begin(root); run != jdom_array_end(root); ++run) {
        if (jdom_type(run) != JDOM_OBJECT) {
            fprintf(stderr, "array element %zu is not an object\n", seen);
            ok = false;
            break;
        }
        ++seen;
        int i = 0;
        while (i < nfilters && matches(&filters[i], run)) ++i;
        if (i == nfilters) {
            show_run(run);
            ++shown;
        }
    }
    fprintf(stderr, "%zu of %zu runs shown\n", shown, seen);
    return ok;
}

/* Read all of f into a buffer the caller frees; NULL on error. */
static char *read_all(FILE *f, size_t *len)
{
    size_t cap = 65536, n = 0;
    char *buf = (char *)malloc(cap);
    while (buf != NULL) {
        n += fread(buf + n, 1, cap - n, f);
        if (n < cap) break; /* end of input, or an error */
        char *bigger = cap <= SIZE_MAX / 2 ? (char *)realloc(buf, cap * 2) : NULL;
        if (bigger == NULL) {
            free(buf);
            buf = NULL;
            break;
        }
        buf = bigger;
        cap *= 2;
    }
    if (buf == NULL) {
        fputs("out of memory\n", stderr);
        return NULL;
    }
    if (ferror(f)) {
        perror("read");
        free(buf);
        return NULL;
    }
    *len = n;
    return buf;
}

static const struct field *find_field(const char *name, size_t len)
{
    for (size_t i = 0; i < NFIELDS; ++i)
        if (strlen(fields[i].c_name) == len && strncmp(fields[i].c_name, name, len) == 0)
            return &fields[i];
    return NULL;
}

int main(int argc, char *argv[])
{
    struct filter *filters = (struct filter *)calloc((size_t)argc, sizeof(struct filter));
    int nfilters = 0;
    const char *path = NULL;
    if (filters == NULL) {
        fputs("out of memory\n", stderr);
        return 1;
    }
    for (int i = 1; i < argc; ++i) {
        const char *eq = strchr(argv[i], '=');
        if (eq == NULL && path == NULL) {
            path = argv[i];
            continue;
        }
        const struct field *f = eq != NULL ? find_field(argv[i], (size_t)(eq - argv[i])) : NULL;
        if (f == NULL) {
            fprintf(stderr, "usage: ghruns_jdom [FIELD=VALUE ...] [FILE]\nfields:");
            for (size_t k = 0; k < NFIELDS; ++k) fprintf(stderr, " %s", fields[k].c_name);
            fputc('\n', stderr);
            free(filters);
            return 2;
        }
        filters[nfilters].field = f;
        filters[nfilters].value = eq + 1;
        ++nfilters;
    }

    /* binary mode for files, so Windows passes the bytes through unchanged;
     * standard input stays in text mode, which is harmless for JSON */
    FILE *in = path != NULL ? fopen(path, "rb") : stdin;
    if (in == NULL) {
        perror(path);
        free(filters);
        return 1;
    }
    size_t len = 0;
    char *text = read_all(in, &len);
    if (in != stdin) fclose(in);
    if (text == NULL) {
        free(filters);
        return 1;
    }

    /* the document keeps its own copy of everything, so the text can go */
    struct jdom_error err;
    struct jdom_doc *doc = jdom_parse(text, len, 0, &err);
    free(text);
    if (doc == NULL) {
        fprintf(stderr, "line %zu, column %zu: %s\n", err.line, err.col, err.message);
        free(filters);
        return 1;
    }

    bool ok = show_runs(jdom_root(doc), filters, nfilters);
    jdom_doc_free(doc); /* the whole tree, with every string in it */
    free(filters);
    return ok ? 0 : 1;
}
