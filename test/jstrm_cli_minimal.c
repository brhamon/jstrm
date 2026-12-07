/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include <assert.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../compatibility.h"
#include "../jstrm.h"

struct stats {
    uint64_t nbr_null;
    uint64_t nbr_boolean;
    uint64_t nbr_number_int;
    uint64_t nbr_number_unsigned;
    uint64_t nbr_number_double;
    uint64_t nbr_start_object;
    uint64_t nbr_end_object;
    uint64_t nbr_start_array;
    uint64_t nbr_end_array;
    uint64_t nbr_key;
    uint64_t nbr_string;
};

#define MINIMAL_QUIET 1
#define MINIMAL_COMPACT 2

struct level {
    int index;
    bool is_obj;
};

struct minimal {
    struct level stack[JSTRM_DEFAULT_MAX_DEPTH + 1];
    int level;
    unsigned flags;
    struct stats stats;
};

void *new_minimal_sax_context(bool compact)
{
    struct minimal *ptr = (struct minimal *)malloc(sizeof(struct minimal));
    memset(ptr, 0, sizeof(struct minimal));
    ptr->flags = compact ? MINIMAL_COMPACT : 0;
    return ptr;
}

void dump_minimal_sax_context(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;

    printf(
        "CALL COUNTS:\n"
        "   null             %" PRIu64 "\n"
        "   boolean          %" PRIu64 "\n"
        "   number_int       %" PRIu64 "\n"
        "   number_unsigned  %" PRIu64 "\n"
        "   number_double    %" PRIu64 "\n"
        "   start_object     %" PRIu64 "\n"
        "   end_object       %" PRIu64 "\n"
        "   start_array      %" PRIu64 "\n"
        "   end_array        %" PRIu64 "\n"
        "   key              %" PRIu64 "\n"
        "   string           %" PRIu64 "\n",
        ctx->stats.nbr_null, ctx->stats.nbr_boolean, ctx->stats.nbr_number_int,
        ctx->stats.nbr_number_unsigned, ctx->stats.nbr_number_double,
        ctx->stats.nbr_start_object, ctx->stats.nbr_end_object,
        ctx->stats.nbr_start_array, ctx->stats.nbr_end_array, ctx->stats.nbr_key,
        ctx->stats.nbr_string);
}

#define INDENT 2

static bool minimal_null(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_null;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (lvl && !lvl->is_obj && lvl->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            if (lvl && !lvl->is_obj && lvl->index == 0) {
                printf("\n");
                printf("%*s", ctx->level * INDENT, "");
            } else {
                printf(" ");
            }
        }
        printf("null");
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return true;
}

static bool minimal_boolean(void *_ctx, bool val)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_boolean;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (lvl && !lvl->is_obj && lvl->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            if (lvl && !lvl->is_obj && lvl->index == 0) {
                printf("\n");
                printf("%*s", ctx->level * INDENT, "");
            } else {
                printf(" ");
            }
        }
        printf("%s", val ? "true" : "false");
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return true;
}

static bool minimal_number_int(void *_ctx, int64_t val)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_number_int;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (lvl && !lvl->is_obj && lvl->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            if (lvl && !lvl->is_obj && lvl->index == 0) {
                printf("\n");
                printf("%*s", ctx->level * INDENT, "");
            } else {
                printf(" ");
            }
        }
        printf("%" PRId64, val);
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return true;
}

static bool minimal_number_unsigned(void *_ctx, uint64_t val)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_number_unsigned;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (lvl && !lvl->is_obj && lvl->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            if (lvl && !lvl->is_obj && lvl->index == 0) {
                printf("\n");
                printf("%*s", ctx->level * INDENT, "");
            } else {
                printf(" ");
            }
        }
        printf("%" PRIu64, val);
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return true;
}

static bool minimal_number_double(void *_ctx, double val, int prec)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_number_double;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (lvl && !lvl->is_obj && lvl->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            if (lvl && !lvl->is_obj && lvl->index == 0) {
                printf("%*s", ctx->level * INDENT, "");
            } else {
                printf(" ");
            }
        }
        if (isnan(val)) {
            printf("NaN");
        } else if (isinf(val)) {
            printf(val < 0 ? "-Infinity" : "Infinity");
        } else {
            printf("%.*g", prec + 1, val);
        }
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return true;
}

static bool minimal_start_object(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->stack + ctx->level;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    int level = ctx->level++;
    lvl->is_obj = true;
    ++ctx->stats.nbr_start_object;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (parent && !parent->is_obj && parent->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            printf("\n");
            printf("%*s", level * INDENT, "");
        }
        printf("{");
    }
    return true;
}

static bool minimal_end_object(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->stack + --ctx->level;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_end_object;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            printf("\n");
            printf("%*s", ctx->level * INDENT, "");
        }
        printf("}");
    }
    // bump the index of our parent
    if (parent) {
        ++parent->index;
    }
    memset(lvl, 0, sizeof(struct level));
    return true;
}

static bool minimal_start_array(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    int level = ctx->level++;
    ++ctx->stats.nbr_start_array;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if (parent && !parent->is_obj && parent->index) {
            printf(",");
        }
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            printf("\n");
            printf("%*s", level * INDENT, "");
        }
        printf("[");
    }
    return true;
}

static bool minimal_end_array(void *_ctx)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->stack + --ctx->level;
    struct level *parent = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_end_array;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        if ((ctx->flags & MINIMAL_COMPACT) == 0) {
            printf("\n");
            printf("%*s", ctx->level * INDENT, "");
        }
        printf("]");
    }
    // bump the index of our parent
    if (parent) {
        ++parent->index;
    }
    memset(lvl, 0, sizeof(struct level));
    return true;
}

static bool minimal_key(void *_ctx, const char *name, size_t sz)
{
    bool ok = true;
    struct minimal *ctx = (struct minimal *)_ctx;
    /* we are never going to get a key call without a prior start object call */
    assert(ctx->level != 0);
    struct level *lvl = ctx->stack + ctx->level - 1;

    ++ctx->stats.nbr_key;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        size_t p_esc_sz;
        char *p_esc = jstrm_utf8_to_json_string(name, sz, &p_esc_sz);
        ok = p_esc != NULL;
        if (ok) {
            if (lvl->index) {
                printf(",");
            }
            if ((ctx->flags & MINIMAL_COMPACT) == 0) {
                printf("\n");
                printf("%*s", ctx->level * INDENT, "");
            }
            printf("\"%.*s\":", (int)p_esc_sz, p_esc);
        }
        jstrm_free(p_esc);
    }
    return ok;
}

static bool minimal_string(void *_ctx, const char *str, size_t sz)
{
    bool ok = true;
    struct minimal *ctx = (struct minimal *)_ctx;
    struct level *lvl = ctx->level ? ctx->stack + ctx->level - 1 : NULL;

    ++ctx->stats.nbr_string;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        size_t p_esc_sz;
        char *p_esc = jstrm_utf8_to_json_string(str, sz, &p_esc_sz);
        ok = p_esc != NULL;
        if (ok) {
            if (lvl && !lvl->is_obj && lvl->index) {
                printf(",");
            }
            if ((ctx->flags & MINIMAL_COMPACT) == 0) {
                if (lvl && !lvl->is_obj && lvl->index == 0) {
                    printf("\n");
                    printf("%*s", ctx->level * INDENT, "");
                } else {
                    printf(" ");
                }
            }
            printf("\"%.*s\"", (int)p_esc_sz, p_esc);
            jstrm_free(p_esc);
        }
    }
    // bump the index of our lvl
    if (lvl) {
        ++lvl->index;
    }
    return ok;
}

static bool minimal_parse_error(void *_ctx JSTRM_UNUSED, size_t ofs,
                                size_t line_nbr, size_t col_nbr, const char *msg, int err)
{
    fprintf(stderr, "err %d: ofs=%zu l=%zu c=%zu %s\n", err, ofs, line_nbr, col_nbr, msg);
    return true;
}

/* one document per line of output */
static bool minimal_end_document(void *_ctx, bool complete)
{
    struct minimal *ctx = (struct minimal *)_ctx;
    if ((ctx->flags & MINIMAL_QUIET) == 0) {
        printf(complete ? "\n" : " (abandoned)\n");
    }
    /* an abandoned document leaves its open containers behind; forget them */
    memset(ctx->stack, 0, sizeof(ctx->stack[0]) * (size_t)ctx->level);
    ctx->level = 0;
    return true;
}

struct jstrm_sax minimal_sax = {minimal_null,          minimal_boolean,
                               minimal_number_int,    minimal_number_unsigned,
                               minimal_number_double, minimal_start_object,
                               minimal_end_object,    minimal_start_array,
                               minimal_end_array,     minimal_key,
                               minimal_string,        minimal_parse_error,
                               minimal_end_document};
