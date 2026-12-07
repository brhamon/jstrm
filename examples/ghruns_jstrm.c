/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
/*
 * ghruns_jstrm: list GitHub Actions runs, filtered, using jstrm.
 *
 * Reads the JSON that `gh run list --json ...` prints (an array with one
 * object per run), collects each run into a struct run, and hands it to a
 * callback, which prints the runs that pass the filters:
 *
 *   gh run list --json conclusion,createdAt,databaseId,displayTitle,event,\
 *   headBranch,headSha,name,number,startedAt,status,updatedAt,url,\
 *   workflowDatabaseId,workflowName | ghruns_jstrm head_branch=main event=push
 *
 *   usage: ghruns_jstrm [FIELD=VALUE ...] [FILE]
 *
 * A filter names a member of struct run; a run is shown when every filter
 * matches. Without FILE, the JSON is read from standard input.
 *
 * What it shows about jstrm:
 *   - keeping parse state behind the cargo pointer: how deeply nested the
 *     parser is, and whether each open container is an array or an object,
 *     which tells the callbacks what a value is (a member of a run, or
 *     something to skip) and lets them reject input of the wrong shape
 *   - mapping keys to struct members with a table
 *   - copying strings, which jstrm only lends to the callback that receives
 *     them, when they must outlive it (as a run's members do)
 *   - stopping the parse from a callback, and saying why
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jstrm.h"

/* ------------------------------------------------------------- the record */

/* One run, with gh's field names in snake_case. Absent fields stay NULL or 0. */
struct run {
    char *conclusion;
    char *created_at;
    int64_t database_id;
    char *display_title;
    char *event;
    char *head_branch;
    char *head_sha;
    char *name;
    int64_t number;
    char *started_at;
    char *status;
    char *updated_at;
    char *url;
    int64_t workflow_database_id;
    char *workflow_name;
};

/* Where each JSON field goes in struct run. */
enum field_type { FIELD_STRING, FIELD_INT };

struct field {
    const char *json_name; /* as gh writes it */
    const char *c_name;    /* the struct member, for filters */
    enum field_type type;
    size_t offset;
};

#define STRING_FIELD(json, member) {json, #member, FIELD_STRING, offsetof(struct run, member)}
#define INT_FIELD(json, member) {json, #member, FIELD_INT, offsetof(struct run, member)}

static const struct field fields[] = {
    STRING_FIELD("conclusion", conclusion),
    STRING_FIELD("createdAt", created_at),
    INT_FIELD("databaseId", database_id),
    STRING_FIELD("displayTitle", display_title),
    STRING_FIELD("event", event),
    STRING_FIELD("headBranch", head_branch),
    STRING_FIELD("headSha", head_sha),
    STRING_FIELD("name", name),
    INT_FIELD("number", number),
    STRING_FIELD("startedAt", started_at),
    STRING_FIELD("status", status),
    STRING_FIELD("updatedAt", updated_at),
    STRING_FIELD("url", url),
    INT_FIELD("workflowDatabaseId", workflow_database_id),
    STRING_FIELD("workflowName", workflow_name),
};
#define NFIELDS (sizeof(fields) / sizeof(fields[0]))

static char **string_member(struct run *run, const struct field *f)
{
    return (char **)((char *)run + f->offset);
}

static int64_t *int_member(struct run *run, const struct field *f)
{
    return (int64_t *)((char *)run + f->offset);
}

/* Read-only access, for the filters. */
static const char *string_value(const struct run *run, const struct field *f)
{
    const char *str = *(char *const *)((const char *)run + f->offset);
    return str != NULL ? str : "";
}

static int64_t int_value(const struct run *run, const struct field *f)
{
    return *(const int64_t *)((const char *)run + f->offset);
}

/* Free a run's strings and zero it, ready for the next one. */
static void run_clear(struct run *run)
{
    for (size_t i = 0; i < NFIELDS; ++i)
        if (fields[i].type == FIELD_STRING) free(*string_member(run, &fields[i]));
    memset(run, 0, sizeof(*run));
}

/* ------------------------------------------------------------ parse state */

/* Called with each complete run; returning false stops the parse. */
typedef bool (*run_cb)(void *cargo, const struct run *run);

enum container { IN_ARRAY, IN_OBJECT };

/* The kinds of the first few levels are kept; deeper ones are only counted
 * (jstrm itself limits the depth, to 1024 by default). */
#define TRACKED_LEVELS 8

/* Everything the callbacks share, reached through jstrm's cargo pointer. */
struct state {
    int depth;                             /* open containers; 0 at the top level */
    enum container kind[TRACKED_LEVELS];   /* kind[d]: the container at depth d + 1 */
    const struct field *field;             /* set by a key in a run; NULL to skip the value */
    struct run run;                        /* the run being collected */
    run_cb on_run;
    void *on_run_cargo;
    const char *error; /* why a callback stopped the parse, or NULL */
};

/* Depth 1 is inside the top-level array; depth 2 is inside one of its
 * objects, where the run's members are. */
static bool in_run(const struct state *s)
{
    return s->depth == 2 && s->kind[1] == IN_OBJECT;
}

static bool stop(struct state *s, const char *why)
{
    s->error = why;
    return false;
}

static void enter(struct state *s, enum container kind)
{
    if (s->depth < TRACKED_LEVELS) s->kind[s->depth] = kind;
    ++s->depth;
}

/* Check where a value is, and return the run member it belongs to, or NULL
 * if it is to be skipped (an unknown key, or something nested deeper). */
static bool locate(struct state *s, const struct field **f)
{
    *f = NULL;
    if (s->depth == 0) return stop(s, "the input is not an array");
    if (s->depth == 1) return stop(s, "an array element is not an object");
    if (in_run(s)) {
        *f = s->field;
        s->field = NULL; /* each key has one value */
    }
    return true;
}

/* -------------------------------------------------------------- callbacks */

static bool on_key(void *cargo, const char *key, size_t sz)
{
    struct state *s = (struct state *)cargo;
    if (!in_run(s)) return true; /* a key deeper inside a member's value */
    s->field = NULL;
    for (size_t i = 0; i < NFIELDS; ++i) {
        if (strlen(fields[i].json_name) == sz && memcmp(fields[i].json_name, key, sz) == 0) {
            s->field = &fields[i];
            break;
        }
    }
    return true;
}

static bool on_string(void *cargo, const char *str, size_t sz)
{
    struct state *s = (struct state *)cargo;
    const struct field *f;
    if (!locate(s, &f)) return false;
    if (f == NULL || f->type != FIELD_STRING) return true; /* skipped, or the wrong type */
    /* str is only lent to us until this callback returns. Using it here,
     * such as passing it to a function, needs no copy; but the run is handed
     * over later, from on_end_object, after every member has arrived in its
     * own callback, so keep a copy */
    char *copy = (char *)malloc(sz + 1);
    if (copy == NULL) return stop(s, "out of memory");
    memcpy(copy, str, sz + 1); /* jstrm adds a NUL after the sz bytes */
    char **member = string_member(&s->run, f);
    free(*member); /* in case the key appeared twice */
    *member = copy;
    return true;
}

static bool on_int(void *cargo, int64_t value)
{
    struct state *s = (struct state *)cargo;
    const struct field *f;
    if (!locate(s, &f)) return false;
    if (f != NULL && f->type == FIELD_INT) *int_member(&s->run, f) = value;
    return true;
}

/* Values that no member of struct run takes: only their position is checked. */
static bool on_null(void *cargo)
{
    const struct field *f;
    return locate((struct state *)cargo, &f);
}

static bool on_bool(void *cargo, bool value)
{
    (void)value;
    return on_null(cargo);
}

static bool on_unsigned(void *cargo, uint64_t value)
{
    (void)value;
    return on_null(cargo);
}

static bool on_double(void *cargo, double value, int precision)
{
    (void)value;
    (void)precision;
    return on_null(cargo);
}

static bool on_start_object(void *cargo)
{
    struct state *s = (struct state *)cargo;
    if (s->depth == 0) return stop(s, "the input is not an array");
    if (s->depth == 2) s->field = NULL; /* a member's value that is an object: skip it */
    enter(s, IN_OBJECT);                /* at depth 1, a new run starts */
    return true;
}

static bool on_end_object(void *cargo)
{
    struct state *s = (struct state *)cargo;
    --s->depth;
    if (s->depth != 1) return true;
    /* a run is complete: hand it over, then clear it for the next */
    bool more = s->on_run(s->on_run_cargo, &s->run);
    run_clear(&s->run);
    return more;
}

static bool on_start_array(void *cargo)
{
    struct state *s = (struct state *)cargo;
    if (s->depth == 1) return stop(s, "an array element is not an object");
    if (s->depth == 2) s->field = NULL; /* a member's value that is an array: skip it */
    enter(s, IN_ARRAY);
    return true;
}

static bool on_end_array(void *cargo)
{
    --((struct state *)cargo)->depth;
    return true;
}

static bool on_parse_error(void *cargo, size_t ofs, size_t line, size_t col, const char *msg,
                           int err)
{
    struct state *s = (struct state *)cargo;
    (void)ofs;
    /* when one of our callbacks stopped the parse, say why */
    if (err == jstrm_err_cancel && s->error != NULL) msg = s->error;
    fprintf(stderr, "line %zu, column %zu: %s\n", line, col, msg);
    return false;
}

static const struct jstrm_sax callbacks = {
    .null_cb = on_null,
    .boolean_cb = on_bool,
    .number_int_cb = on_int,
    .number_unsigned_cb = on_unsigned,
    .number_double_cb = on_double,
    .start_object_cb = on_start_object,
    .end_object_cb = on_end_object,
    .start_array_cb = on_start_array,
    .end_array_cb = on_end_array,
    .key_cb = on_key,
    .string_cb = on_string,
    .parse_error_cb = on_parse_error,
};

/* Parse one gh run list document from f, calling on_run with each run. */
static bool read_runs(FILE *f, run_cb on_run, void *on_run_cargo)
{
    struct state s;
    memset(&s, 0, sizeof(s));
    s.on_run = on_run;
    s.on_run_cargo = on_run_cargo;

    struct jstrm parser;
    jstrm_init(&parser, &callbacks, &s, 0);
    char buf[4096];
    size_t n;
    bool ok = true;
    while (ok && (n = fread(buf, 1, sizeof(buf), f)) > 0)
        ok = jstrm_update(&parser, buf, n);
    if (ferror(f)) {
        perror("read");
        ok = false;
    }
    /* always finish: it reports a truncated input and releases the parser */
    ok = jstrm_finish(&parser) && ok;
    run_clear(&s.run); /* a run left incomplete by an error */
    return ok;
}

/* ---------------------------------------------------------------- filters */

struct filter {
    const struct field *field;
    const char *value;
};

struct filters {
    struct filter *list;
    int count;
    int seen, shown;
};

static bool matches(const struct filter *flt, const struct run *run)
{
    if (flt->field->type == FIELD_INT) {
        char text[24];
        snprintf(text, sizeof(text), "%" PRId64, int_value(run, flt->field));
        return strcmp(text, flt->value) == 0;
    }
    return strcmp(string_value(run, flt->field), flt->value) == 0;
}

/* The run_cb: show the runs that pass every filter. */
static bool show_run(void *cargo, const struct run *run)
{
    struct filters *filters = (struct filters *)cargo;
    ++filters->seen;
    for (int i = 0; i < filters->count; ++i)
        if (!matches(&filters->list[i], run)) return true;
    ++filters->shown;
    /* a run that hasn't finished has an empty conclusion: show its status */
    const char *result = run->conclusion != NULL && run->conclusion[0] != 0 ? run->conclusion
                         : run->status != NULL                              ? run->status
                                                                            : "?";
#define S(member) (run->member != NULL ? run->member : "")
    printf("%-6" PRId64 " %-10s %-18s %-16s %s  %s\n", run->number, result, S(event),
           S(head_branch), S(created_at), S(display_title));
#undef S
    return true;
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
    struct filters filters = {NULL, 0, 0, 0};
    const char *path = NULL;

    filters.list = (struct filter *)calloc((size_t)argc, sizeof(struct filter));
    if (filters.list == NULL) {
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
            fprintf(stderr, "usage: ghruns_jstrm [FIELD=VALUE ...] [FILE]\nfields:");
            for (size_t k = 0; k < NFIELDS; ++k) fprintf(stderr, " %s", fields[k].c_name);
            fputc('\n', stderr);
            free(filters.list);
            return 2;
        }
        filters.list[filters.count].field = f;
        filters.list[filters.count].value = eq + 1;
        ++filters.count;
    }

    /* binary mode for files, so Windows passes the bytes through unchanged;
     * standard input stays in text mode, which is harmless for JSON */
    FILE *in = path != NULL ? fopen(path, "rb") : stdin;
    if (in == NULL) {
        perror(path);
        free(filters.list);
        return 1;
    }
    bool ok = read_runs(in, show_run, &filters);
    if (in != stdin) fclose(in);
    fprintf(stderr, "%d of %d runs shown\n", filters.shown, filters.seen);
    free(filters.list);
    return ok ? 0 : 1;
}
