/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * ghruns_jdom: list GitHub Actions runs, filtered, using jdom.
 *
 * The same program as ghruns_jstrm.c, written with jdom's streaming parser
 * and a match: the pattern .[] hands over each run of `gh run list --json
 * ...` as a finished object as soon as its closing brace arrives. The run
 * is filtered and printed there, then detached, so only one run is in
 * memory at a time, however long the list. The output is the same as
 * ghruns_jstrm's.
 *
 *   gh run list --json conclusion,createdAt,databaseId,displayTitle,event,\
 *   headBranch,headSha,name,number,startedAt,status,updatedAt,url,\
 *   workflowDatabaseId,workflowName | ghruns_jdom head_branch=main event=push
 *
 *   usage: ghruns_jdom [FIELD=VALUE ...] [FILE]
 *
 * What it shows about jdom:
 *   - jdom_parser_match with a jq path (.[]) and JDOM_MATCH_DETACH: values
 *     delivered as they complete, in the memory of one
 *   - the match record: m->index numbers the runs, and m->key tells an
 *     object's members (which .[] also matches) from array elements
 *   - the pattern "." alongside, to check the whole document at its end
 *   - looking up object members by key; the strings stay in the document,
 *     so nothing is copied
 *   - the accessors accept NULL (a missing member) and say whether the
 *     value had the type asked for, so absent or odd fields need no
 *     special cases
 *
 * Compared with ghruns_jstrm.c: no parse state of its own and no copies;
 * jdom builds each run's small tree, which costs a little more time.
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

/* ------------------------------------------------------------ the parse */

struct state {
    const struct filter *filters;
    int nfilters;
    size_t seen, shown;
    char error[64]; /* why a callback stopped the parse, if one did */
};

static bool stop(struct state *st, const char *why)
{
    snprintf(st->error, sizeof(st->error), "%s", why);
    return false; /* jdom_parser_finish reports a cancelled parse */
}

/* The .[] match: each run, as soon as it is complete. It is detached after
 * this returns, so it is used here and not kept. */
static bool on_run(void *cargo, const struct jdom_match *m)
{
    struct state *st = (struct state *)cargo;
    /* .[] matches the members of an object as well as the elements of an
     * array; a member has a key */
    if (m->key != NULL) return stop(st, "the input is not an array");
    if (jdom_type(m->value) != JDOM_OBJECT) {
        snprintf(st->error, sizeof(st->error), "array element %zu is not an object", m->index);
        return false;
    }
    ++st->seen;
    int i = 0;
    while (i < st->nfilters && matches(&st->filters[i], m->value)) ++i;
    if (i == st->nfilters) {
        show_run(m->value);
        ++st->shown;
    }
    return true;
}

/* The "." match: the whole document, at its end (the runs are detached by
 * then). A scalar document has no elements for .[] to match. */
static bool on_document(void *cargo, const struct jdom_match *m)
{
    struct state *st = (struct state *)cargo;
    if (jdom_type(m->value) != JDOM_ARRAY) return stop(st, "the input is not an array");
    return true;
}

/* Parse one gh run list document from f, showing the runs that pass. */
static bool read_runs(FILE *f, struct state *st)
{
    struct jdom_parser parser;
    jdom_parser_init(&parser, 0);
    jdom_parser_match(&parser, ".[]", JDOM_MATCH_DETACH, on_run, st, NULL);
    jdom_parser_match(&parser, ".", 0, on_document, st, NULL);
    char buf[4096];
    size_t n;
    bool ok = true;
    while (ok && (n = fread(buf, 1, sizeof(buf), f)) > 0) ok = jdom_parser_update(&parser, buf, n);
    if (ferror(f)) {
        perror("read");
        ok = false;
    }
    /* always finish: it reports a truncated input and frees the parser */
    ok = jdom_parser_finish(&parser) && ok;
    const struct jdom_error *err = jdom_parser_error(&parser);
    if (err->code != 0) {
        /* when one of our callbacks stopped the parse, say why */
        const char *msg = err->code == jstrm_err_cancel && st->error[0] != 0 ? st->error : err->message;
        fprintf(stderr, "line %zu, column %zu: %s\n", err->line, err->col, msg);
    }
    return ok;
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
    struct state st;
    memset(&st, 0, sizeof(st));
    st.filters = filters;
    st.nfilters = nfilters;
    bool ok = read_runs(in, &st);
    if (in != stdin) fclose(in);
    fprintf(stderr, "%zu of %zu runs shown\n", st.shown, st.seen);
    free(filters);
    return ok ? 0 : 1;
}
