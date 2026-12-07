/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../compatibility.h"
#include "../jstrm.h"

struct heap_string {
    size_t sz;
    char *ptr;
};

struct heap_string_elem {
    struct heap_string s;
    struct heap_string_elem *next;
};

struct level {
    /*
     * blob is only used when the level is an object.
     * It holds the name from the most recent jstrm_key_cb call.
     */
    struct heap_string blob;
    bool is_obj;    // true: object, false: array
    /*
     * In arrays, index is the _current_ element index.
     * In objects, it holds the number of properties previously seen.
     */
    int index;
};

/*
 * Each filter provides matching pattern segments, one per level.
 * Filters begin matching at level CHANLEV+1
 */
struct filter {
    size_t len;
    const struct level *segments;
};

#define MAX_FILTERS 3
#define TS_BUF_SZ 32 /* room for any uintmax_t seconds plus 3 millisecond digits */

/*
 * The state object for this SAX-style parser. The current channel name is
 * stored here
 */
struct flatten_sax_state {
    struct level stack[JSTRM_DEFAULT_MAX_DEPTH + 1];
    int level;
    int nbr_of_filters;
    struct filter filters[MAX_FILTERS];
    struct heap_string channel;
    struct heap_string_elem *waitlist_front;
    struct heap_string_elem **waitlist_back_ptr;
};

#define NELTS(x) (sizeof(x) / sizeof(x[0]))

/*
 * Our schema dictates that "channel" appear at ctx->level == CHANLEV
 */
#define CHANLEV 2

/*
 * Filter expressions: metrics matching these are discarded.
 *
 * We start filtering at CHANLEV, so the [0] element in these filters is applied
 * to ctx->level == CHANLEV, and [1] is applied to CHANLEV+1, etc.
 *
 * An array wildcard at level 3 matches any array index.
 */

static const struct level byqueuetime_segment[] = {
    {{sizeof("byqueuetime") - 1, "byqueuetime"}, true, 0},
    {{0, NULL}, false, -1},
    {{sizeof("time") - 1, "time"}, true, 0},
};

static const struct level bysize_segment[] = {
    {{sizeof("bysize") - 1, "bysize"}, true, 0},
    {{0, NULL}, false, -1},
    {{sizeof("size") - 1, "size"}, true, 0},
};

static bool flatten_start_array(void *_ctx)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    ctx->level++;
    return true;
}

static bool flatten_end_array(void *_ctx)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    struct level *lvl = ctx->stack + --ctx->level;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    if (parent && !parent->is_obj) {
        ++parent->index;
    }
    free(lvl->blob.ptr);
    memset(lvl, 0, sizeof(struct level));
    return true;
}

static bool flatten_start_object(void *_ctx)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    struct level *lvl = ctx->stack + ctx->level++;
    lvl->is_obj = true;
    return true;
}

static bool flatten_end_object(void *_ctx)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    bool is_chanlev = ctx->level == CHANLEV;
    struct level *lvl = ctx->stack + --ctx->level;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    if (parent && !parent->is_obj) {
        ++parent->index;
    }
    free(lvl->blob.ptr);
    assert(lvl->is_obj);
    if (is_chanlev) {
        /*
         * A channel object is done. Walk the waitlist, and write out the results.
         */
        char ts_buf[TS_BUF_SZ];
        struct timespec ts;
        timespec_get(&ts, TIME_UTC); /* C11 */
        snprintf(ts_buf, sizeof(ts_buf), "%ju%03ju", (uintmax_t)ts.tv_sec,
                 (uintmax_t)ts.tv_nsec / 1000000);

        struct heap_string_elem *elem, *prev=NULL;
        for (elem = ctx->waitlist_front; elem != NULL; elem = elem->next) {
            free(prev);
            printf("{\"ts\":%s,\"metric-name\":\"%.*s%.*s", ts_buf, (int)ctx->channel.sz, ctx->channel.ptr,
                    (int)elem->s.sz, elem->s.ptr);
            free(elem->s.ptr);
            prev = elem;
        }
        free(prev);
        ctx->waitlist_front = NULL;
        ctx->waitlist_back_ptr = &ctx->waitlist_front;

        free(ctx->channel.ptr);
        ctx->channel.ptr = NULL;
        ctx->channel.sz = 0;
    }
    memset(lvl, 0, sizeof(struct level));
    return true;
}

/*
 * jstrm strings are borrowed for the duration of a callback; make an owned copy.
 */
static char *copy_bytes(const char *s, size_t sz)
{
    char *p = (char *)malloc(sz + 1);
    if (p != NULL) {
        memcpy(p, s, sz);
        p[sz] = 0;
    }
    return p;
}

static bool flatten_key(void *_ctx, const char *name, size_t sz)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    /* we are never going to get a key call without a prior start object call */
    struct level *lvl = ctx->stack + ctx->level - 1;
    if (!lvl->is_obj) {
        return false;
    }
    free(lvl->blob.ptr);
    lvl->blob.ptr = copy_bytes(name, sz);
    lvl->blob.sz = sz;
    return lvl->blob.ptr != NULL;
}

static bool flatten_string(void *_ctx, const char *str, size_t sz)
{
    bool result = false;
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    if (ctx->level == 0) {
        goto done;
    }
    struct level *lvl = ctx->stack + ctx->level - 1;
    if (!lvl->is_obj) {
        // our schema forbids strings inside arrays
        goto done;
    }
    // the only key with a string value of interest to us is "channel" at CHANLEV
    if (ctx->level == CHANLEV && lvl->blob.sz == 7 &&
        strncmp("channel", lvl->blob.ptr, lvl->blob.sz) == 0) {
        assert(ctx->channel.ptr == NULL);
        ctx->channel.ptr = copy_bytes(str, sz);
        if (ctx->channel.ptr == NULL) {
            goto done;
        }
        ctx->channel.sz = sz;
    }
    result = true;
done:
    return result;
}

static bool filter_match(void *_ctx)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    if (ctx->level < CHANLEV || ctx->nbr_of_filters == 0) return false;

    int i;
    const struct filter *f = ctx->filters;
    // iterate through the filters
    for (i = 0; i < ctx->nbr_of_filters; ++i, ++f) {
        // Do we have enough data to evaluate?
        if ((size_t)ctx->level >= (f->len + CHANLEV - 1)) {
            const struct level *t_lvl = ctx->stack + CHANLEV - 1;
            const struct level *seg_end = f->segments + f->len;
            const struct level *seg;
            // Iterate through the segments, comparing each with levels on our ctx stack
            for (seg = f->segments; seg != seg_end; ++seg, ++t_lvl) {
                bool ok_so_far = seg->is_obj == t_lvl->is_obj;
                if (ok_so_far) {
                    if (seg->is_obj) {
                        // For objects, compare the match expression with the key segment
                        assert(seg->blob.ptr != NULL);
                        ok_so_far = seg->blob.sz == t_lvl->blob.sz;
                        if (ok_so_far) {
                            ok_so_far = strncmp(seg->blob.ptr, t_lvl->blob.ptr,
                                                seg->blob.sz) == 0;
                        }
                    } else {
                        // For arrays, compare the array index. -1 is a wildcard
                        ok_so_far = seg->index == -1 || seg->index == t_lvl->index;
                    }
                }
                // this segment did not match
                if (!ok_so_far) break;
            }
            // all segments matched
            if (seg == seg_end) return true;
        }
    }
    return false;
}

static void emit(struct flatten_sax_state *ctx, const char *val)
{
    struct level *lvl_end = ctx->stack + ctx->level;
    struct level *lvl;
    size_t sz = 1;
    char *buf, *p;
    if (ctx->level < 1) return;
    for (lvl = ctx->stack + 1; lvl != lvl_end; ++lvl) {
        if (lvl->is_obj) {
            sz += lvl->blob.sz + 1;
        } else {
            sz += (size_t)snprintf(NULL, 0, ".%d", (int)lvl->index);
        }
    }
    p = buf = (char *)malloc(sz);
    if (buf == NULL) {
        assert(false);
        return;
    }
    for (lvl = ctx->stack + 1; lvl != lvl_end; ++lvl) {
        if (lvl->is_obj) {
            p += snprintf(p, buf + sz - p, ".%.*s", (int)lvl->blob.sz, lvl->blob.ptr);
        } else {
            p += snprintf(p, buf + sz - p, ".%d", lvl->index);
        }
    }

#define XX_FMT_STR "%s\",\"value\":%s}\n"
    int l = snprintf(NULL, 0, XX_FMT_STR, buf, val);
    assert(l > 0);
    struct heap_string_elem *elem = (struct heap_string_elem *)malloc(
            sizeof(struct heap_string_elem));
    if (elem) {
        elem->next = NULL;
        elem->s.sz = (size_t)(l + 1);
        elem->s.ptr = (char *)malloc(elem->s.sz);
        if (elem->s.ptr) {
            snprintf(elem->s.ptr, elem->s.sz, XX_FMT_STR, buf, val);
            if (ctx->waitlist_back_ptr) {
                *ctx->waitlist_back_ptr = elem;
            }
            ctx->waitlist_back_ptr = &elem->next;
        } else {
            assert(false);
        }
    } else {
        assert(false);
    }
    free(buf);
#undef XX_FMT_STR
}

static bool handle_scalar_cstr(struct flatten_sax_state *ctx, const char *val)
{
    if (!filter_match(ctx)) {
        emit(ctx, val);
        // bump the index of our parent, if it is an array
        if (ctx->level) {
            struct level *parent = ctx->stack + ctx->level - 1;
            if (!parent->is_obj) {
                ++parent->index;
            }
        }
    }
    return true;
}

static bool flatten_number_int(void *_ctx, int64_t val)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    char buf[24];
    snprintf(buf, sizeof(buf), "%" PRId64, val);
    handle_scalar_cstr(ctx, buf);
    return true;
}

static bool flatten_number_unsigned(void *_ctx, uint64_t val)
{
    struct flatten_sax_state *ctx = (struct flatten_sax_state *)_ctx;
    char buf[24];
    snprintf(buf, sizeof(buf), "%" PRIu64, val);
    handle_scalar_cstr(ctx, buf);
    return true;
}

static bool flatten_number_double(void *_ctx JSTRM_UNUSED,
                                  double val JSTRM_UNUSED,
                                  int prec JSTRM_UNUSED)
{
    return false;
}

static bool flatten_null(void *_ctx JSTRM_UNUSED) { return false; }

static bool flatten_boolean(void *_ctx JSTRM_UNUSED,
                            bool val JSTRM_UNUSED)
{
    return false;
}
static bool flatten_parse_error(void *_ctx JSTRM_UNUSED, size_t ofs,
                                size_t line_nbr, size_t col_nbr, const char *msg, int err)
{
    /*
     * If the parser fails, we'll stop getting callbacks.
     * If we hold any resources, release them now.
     */
    fprintf(stderr, "err %d: ofs=%zu l=%zu c=%zu %s\n", err, ofs, line_nbr, col_nbr, msg);
    return true;
}

struct jstrm_sax flatten_sax = {flatten_null,          flatten_boolean,
                               flatten_number_int,    flatten_number_unsigned,
                               flatten_number_double, flatten_start_object,
                               flatten_end_object,    flatten_start_array,
                               flatten_end_array,     flatten_key,
                               flatten_string,        flatten_parse_error,
                               NULL};

void *new_flatten_sax_context(bool compact)
{
    struct flatten_sax_state *ctx =
        (struct flatten_sax_state *)malloc(sizeof(struct flatten_sax_state));
    memset(ctx, 0, sizeof(struct flatten_sax_state));
    ctx->filters[0].segments = byqueuetime_segment;
    ctx->filters[0].len = NELTS(byqueuetime_segment);
    ctx->filters[1].segments = bysize_segment;
    ctx->filters[1].len = NELTS(bysize_segment);
    ctx->nbr_of_filters = compact ? 2 : 0;
    ctx->waitlist_back_ptr = &ctx->waitlist_front;
    return ctx;
}
