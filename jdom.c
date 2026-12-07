/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include "jdom.h"
#include "jdom_impl.h"
#include "compatibility.h"

#include <assert.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jdom_alloc.h"

/*
 * jdom_value.tag:
 *   bits 0-3   type (enum jdom_type)
 *   bits 4-8   doubles: precision (0-17)
 *   bit 9      a null that a clone put in place of a container
 *   bits 10-13 for such a null, the type it replaced
 *   bit 14     objects: lookups return the first occurrence of a key
 *   bits 15-20 containers: log2 of the capacity (0 = exactly len)
 */
#define TAG_TYPE_MASK 0xfu
#define TAG_PREC_SHIFT 4
#define TAG_PREC_MASK 0x1fu
#define TAG_TRUNCATED (1u << 9)
#define TAG_REPLACED_SHIFT 10
#define TAG_LOOKUP_FIRST (1u << 14)
#define TAG_CAP_SHIFT 15
#define TAG_CAP_MASK 0x3fu
#define TAG_CAP_MAX_LOG2 31 /* (larger containers are exactly sized) */

/* a double's precision field when none was recorded (jdom_set_double) */
#define PREC_NONE 31u

#define TYPE(v) ((enum jdom_type)((v)->tag & TAG_TYPE_MASK))

/* jdom_doc.kind */
enum { DOC_BORROWED, DOC_OWNED, DOC_CLONE };

/* jdom_frame.action: what to do with an object's next value */
enum { ACT_APPEND, ACT_REPLACE, ACT_DROP };

/* objects with more members than this get a hash index while duplicates are checked */
#define LINEAR_KEY_SCAN 16

/* ------------------------------------------------------------------- arena */

#define ARENA_MIN_BLOCK (64u * 1024)
#define ARENA_MAX_BLOCK (16u * 1024 * 1024)

/* MSVC's C headers have no max_align_t (only C++ gets it); clang-cl's do */
#if defined(_MSC_VER) && !defined(__clang__)
typedef union {
    long long ll;
    long double ld;
    void *p;
    void (*fp)(void);
} jdom_max_align_t;
#else
typedef max_align_t jdom_max_align_t;
#endif

struct jdom_arena_block {
    struct jdom_arena_block *next;
    size_t cap;
    size_t used;
    jdom_max_align_t data[]; /* cap bytes */
};

static void arena_init(struct jdom_arena *a) { memset(a, 0, sizeof(*a)); }

static void arena_free_list(struct jdom_arena_block *b)
{
    while (b != NULL) {
        struct jdom_arena_block *next = b->next;
        JDOM_FREE(b);
        b = next;
    }
}

static void arena_fini(struct jdom_arena *a)
{
    arena_free_list(a->head);
    arena_free_list(a->spare);
    arena_init(a);
}

/* make the arena empty, keeping its blocks for reuse */
static void arena_reset(struct jdom_arena *a)
{
    while (a->head != NULL) {
        struct jdom_arena_block *b = a->head;
        a->head = b->next;
        b->used = 0;
        b->next = a->spare;
        a->spare = b;
    }
}

/* Undo every allocation since the arena was at (head, used): the blocks
 * added since go back to the spare list (detached values, rev 6). */
static void arena_rewind(struct jdom_arena *a, struct jdom_arena_block *head, size_t used)
{
    while (a->head != head) {
        struct jdom_arena_block *b = a->head;
        a->head = b->next;
        b->used = 0;
        b->next = a->spare;
        a->spare = b;
    }
    if (head != NULL) head->used = used;
}

/* bytes in use and bytes held by the blocks in use */
static void arena_usage(const struct jdom_arena *a, size_t *used, size_t *cap)
{
    *used = *cap = 0;
    for (const struct jdom_arena_block *b = a->head; b != NULL; b = b->next) {
        *used += b->used;
        *cap += b->cap;
    }
}

/* size bytes aligned to align (a power of two, at most alignof(jdom_max_align_t)); NULL if out of memory */
static void *arena_alloc(struct jdom_arena *a, size_t size, size_t align)
{
    struct jdom_arena_block *b = a->head;
    if (b != NULL) {
        size_t ofs = (b->used + align - 1) & ~(align - 1);
        if (ofs <= b->cap && size <= b->cap - ofs) {
            b->used = ofs + size;
            return (char *)b->data + ofs;
        }
    }
    /* a new block: reuse a spare one if it is big enough */
    struct jdom_arena_block **sp = &a->spare;
    while (*sp != NULL && (*sp)->cap < size) {
        sp = &(*sp)->next;
    }
    if (*sp != NULL) {
        b = *sp;
        *sp = b->next;
    } else {
        size_t cap = a->bytes < ARENA_MIN_BLOCK ? ARENA_MIN_BLOCK : a->bytes;
        if (cap > ARENA_MAX_BLOCK) cap = ARENA_MAX_BLOCK;
        if (cap < size) cap = size;
        if (cap > SIZE_MAX - sizeof(struct jdom_arena_block)) return NULL;
        b = (struct jdom_arena_block *)JDOM_MALLOC(sizeof(struct jdom_arena_block) + cap);
        if (b == NULL) return NULL;
        b->cap = cap;
        a->bytes += cap;
    }
    b->used = size;
    b->next = a->head;
    a->head = b;
    return b->data;
}

/* ------------------------------------------------------------------ errors */

const char *jdom_strerror(int code)
{
    switch (code) {
        case jdom_err_duplicate_key: return "duplicate object key";
        case jdom_err_too_large: return "string or container is too large";
        case jdom_err_flags: return "flags not allowed here, or unknown flags";
        case jdom_err_pattern: return "bad match pattern";
        default: return jstrm_strerror(code);
    }
}

/* record the first fatal error, at the current input position */
static void set_error(struct jdom_parser_impl *p, int code, const char *msg)
{
    if (p->error.code != 0) return;
    p->error.code = code;
    jstrm_position(&p->sax, &p->error.offset, &p->error.line, &p->error.col);
    snprintf(p->error.message, sizeof(p->error.message), "%s", msg);
}

/*
 * An error jdom found itself (a duplicate key, something too large). With
 * JSTRM_RECOVER_LINES the document is dropped and parsing goes on; otherwise
 * parsing stops. Returns the value for the SAX callback to return.
 */
static bool doc_error(struct jdom_parser_impl *p, int code, const char *msg)
{
    if (p->flags & JSTRM_RECOVER_LINES) {
        p->poisoned = true; /* dropped at end_document */
        return true;
    }
    set_error(p, code, msg);
    return false;
}

static bool out_of_memory(struct jdom_parser_impl *p)
{
    set_error(p, jstrm_err_nomem, "out of memory");
    return false;
}

/* ----------------------------------------------------------------- builder */

static void builder_reset(struct jdom_parser_impl *p)
{
    jdom_member_vector_resize_nostructor(&p->pending, 0);
    jdom_frame_vector_resize_nostructor(&p->frames, 0);
    jdom_slot_vector_resize_nostructor(&p->index, 0);
    arena_reset(&p->doc.arena);
    memset(&p->doc.root, 0, sizeof(p->doc.root));
    p->doc.warnings = 0;
    p->have_root = false;
    p->poisoned = false;
}

static struct jdom_frame *top_frame(struct jdom_parser_impl *p)
{
    size_t n = jdom_frame_vector_size(&p->frames);
    return n ? jdom_frame_vector_begin(&p->frames) + n - 1 : NULL;
}

static bool push_member(struct jdom_parser_impl *p, const char *key, uint32_t key_len,
                        const struct jdom_value *v)
{
    /* a direct append: this runs once per value, and the generic push_back
     * goes through the out-of-line insert_n */
    jdom_member_vector *pend = &p->pending;
    if (pend->size == pend->capacity &&
        !jdom_member_vector_try_reserve(pend, pend->size + 1)) {
        return out_of_memory(p);
    }
    struct jdom_member *m = pend->data + pend->size++;
    m->key = key;
    m->key_len = key_len;
    m->value = *v;
    return true;
}

/* ----------------------------------------------------------------- matches */

static bool index_build(struct jdom_parser_impl *p, struct jdom_frame *f, size_t cap);

/*
 * Matching (rev 6) follows the frame stack. A frame at depth d (the root
 * container is depth 0) keeps in `live` the patterns whose first d steps
 * match the path to it; they all have more than d steps. When a child
 * begins, step d of each live pattern is tested against its key or
 * position, giving `child`. When the child completes, the patterns in
 * `child` with d + 1 steps fire; if the child is a container, its frame's
 * `live` is the rest of `child`. Without patterns none of this runs.
 */

static bool step_matches(const struct jdom_step *s, const struct jdom_frame *f, const char *key,
                         uint32_t key_len)
{
    switch (s->kind) {
        case JDOM_STEP_ANY: return true;
        case JDOM_STEP_INDEX: return f->type == JDOM_ARRAY && s->index == f->count;
        default:
            return f->type == JDOM_OBJECT && s->key_len == key_len &&
                   (key_len == 0 || memcmp(s->key, key, key_len) == 0);
    }
}

/* A child of frame f (the innermost) begins: an object member at its key,
 * an array element at its first event. */
static JSTRM_NOINLINE void child_begin(struct jdom_parser_impl *p, struct jdom_frame *f,
                                       const char *key, uint32_t key_len)
{
    const struct jdom_matcher *m = p->matcher;
    size_t depth = jdom_frame_vector_size(&p->frames) - 1;
    uint64_t child = 0;
    for (int i = 0; i < m->n; ++i) {
        uint64_t bit = (uint64_t)1 << i;
        if ((f->live & bit) && step_matches(&m->pat[i].steps[depth], f, key, key_len)) child |= bit;
    }
    f->child = child;
    if (child & m->detach) {
        /* it may be detached: remember the arena, to give back what it uses */
        f->mark_head = p->doc.arena.head;
        f->mark_used = f->mark_head != NULL ? f->mark_head->used : 0;
    }
}

/* an array element begins (the first event of any value) */
static void element_begin(struct jdom_parser_impl *p)
{
    struct jdom_frame *f = top_frame(p);
    if (f != NULL && f->type == JDOM_ARRAY && f->live != 0) child_begin(p, f, NULL, 0);
}

/*
 * The child of frame f that began with child_begin is complete: call back
 * for the patterns that end at it. Returns -1 if a callback stopped the
 * parse, 1 if the value is detached (its memory is already given back), or
 * 0 to store it.
 */
static JSTRM_NOINLINE int deliver(struct jdom_parser_impl *p, struct jdom_frame *f, uint64_t child,
                                  const struct jdom_value *v, size_t index)
{
    const struct jdom_matcher *m = p->matcher;
    size_t depth = jdom_frame_vector_size(&p->frames); /* the child's */
    struct jdom_match match;
    memset(&match, 0, sizeof(match));
    match.value = v;
    match.document = p->documents;
    match.index = index;
    if (f->type == JDOM_OBJECT) {
        if (f->action == ACT_REPLACE) {
            /* a duplicate (last wins): the stored member keeps its key */
            const struct jdom_member *stored = jdom_member_vector_begin(&p->pending) + f->target;
            match.key = stored->key;
            match.key_len = stored->key_len;
        } else {
            match.key = f->key;
            match.key_len = f->key_len;
        }
    }
    bool detach = false;
    for (int i = 0; i < m->n; ++i) {
        const struct jdom_pattern *pat = &m->pat[i];
        if (!(child & ((uint64_t)1 << i)) || pat->nsteps != depth) continue;
        detach = detach || (pat->options & JDOM_MATCH_DETACH);
        match.pattern = i;
        if (pat->cb != NULL && !pat->cb(pat->cargo, &match)) {
            set_error(p, jstrm_err_cancel, "stopped by a match callback");
            return -1;
        }
    }
    if (!detach) return 0;
    arena_rewind(&p->doc.arena, f->mark_head, f->mark_used);
    /* a duplicate-check index may hold a slot for the member that was about
     * to be appended; rebuilding at the same size allocates nothing */
    if (f->index_cap != 0) index_build(p, f, f->index_cap);
    return 1;
}

/* a finished value: the root, or the next child of the innermost container */
static bool add_value(struct jdom_parser_impl *p, const struct jdom_value *v)
{
    struct jdom_frame *f = top_frame(p);
    if (f == NULL) {
        p->doc.root = *v;
        p->have_root = true;
        return true;
    }
    if (jdom_member_vector_size(&p->pending) - f->start >= UINT32_MAX) {
        return doc_error(p, jdom_err_too_large, "container has too many entries");
    }
    if (f->live != 0) { /* only with patterns that reach this container */
        size_t index = f->count++;
        uint64_t child = f->child;
        f->child = 0;
        /* a duplicate that first-wins drops isn't delivered */
        if (child != 0 && (f->type == JDOM_ARRAY || f->action != ACT_DROP)) {
            int r = deliver(p, f, child, v, index);
            if (r < 0) return false;
            if (r > 0) {
                f->action = ACT_APPEND;
                return true;
            }
        }
    }
    if (f->type == JDOM_ARRAY) return push_member(p, NULL, 0, v);
    int action = f->action;
    f->action = ACT_APPEND;
    switch (action) {
        case ACT_REPLACE:
            jdom_member_vector_begin(&p->pending)[f->target].value = *v;
            return true;
        case ACT_DROP:
            return true;
        default:
            return push_member(p, f->key, f->key_len, v);
    }
}

/* copy sz bytes into the arena, NUL-terminated */
static const char *arena_string(struct jdom_parser_impl *p, const char *s, size_t sz)
{
    char *copy = (char *)arena_alloc(&p->doc.arena, sz + 1, 1);
    if (copy == NULL) return NULL;
    memcpy(copy, s, sz);
    copy[sz] = 0;
    return copy;
}

static uint32_t hash_key(const char *key, size_t len)
{
    uint32_t h = 2166136261u; /* FNV-1a */
    for (size_t i = 0; i < len; ++i) {
        h = (h ^ (unsigned char)key[i]) * 16777619u;
    }
    return h;
}

/* (Re)build object frame f's hash index with cap slots (a power of two). */
static bool index_build(struct jdom_parser_impl *p, struct jdom_frame *f, size_t cap)
{
    if (f->index_cap == 0) f->index_base = jdom_slot_vector_size(&p->index);
    /* f's index is always the last one: indexes of nested objects are gone by
     * the time f sees its next key */
    assert(f->index_cap == 0 || f->index_base + f->index_cap == jdom_slot_vector_size(&p->index));
    if (!jdom_slot_vector_try_reserve(&p->index, f->index_base + cap)) return false;
    jdom_slot_vector_resize_nostructor(&p->index, f->index_base + cap);
    uint32_t *slots = jdom_slot_vector_begin(&p->index) + f->index_base;
    memset(slots, 0, cap * sizeof(uint32_t));
    f->index_cap = cap;
    const struct jdom_member *m = jdom_member_vector_begin(&p->pending) + f->start;
    size_t count = jdom_member_vector_size(&p->pending) - f->start;
    for (size_t i = 0; i < count; ++i) {
        size_t h = hash_key(m[i].key, m[i].key_len) & (cap - 1);
        while (slots[h] != 0) h = (h + 1) & (cap - 1);
        slots[h] = (uint32_t)(i + 1);
    }
    return true;
}

/*
 * Look for key among object frame f's members. Returns 1 and sets *found (an
 * index into pending) if present, 0 if not (adding it to f's index, if any,
 * as the member about to be appended), -1 if out of memory.
 */
static int find_key(struct jdom_parser_impl *p, struct jdom_frame *f, const char *key, uint32_t len,
                    size_t *found)
{
    const struct jdom_member *m = jdom_member_vector_begin(&p->pending);
    size_t count = jdom_member_vector_size(&p->pending) - f->start;
    if (f->index_cap == 0 && count < LINEAR_KEY_SCAN) {
        for (size_t i = f->start; i < f->start + count; ++i) {
            if (m[i].key_len == len && memcmp(m[i].key, key, len) == 0) {
                *found = i;
                return 1;
            }
        }
        return 0;
    }
    if (f->index_cap == 0 || (count + 1) * 2 > f->index_cap) {
        size_t cap = f->index_cap ? f->index_cap * 2 : 64;
        while ((count + 1) * 2 > cap) cap *= 2;
        if (!index_build(p, f, cap)) return -1;
    }
    uint32_t *slots = jdom_slot_vector_begin(&p->index) + f->index_base;
    size_t h = hash_key(key, len) & (f->index_cap - 1);
    for (; slots[h] != 0; h = (h + 1) & (f->index_cap - 1)) {
        size_t i = f->start + slots[h] - 1;
        if (m[i].key_len == len && memcmp(m[i].key, key, len) == 0) {
            *found = i;
            return 1;
        }
    }
    slots[h] = (uint32_t)(count + 1); /* the member about to be appended */
    return 0;
}

/* ---------------------------------------------------------- SAX callbacks */

static bool jd_scalar(struct jdom_parser_impl *p, struct jdom_value *v)
{
    if (p->poisoned) return true;
    if (p->match_values) element_begin(p);
    return add_value(p, v);
}

static bool jd_null(void *c)
{
    struct jdom_value v = {JDOM_NULL, 0, {0}};
    return jd_scalar(c, &v);
}

static bool jd_bool(void *c, bool b)
{
    struct jdom_value v = {JDOM_BOOL, 0, {0}};
    v.u.b = b;
    return jd_scalar(c, &v);
}

static bool jd_int(void *c, int64_t i)
{
    struct jdom_value v = {JDOM_INT, 0, {0}};
    v.u.i = i;
    return jd_scalar(c, &v);
}

static bool jd_uns(void *c, uint64_t u)
{
    struct jdom_value v = {JDOM_UINT, 0, {0}};
    v.u.u = u;
    return jd_scalar(c, &v);
}

static bool jd_dbl(void *c, double d, int precision)
{
    struct jdom_value v = {JDOM_DOUBLE | ((uint32_t)precision & TAG_PREC_MASK) << TAG_PREC_SHIFT,
                           0,
                           {0}};
    v.u.d = d;
    return jd_scalar(c, &v);
}

static bool jd_str(void *c, const char *s, size_t sz)
{
    struct jdom_parser_impl *p = c;
    if (p->poisoned) return true;
    if (sz > UINT32_MAX) return doc_error(p, jdom_err_too_large, "string is too long");
    if (p->match_values) element_begin(p);
    struct jdom_value v = {JDOM_STRING, (uint32_t)sz, {0}};
    v.u.s = arena_string(p, s, sz);
    if (v.u.s == NULL) return out_of_memory(p);
    return add_value(p, &v);
}

static bool jd_start(struct jdom_parser_impl *p, int type)
{
    if (p->poisoned) return true;
    jdom_frame_vector *fr = &p->frames;
    uint64_t live = 0;
    if (p->match_values) {
        /* the patterns that go deeper than this container */
        element_begin(p);
        const struct jdom_frame *parent = top_frame(p);
        uint64_t candidates = parent != NULL ? parent->child : p->matcher->steps;
        for (int i = 0; i < p->matcher->n; ++i) {
            uint64_t bit = (uint64_t)1 << i;
            if ((candidates & bit) && p->matcher->pat[i].nsteps > fr->size) live |= bit;
        }
    }
    if (fr->size == fr->capacity &&
        !jdom_frame_vector_try_reserve(fr, fr->size + 1)) {
        return out_of_memory(p);
    }
    struct jdom_frame *f = fr->data + fr->size++;
    memset(f, 0, sizeof(*f));
    f->type = type;
    f->live = live;
    f->start = jdom_member_vector_size(&p->pending);
    return true;
}

static bool jd_sarr(void *c) { return jd_start(c, JDOM_ARRAY); }
static bool jd_sobj(void *c) { return jd_start(c, JDOM_OBJECT); }

/* the innermost container is complete: move its children into the arena */
static bool jd_end(void *c)
{
    struct jdom_parser_impl *p = c;
    if (p->poisoned) return true;
    struct jdom_frame f = *top_frame(p);
    size_t n = jdom_member_vector_size(&p->pending) - f.start;
    /* (an empty vector's storage may be NULL, and NULL + 0 is undefined) */
    const struct jdom_member *children = n ? jdom_member_vector_begin(&p->pending) + f.start : NULL;
    struct jdom_value v;
    memset(&v, 0, sizeof(v));
    v.len = (uint32_t)n;
    if (f.type == JDOM_ARRAY) {
        v.tag = JDOM_ARRAY;
        if (n != 0) {
            struct jdom_value *items = (struct jdom_value *)arena_alloc(
                &p->doc.arena, n * sizeof(struct jdom_value), alignof(struct jdom_value));
            if (items == NULL) return out_of_memory(p);
            for (size_t i = 0; i < n; ++i) items[i] = children[i].value;
            v.u.items = items;
        }
    } else {
        v.tag = JDOM_OBJECT;
        if ((p->flags & JDOM_DUP_MASK) == JDOM_DUP_KEEP_FIRST) v.tag |= TAG_LOOKUP_FIRST;
        if (n != 0) {
            struct jdom_member *members = (struct jdom_member *)arena_alloc(
                &p->doc.arena, n * sizeof(struct jdom_member), alignof(struct jdom_member));
            if (members == NULL) return out_of_memory(p);
            memcpy(members, children, n * sizeof(struct jdom_member));
            v.u.members = members;
        }
    }
    jdom_member_vector_resize_nostructor(&p->pending, f.start);
    if (f.index_cap != 0) jdom_slot_vector_resize_nostructor(&p->index, f.index_base);
    jdom_frame_vector_resize_nostructor(&p->frames, jdom_frame_vector_size(&p->frames) - 1);
    return add_value(p, &v);
}

static bool jd_key(void *c, const char *key, size_t sz)
{
    struct jdom_parser_impl *p = c;
    if (p->poisoned) return true;
    if (sz > UINT32_MAX) return doc_error(p, jdom_err_too_large, "key is too long");
    struct jdom_frame *f = top_frame(p);
    f->action = ACT_APPEND;
    if (f->live != 0) child_begin(p, f, key, (uint32_t)sz); /* before the key is stored */
    unsigned policy = p->flags & JDOM_DUP_MASK;
    if (policy != JDOM_DUP_KEEP_LAST && policy != JDOM_DUP_KEEP_FIRST) {
        size_t found;
        int r = find_key(p, f, key, (uint32_t)sz, &found);
        if (r < 0) return out_of_memory(p);
        if (r > 0) {
            if (policy & JDOM_DUP_ERROR) {
                return doc_error(p, jdom_err_duplicate_key, "duplicate object key");
            } else if (policy == JDOM_DUP_LAST_WINS) {
                f->action = ACT_REPLACE;
                f->target = found;
            } else {
                f->action = ACT_DROP;
                f->child = 0; /* nothing in a discarded value is delivered */
            }
            return true; /* the stored member keeps its key */
        }
    }
    f->key = arena_string(p, key, sz);
    if (f->key == NULL) return out_of_memory(p);
    f->key_len = (uint32_t)sz;
    return true;
}

static bool jd_err(void *c, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    struct jdom_parser_impl *p = c;
    bool unicode = err == jstrm_err_utf8_decode || err == jstrm_err_utf16_decode;
    if (unicode && !(p->flags & JSTRM_STRICT_UNICODE)) {
        ++p->doc.warnings; /* replaced with U+FFFD; parsing continues */
        return true;
    }
    if ((p->flags & JSTRM_RECOVER_LINES) && err != jstrm_err_nomem && err != jstrm_err_cancel &&
        err != jstrm_err_internal && err != jstrm_err_flags) {
        return true; /* the line is abandoned (end_document(false)) */
    }
    /* fatal; if jdom stopped the parse itself, its own error is already recorded */
    if (p->error.code == 0) {
        p->error.code = err;
        p->error.offset = ofs;
        p->error.line = line;
        p->error.col = col;
        snprintf(p->error.message, sizeof(p->error.message), "%s", msg);
    }
    return true;
}

static struct jdom_doc *take_doc(struct jdom_parser_impl *p);

static bool jd_doc(void *c, bool complete)
{
    struct jdom_parser_impl *p = c;
    if (!complete || p->poisoned) {
        ++p->skipped;
        builder_reset(p);
        return true;
    }
    assert(p->have_root && jdom_frame_vector_size(&p->frames) == 0);
    p->doc.index = p->documents++;
    bool ok = true;
    if (p->take != NULL) {
        /* internal (blocking wrappers): the callback receives an owned document */
        struct jdom_doc *owned = take_doc(p);
        if (owned == NULL) return out_of_memory(p);
        ok = p->take(p->take_cargo, owned);
    } else if (p->matcher != NULL && p->matcher->dot != 0) {
        /* "." matches fire here, for complete documents only */
        struct jdom_match match;
        memset(&match, 0, sizeof(match));
        match.value = &p->doc.root;
        match.doc = &p->doc;
        match.document = p->doc.index;
        match.index = SIZE_MAX;
        for (int i = 0; ok && i < p->matcher->n; ++i) {
            const struct jdom_pattern *pat = &p->matcher->pat[i];
            if (!(p->matcher->dot & ((uint64_t)1 << i)) || pat->cb == NULL) continue;
            match.pattern = i;
            ok = pat->cb(pat->cargo, &match);
        }
    }
    builder_reset(p);
    if (!ok && p->error.code == 0) {
        set_error(p, jstrm_err_cancel, "stopped by a match callback");
    }
    return ok;
}

static const struct jstrm_sax jdom_sax = {
    jd_null, jd_bool, jd_int,  jd_uns, jd_dbl, jd_sobj, jd_end,
    jd_sarr, jd_end,  jd_key,  jd_str, jd_err, jd_doc,
};

/* ------------------------------------------------------------------ parser */

void jdom_parser_init(struct jdom_parser *pub, unsigned flags)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    memset(p, 0, sizeof(*p));
    p->flags = flags;
    jstrm_init(&p->sax, &jdom_sax, p, flags);
    p->flags = jstrm_flags(&p->sax) | (flags & ~JSTRM_FLAGS_MASK); /* with jstrm's implied flags */
    p->doc.kind = DOC_BORROWED;
    p->doc.flags = (flags & JDOM_DUP_MASK) == JDOM_DUP_KEEP_FIRST ? JDOM_DUP_KEEP_FIRST : 0;
    arena_init(&p->doc.arena);
    jdom_member_vector_init(&p->pending);
    jdom_frame_vector_init(&p->frames);
    jdom_slot_vector_init(&p->index);
    if (flags & ~(JSTRM_FLAGS_MASK | JDOM_DUP_MASK)) {
        set_error(p, jdom_err_flags, "unknown flags"); /* reserved jdom bits */
    }
}

void jdom_parser_set_max_string(struct jdom_parser *pub, size_t max_bytes)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    jstrm_set_max_string(&p->sax, max_bytes);
}

void jdom_parser_set_max_depth(struct jdom_parser *pub, unsigned max_depth)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    jstrm_set_max_depth(&p->sax, max_depth);
}

bool jdom_parser_update(struct jdom_parser *pub, const char *input, size_t sz)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    p->started = true;
    if (p->error.code != 0) return false;
    jstrm_update(&p->sax, input, sz);
    return p->error.code == 0;
}

bool jdom_parser_finish(struct jdom_parser *pub)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    p->started = true;
    jstrm_finish(&p->sax);
    if (p->matcher != NULL) {
        for (int i = 0; i < p->matcher->n; ++i) JDOM_FREE(p->matcher->pat[i].steps);
        JDOM_FREE(p->matcher);
        p->matcher = NULL;
    }
    jdom_member_vector_fini(&p->pending);
    jdom_frame_vector_fini(&p->frames);
    jdom_slot_vector_fini(&p->index);
    arena_fini(&p->doc.arena);
    memset(&p->doc.root, 0, sizeof(p->doc.root));
    return p->error.code == 0;
}

/* ------------------------------------------------------- match patterns */

static bool pattern_error(struct jdom_error *err, int code, size_t ofs, const char *msg)
{
    if (err != NULL) {
        memset(err, 0, sizeof(*err));
        err->code = code;
        err->offset = ofs;
        err->line = 1;
        err->col = ofs + 1;
        snprintf(err->message, sizeof(err->message), "%s", msg);
    }
    return false;
}

static bool is_name_start(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_name_char(char c) { return is_name_start(c) || (c >= '0' && c <= '9'); }

/* decoding a quoted key: jstrm reads it as a one-string document, so the
 * escapes and the UTF-8 rules are exactly those of keys in the input */
struct key_decode {
    char *out;
    size_t len;
    size_t err_ofs;
    int err;
};

static bool kd_string(void *cargo, const char *s, size_t sz)
{
    struct key_decode *kd = (struct key_decode *)cargo;
    if (sz != 0) memcpy(kd->out, s, sz);
    kd->out[sz] = 0;
    kd->len = sz;
    return true;
}

static bool kd_error(void *cargo, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    struct key_decode *kd = (struct key_decode *)cargo;
    (void)line;
    (void)col;
    (void)msg;
    if (kd->err == 0) {
        kd->err = err;
        kd->err_ofs = ofs;
    }
    return false; /* even the warnings (invalid UTF-8) are errors here */
}

/* The quoted key at pattern[*pos] (a '"'): decode it into out and move past it. */
static bool quoted_key(const char *pattern, size_t *pos, char *out, uint32_t *len, struct jdom_error *err)
{
    size_t start = *pos, end = start + 1;
    while (pattern[end] != '"') {
        if (pattern[end] == 0) return pattern_error(err, jdom_err_pattern, start, "unterminated string");
        if (pattern[end] == '\\' && pattern[end + 1] != 0) ++end;
        ++end;
    }
    static const struct jstrm_sax kd_sax = {NULL, NULL, NULL, NULL, NULL, NULL, NULL,
                                            NULL, NULL, NULL, kd_string, kd_error, NULL};
    struct key_decode kd = {out, 0, 0, 0};
    struct jstrm s;
    jstrm_init(&s, &kd_sax, &kd, JSTRM_STRICT_UNICODE);
    jstrm_update(&s, pattern + start, end + 1 - start);
    jstrm_finish(&s);
    if (kd.err == jstrm_err_nomem) return pattern_error(err, jstrm_err_nomem, start, "out of memory");
    if (kd.err != 0) return pattern_error(err, jdom_err_pattern, start + kd.err_ofs, "bad string");
    if (kd.len > UINT32_MAX) return pattern_error(err, jdom_err_pattern, start, "key is too long");
    *len = (uint32_t)kd.len;
    *pos = end + 1;
    return true;
}

/* The inside of [ ] at pattern[*pos] (just after the '['), and the ']'. */
static bool bracket_step(const char *pattern, size_t *pos, struct jdom_step *step, char **keys,
                         struct jdom_error *err)
{
    size_t i = *pos;
    char c = pattern[i];
    if (c == ']') {
        step->kind = JDOM_STEP_ANY;
    } else if (c >= '0' && c <= '9') {
        if (c == '0' && pattern[i + 1] >= '0' && pattern[i + 1] <= '9') {
            return pattern_error(err, jdom_err_pattern, i, "index with a leading zero");
        }
        size_t index = 0;
        for (; pattern[i] >= '0' && pattern[i] <= '9'; ++i) {
            size_t digit = (size_t)(pattern[i] - '0');
            if (index > (SIZE_MAX - digit) / 10) {
                return pattern_error(err, jdom_err_pattern, *pos, "index is too large");
            }
            index = index * 10 + digit;
        }
        step->kind = JDOM_STEP_INDEX;
        step->index = index;
    } else if (c == '"') {
        step->kind = JDOM_STEP_KEY;
        step->key = *keys;
        if (!quoted_key(pattern, &i, *keys, &step->key_len, err)) return false;
        *keys += step->key_len + 1;
    } else {
        return pattern_error(err, jdom_err_pattern, i, "expected ], an index, or a quoted key");
    }
    if (pattern[i] != ']') return pattern_error(err, jdom_err_pattern, i, "expected ]");
    *pos = i + 1;
    return true;
}

/* Compile pattern into pat->steps and pat->nsteps. */
static bool compile_pattern(const char *pattern, struct jdom_pattern *pat, struct jdom_error *err)
{
    size_t len = strlen(pattern);
    if (len == 0 || pattern[0] != '.') return pattern_error(err, jdom_err_pattern, 0, "a pattern starts with .");
    pat->steps = NULL;
    pat->nsteps = 0;
    if (len == 1) return true; /* "." */
    /* each step takes at least two characters (one more slot for a step that
     * fails partway), and a decoded key is no longer than its text */
    size_t max_steps = len / 2 + 1;
    if (len > SIZE_MAX / 4 / sizeof(struct jdom_step)) {
        return pattern_error(err, jdom_err_pattern, 0, "pattern is too long");
    }
    struct jdom_step *steps = (struct jdom_step *)JDOM_MALLOC(max_steps * sizeof(struct jdom_step) + len + max_steps);
    if (steps == NULL) return pattern_error(err, jstrm_err_nomem, 0, "out of memory");
    char *keys = (char *)(steps + max_steps);
    size_t n = 0, i = 0;
    bool ok = true;
    while (ok && i < len) {
        struct jdom_step *step = &steps[n];
        memset(step, 0, sizeof(*step));
        if (pattern[i] == '.') {
            ++i;
            if (pattern[i] == '[') {
                ++i;
                ok = bracket_step(pattern, &i, step, &keys, err);
            } else if (pattern[i] == '"') {
                step->kind = JDOM_STEP_KEY;
                step->key = keys;
                ok = quoted_key(pattern, &i, keys, &step->key_len, err);
                keys += step->key_len + 1;
            } else if (is_name_start(pattern[i])) {
                size_t start = i;
                while (is_name_char(pattern[i])) ++i;
                step->kind = JDOM_STEP_KEY;
                step->key = keys;
                step->key_len = (uint32_t)(i - start);
                memcpy(keys, pattern + start, i - start);
                keys[i - start] = 0;
                keys += i - start + 1;
            } else {
                ok = pattern_error(err, jdom_err_pattern, i, "expected a name, a quoted key, or [ after .");
            }
        } else if (pattern[i] == '[') {
            ++i;
            ok = bracket_step(pattern, &i, step, &keys, err);
        } else {
            ok = pattern_error(err, jdom_err_pattern, i, "expected . or [");
        }
        ++n;
    }
    if (!ok) {
        JDOM_FREE(steps);
        return false;
    }
    assert(n <= max_steps);
    pat->steps = steps;
    pat->nsteps = n;
    return true;
}

int jdom_parser_match(struct jdom_parser *pub, const char *pattern, unsigned options,
                      jdom_match_cb cb, void *cargo, struct jdom_error *err)
{
    struct jdom_parser_impl *p = jdom_parser_impl(pub);
    if (p->started) {
        pattern_error(err, jdom_err_pattern, 0, "patterns must be added before parsing starts");
        return -1;
    }
    if (options & ~JDOM_MATCH_DETACH) {
        pattern_error(err, jdom_err_flags, 0, "unknown match options");
        return -1;
    }
    if (pattern == NULL) {
        pattern_error(err, jdom_err_pattern, 0, "no pattern");
        return -1;
    }
    if (p->matcher != NULL && p->matcher->n == JDOM_MAX_PATTERNS) {
        pattern_error(err, jdom_err_pattern, 0, "too many patterns (64 at most)");
        return -1;
    }
    struct jdom_pattern pat;
    memset(&pat, 0, sizeof(pat));
    if (!compile_pattern(pattern, &pat, err)) return -1;
    if (p->matcher == NULL) {
        p->matcher = (struct jdom_matcher *)JDOM_MALLOC(sizeof(struct jdom_matcher));
        if (p->matcher == NULL) {
            JDOM_FREE(pat.steps);
            pattern_error(err, jstrm_err_nomem, 0, "out of memory");
            return -1;
        }
        memset(p->matcher, 0, sizeof(*p->matcher));
    }
    pat.options = options;
    pat.cb = cb;
    pat.cargo = cargo;
    struct jdom_matcher *m = p->matcher;
    int id = m->n++;
    m->pat[id] = pat;
    uint64_t bit = (uint64_t)1 << id;
    if (pat.nsteps == 0) {
        m->dot |= bit;
    } else {
        m->steps |= bit;
        if (options & JDOM_MATCH_DETACH) m->detach |= bit;
        p->match_values = true;
    }
    return id;
}

const struct jdom_error *jdom_parser_error(const struct jdom_parser *pub)
{
    const struct jdom_parser_impl *p = jdom_parser_cimpl(pub);
    return &p->error;
}
size_t jdom_parser_documents(const struct jdom_parser *pub)
{
    const struct jdom_parser_impl *p = jdom_parser_cimpl(pub);
    return p->documents;
}
size_t jdom_parser_skipped(const struct jdom_parser *pub)
{
    const struct jdom_parser_impl *p = jdom_parser_cimpl(pub);
    return p->skipped;
}

/* --------------------------------------------------------------- documents */

const struct jdom_value *jdom_root(const struct jdom_doc *doc) { return doc ? &doc->root : NULL; }
size_t jdom_doc_index(const struct jdom_doc *doc) { return doc ? doc->index : 0; }
size_t jdom_doc_warnings(const struct jdom_doc *doc) { return doc ? doc->warnings : 0; }
size_t jdom_doc_truncated(const struct jdom_doc *doc) { return doc ? doc->truncated : 0; }

size_t jdom_doc_memory(const struct jdom_doc *doc)
{
    if (doc == NULL) return 0;
    size_t used, cap;
    arena_usage(&doc->arena, &used, &cap);
    return doc->kind == DOC_CLONE ? doc->clone_bytes + cap : cap;
}

void jdom_doc_free(struct jdom_doc *doc)
{
    if (doc == NULL || doc->kind == DOC_BORROWED) return;
    arena_fini(&doc->arena);
    JDOM_FREE(doc);
}

/* ----------------------------------------------------------------- cloning */

/*
 * Tree walks (clone, copy, write) keep an explicit stack instead of
 * recursing: trees built by modification, or parsed with no depth limit, can
 * be deeper than the C stack allows.
 */
struct walk_frame {
    const struct jdom_value *v; /* the container being walked */
    uint32_t i;                 /* its next child */
    void *dst;                  /* copies: its new children */
};

#define WALK_INLINE 32

struct walk {
    struct walk_frame *f;
    size_t n, cap;
    struct walk_frame inline_frames[WALK_INLINE];
};

static void walk_init(struct walk *w)
{
    w->f = w->inline_frames;
    w->n = 0;
    w->cap = WALK_INLINE;
}

static void walk_fini(struct walk *w)
{
    if (w->f != w->inline_frames) JDOM_FREE(w->f);
    walk_init(w);
}

static bool walk_reserve(struct walk *w, size_t cap)
{
    if (cap <= w->cap) return true;
    if (cap > SIZE_MAX / 2 / sizeof(struct walk_frame)) return false;
    if (cap < w->cap * 2) cap = w->cap * 2;
    struct walk_frame *f = (struct walk_frame *)JDOM_MALLOC(cap * sizeof(struct walk_frame));
    if (f == NULL) return false;
    memcpy(f, w->f, w->n * sizeof(struct walk_frame));
    if (w->f != w->inline_frames) JDOM_FREE(w->f);
    w->f = f;
    w->cap = cap;
    return true;
}

static bool walk_push(struct walk *w, const struct jdom_value *v, void *dst)
{
    if (w->n == w->cap && !walk_reserve(w, w->n + 1)) return false;
    struct walk_frame *f = &w->f[w->n++];
    f->v = v;
    f->i = 0;
    f->dst = dst;
    return true;
}

struct clone_size {
    size_t values;  /* bytes of jdom_value and jdom_member arrays */
    size_t strings; /* bytes of strings and keys, with their NULs */
    size_t truncated;
    size_t max_stack; /* the walk depth a copy needs */
    bool lookup_first; /* some object looks up the first occurrence */
};

static bool clone_cut(const struct jdom_value *v, size_t level, unsigned max_depth)
{
    enum jdom_type t = TYPE(v);
    return (t == JDOM_ARRAY || t == JDOM_OBJECT) && max_depth != JDOM_CLONE_ALL &&
           level >= max_depth && level > 0;
}

/* one value of the measuring walk; pushes containers with children */
static bool measure_one(const struct jdom_value *v, size_t level, unsigned max_depth,
                        struct clone_size *sz, struct walk *w)
{
    if (clone_cut(v, level, max_depth)) {
        ++sz->truncated;
        return true;
    }
    switch (TYPE(v)) {
        case JDOM_STRING:
            sz->strings += (size_t)v->len + 1;
            return true;
        case JDOM_ARRAY:
            sz->values += (size_t)v->len * sizeof(struct jdom_value);
            break;
        case JDOM_OBJECT:
            sz->values += (size_t)v->len * sizeof(struct jdom_member);
            for (uint32_t i = 0; i < v->len; ++i) sz->strings += (size_t)v->u.members[i].key_len + 1;
            if (v->tag & TAG_LOOKUP_FIRST) sz->lookup_first = true;
            break;
        default:
            return true;
    }
    if (v->len == 0) return true;
    if (!walk_push(w, v, NULL)) return false;
    if (w->n > sz->max_stack) sz->max_stack = w->n;
    return true;
}

static const struct jdom_value *child_at(const struct jdom_value *c, uint32_t i)
{
    return TYPE(c) == JDOM_ARRAY ? &c->u.items[i] : &c->u.members[i].value;
}

/* the size of v's deep copy; false if out of memory (for the walk) */
static bool clone_measure(const struct jdom_value *v, unsigned max_depth, struct clone_size *sz)
{
    struct walk w;
    walk_init(&w);
    bool ok = measure_one(v, 0, max_depth, sz, &w);
    while (ok && w.n != 0) {
        struct walk_frame *f = &w.f[w.n - 1];
        if (f->i == f->v->len) {
            --w.n;
            continue;
        }
        const struct jdom_value *child = child_at(f->v, f->i++);
        ok = measure_one(child, w.n, max_depth, sz, &w);
    }
    walk_fini(&w);
    return ok;
}

struct clone_cursor {
    char *values;
    char *strings;
};

static const char *clone_string(struct clone_cursor *c, const char *s, uint32_t len)
{
    char *copy = c->strings;
    if (len) memcpy(copy, s, len);
    copy[len] = 0;
    c->strings += (size_t)len + 1;
    return copy;
}

/* one value of the copying walk; the walk's stack is already big enough */
static void copy_one(struct jdom_value *dst, const struct jdom_value *v, size_t level,
                     unsigned max_depth, struct clone_cursor *c, struct walk *w)
{
    *dst = *v;
    dst->tag &= ~(TAG_CAP_MASK << TAG_CAP_SHIFT); /* copies are exactly sized */
    if (clone_cut(v, level, max_depth)) {
        dst->tag = JDOM_NULL | TAG_TRUNCATED | (uint32_t)TYPE(v) << TAG_REPLACED_SHIFT;
        dst->len = v->len; /* the count it replaced */
        memset(&dst->u, 0, sizeof(dst->u));
        return;
    }
    switch (TYPE(v)) {
        case JDOM_STRING:
            dst->u.s = clone_string(c, v->u.s, v->len);
            break;
        case JDOM_ARRAY:
            if (v->len != 0) {
                struct jdom_value *items = (struct jdom_value *)c->values;
                c->values += (size_t)v->len * sizeof(struct jdom_value);
                dst->u.items = items;
                bool ok = walk_push(w, v, items);
                assert(ok);
                (void)ok;
            }
            break;
        case JDOM_OBJECT:
            if (v->len != 0) {
                struct jdom_member *members = (struct jdom_member *)c->values;
                c->values += (size_t)v->len * sizeof(struct jdom_member);
                for (uint32_t i = 0; i < v->len; ++i) {
                    const struct jdom_member *m = &v->u.members[i];
                    members[i].key = clone_string(c, m->key, m->key_len);
                    members[i].key_len = m->key_len;
                }
                dst->u.members = members;
                bool ok = walk_push(w, v, members);
                assert(ok);
                (void)ok;
            }
            break;
        default:
            break;
    }
}

/* deep-copy v into dst, using memory measured by clone_measure; w is reserved */
static void clone_copy(struct jdom_value *dst, const struct jdom_value *v, unsigned max_depth,
                       struct clone_cursor *c, struct walk *w)
{
    copy_one(dst, v, 0, max_depth, c, w);
    while (w->n != 0) {
        struct walk_frame *f = &w->f[w->n - 1];
        if (f->i == f->v->len) {
            --w->n;
            continue;
        }
        uint32_t i = f->i++;
        struct jdom_value *d = TYPE(f->v) == JDOM_ARRAY
                                   ? &((struct jdom_value *)f->dst)[i]
                                   : &((struct jdom_member *)f->dst)[i].value;
        copy_one(d, child_at(f->v, i), w->n, max_depth, c, w);
    }
}

struct jdom_doc *jdom_clone(const struct jdom_value *v, unsigned max_depth)
{
    if (v == NULL) return NULL;
    struct clone_size sz = {0, 0, 0, 0, false};
    struct walk w;
    walk_init(&w);
    if (!clone_measure(v, max_depth, &sz) || !walk_reserve(&w, sz.max_stack)) {
        walk_fini(&w);
        return NULL;
    }
    /* the header, then the value arrays (16- and 32-byte elements), then the strings */
    size_t header = (sizeof(struct jdom_doc) + alignof(jdom_max_align_t) - 1) &
                    ~(alignof(jdom_max_align_t) - 1);
    size_t total = header + sz.values + sz.strings;
    struct jdom_doc *doc = (struct jdom_doc *)JDOM_MALLOC(total);
    if (doc == NULL) {
        walk_fini(&w);
        return NULL;
    }
    memset(doc, 0, sizeof(*doc));
    doc->kind = DOC_CLONE;
    doc->clone_bytes = total;
    doc->truncated = sz.truncated;
    /* objects created by later edits look up keys the way the copied ones do */
    doc->flags = sz.lookup_first ? JDOM_DUP_KEEP_FIRST : 0;
    arena_init(&doc->arena); /* for later edits */
    struct clone_cursor c = {(char *)doc + header, (char *)doc + header + sz.values};
    clone_copy(&doc->root, v, max_depth, &c, &w);
    walk_fini(&w);
    assert(c.values == (char *)doc + header + sz.values && c.strings == (char *)doc + total);
    return doc;
}

bool jdom_is_truncated(const struct jdom_value *v) { return v != NULL && (v->tag & TAG_TRUNCATED); }

enum jdom_type jdom_truncated_type(const struct jdom_value *v)
{
    if (!jdom_is_truncated(v)) return JDOM_MISSING;
    return (enum jdom_type)((v->tag >> TAG_REPLACED_SHIFT) & TAG_TYPE_MASK);
}

size_t jdom_truncated_size(const struct jdom_value *v) { return jdom_is_truncated(v) ? v->len : 0; }

/*
 * The parser's document as an owned one (blocking wrappers). If the arena is
 * at least half full, its blocks are handed over; otherwise an exact-size
 * clone wastes less memory than a mostly empty block per document.
 */
static struct jdom_doc *take_doc(struct jdom_parser_impl *p)
{
    size_t used, cap;
    arena_usage(&p->doc.arena, &used, &cap);
    struct jdom_doc *doc;
    if (used * 2 >= cap && cap != 0) {
        doc = (struct jdom_doc *)JDOM_MALLOC(sizeof(struct jdom_doc));
        if (doc == NULL) return NULL;
        *doc = p->doc;
        doc->kind = DOC_OWNED;
        doc->arena.spare = NULL;
        doc->arena.bytes = cap;
        p->doc.arena.head = NULL; /* the parser keeps its spare blocks */
        p->doc.arena.bytes -= cap;
    } else {
        doc = jdom_clone(&p->doc.root, JDOM_CLONE_ALL);
        if (doc == NULL) return NULL;
    }
    doc->index = p->doc.index;
    doc->warnings = p->doc.warnings;
    return doc;
}

/* --------------------------------------------------------- blocking wrappers */

struct parse_one {
    struct jdom_doc *doc;
};

static bool keep_one(void *cargo, struct jdom_doc *doc)
{
    ((struct parse_one *)cargo)->doc = doc;
    return true;
}

static void copy_error(struct jdom_error *err, const struct jdom_error *from)
{
    if (err != NULL) *err = *from;
}

static void flags_error(struct jdom_error *err)
{
    if (err == NULL) return;
    memset(err, 0, sizeof(*err));
    err->code = jdom_err_flags;
    snprintf(err->message, sizeof(err->message), "%s",
             "multi-value and JSON Lines flags need jdom_parse_all or jdom_parser");
}

struct jdom_doc *jdom_parse(const char *json, size_t sz, unsigned flags, struct jdom_error *err)
{
    if (flags & (JSTRM_MULTI_VALUE | JSTRM_JSONL | JSTRM_RECOVER_LINES)) {
        flags_error(err);
        return NULL;
    }
    struct parse_one one = {NULL};
    struct jdom_parser pub;
    jdom_parser_init(&pub, flags);
    struct jdom_parser_impl *p = jdom_parser_impl(&pub);
    p->take = keep_one;
    p->take_cargo = &one;
    jdom_parser_update(&pub, json, sz);
    bool ok = jdom_parser_finish(&pub);
    copy_error(err, &p->error);
    if (!ok) {
        jdom_doc_free(one.doc);
        return NULL;
    }
    return one.doc;
}

struct parse_all {
    struct jdom_parser_impl *p;
    jdom_doc_ptr_vector docs;
};

static bool keep_all(void *cargo, struct jdom_doc *owned)
{
    struct parse_all *pa = cargo;
    size_t n = jdom_doc_ptr_vector_size(&pa->docs);
    if (!jdom_doc_ptr_vector_try_reserve(&pa->docs, n + 1)) {
        jdom_doc_free(owned);
        return out_of_memory(pa->p);
    }
    jdom_doc_ptr_vector_push_back(&pa->docs, owned);
    return true;
}

bool jdom_parse_all(const char *json, size_t sz, unsigned flags, struct jdom_doc ***docs,
                    size_t *count, struct jdom_error *err)
{
    struct jdom_parser pub;
    struct jdom_parser_impl *p = jdom_parser_impl(&pub);
    struct parse_all pa;
    pa.p = p;
    jdom_doc_ptr_vector_init(&pa.docs);
    jdom_parser_init(&pub, flags | JSTRM_MULTI_VALUE);
    p->take = keep_all;
    p->take_cargo = &pa;
    jdom_parser_update(&pub, json, sz);
    bool ok = jdom_parser_finish(&pub);
    copy_error(err, &p->error);
    /* The caller takes the vector's storage and frees it with jdom_free;
     * both allocate and free with JDOM_MALLOC and JDOM_FREE. */
    *count = jdom_doc_ptr_vector_size(&pa.docs);
    if (*count == 0) {
        *docs = NULL;
        jdom_doc_ptr_vector_fini(&pa.docs);
    } else {
        *docs = jdom_doc_ptr_vector_begin(&pa.docs);
    }
    return ok;
}

/* --------------------------------------------------------------- accessors */

enum jdom_type jdom_type(const struct jdom_value *v) { return v ? TYPE(v) : JDOM_MISSING; }

bool jdom_is_null(const struct jdom_value *v) { return v != NULL && TYPE(v) == JDOM_NULL; }

bool jdom_get_bool(const struct jdom_value *v, bool *out)
{
    if (v == NULL || TYPE(v) != JDOM_BOOL) return false;
    *out = v->u.b;
    return true;
}

bool jdom_get_int64(const struct jdom_value *v, int64_t *out)
{
    if (v == NULL) return false;
    switch (TYPE(v)) {
        case JDOM_INT:
            *out = v->u.i;
            return true;
        case JDOM_DOUBLE: {
            double d = v->u.d;
            /* [-2^63, 2^63), and integral */
            if (d >= -9223372036854775808.0 && d < 9223372036854775808.0 &&
                (double)(int64_t)d == d) {
                *out = (int64_t)d;
                return true;
            }
            return false;
        }
        default:
            return false; /* JDOM_UINT is always above INT64_MAX */
    }
}

bool jdom_get_uint64(const struct jdom_value *v, uint64_t *out)
{
    if (v == NULL) return false;
    switch (TYPE(v)) {
        case JDOM_INT:
            if (v->u.i < 0) return false;
            *out = (uint64_t)v->u.i;
            return true;
        case JDOM_UINT:
            *out = v->u.u;
            return true;
        case JDOM_DOUBLE: {
            double d = v->u.d;
            /* [0, 2^64), and integral */
            if (d >= 0.0 && d < 18446744073709551616.0 && (double)(uint64_t)d == d) {
                *out = (uint64_t)d;
                return true;
            }
            return false;
        }
        default:
            return false;
    }
}

bool jdom_get_double(const struct jdom_value *v, double *out)
{
    if (v == NULL) return false;
    switch (TYPE(v)) {
        case JDOM_INT: *out = (double)v->u.i; return true;
        case JDOM_UINT: *out = (double)v->u.u; return true;
        case JDOM_DOUBLE: *out = v->u.d; return true;
        default: return false;
    }
}

int jdom_double_precision(const struct jdom_value *v)
{
    if (v == NULL || TYPE(v) != JDOM_DOUBLE) return -1;
    unsigned prec = (v->tag >> TAG_PREC_SHIFT) & TAG_PREC_MASK;
    return prec == PREC_NONE ? 0 : (int)prec;
}

const char *jdom_get_string(const struct jdom_value *v, size_t *len)
{
    if (v == NULL || TYPE(v) != JDOM_STRING) return NULL;
    if (len != NULL) *len = v->len;
    return v->u.s;
}

size_t jdom_array_size(const struct jdom_value *a)
{
    return a != NULL && TYPE(a) == JDOM_ARRAY ? a->len : 0;
}

const struct jdom_value *jdom_array_get(const struct jdom_value *a, size_t i)
{
    if (a == NULL || TYPE(a) != JDOM_ARRAY || i >= a->len) return NULL;
    return &a->u.items[i];
}

const struct jdom_value *jdom_array_begin(const struct jdom_value *a)
{
    return a != NULL && TYPE(a) == JDOM_ARRAY ? a->u.items : NULL;
}

const struct jdom_value *jdom_array_end(const struct jdom_value *a)
{
    if (a == NULL || TYPE(a) != JDOM_ARRAY || a->len == 0) return jdom_array_begin(a);
    return a->u.items + a->len;
}

size_t jdom_object_size(const struct jdom_value *o)
{
    return o != NULL && TYPE(o) == JDOM_OBJECT ? o->len : 0;
}

const struct jdom_value *jdom_object_getn(const struct jdom_value *o, const char *key,
                                          size_t key_len)
{
    if (o == NULL || TYPE(o) != JDOM_OBJECT || key == NULL) return NULL;
    const struct jdom_member *m = o->u.members;
    if (o->tag & TAG_LOOKUP_FIRST) {
        for (uint32_t i = 0; i < o->len; ++i) {
            if (m[i].key_len == key_len && memcmp(m[i].key, key, key_len) == 0) {
                return &m[i].value;
            }
        }
    } else {
        for (uint32_t i = o->len; i-- > 0;) {
            if (m[i].key_len == key_len && memcmp(m[i].key, key, key_len) == 0) {
                return &m[i].value;
            }
        }
    }
    return NULL;
}

const struct jdom_value *jdom_object_get(const struct jdom_value *o, const char *key)
{
    return key == NULL ? NULL : jdom_object_getn(o, key, strlen(key));
}

const struct jdom_member *jdom_object_begin(const struct jdom_value *o)
{
    return o != NULL && TYPE(o) == JDOM_OBJECT ? o->u.members : NULL;
}

const struct jdom_member *jdom_object_end(const struct jdom_value *o)
{
    if (o == NULL || TYPE(o) != JDOM_OBJECT || o->len == 0) return jdom_object_begin(o);
    return o->u.members + o->len;
}

/* ------------------------------------------------------- modifying documents */

struct jdom_doc *jdom_doc_new(unsigned flags)
{
    if (flags & ~JDOM_DUP_KEEP_FIRST) return NULL;
    struct jdom_doc *doc = (struct jdom_doc *)JDOM_MALLOC(sizeof(struct jdom_doc));
    if (doc == NULL) return NULL;
    memset(doc, 0, sizeof(*doc));
    doc->root.tag = JDOM_NULL;
    doc->flags = flags;
    doc->kind = DOC_OWNED;
    arena_init(&doc->arena);
    return doc;
}

static bool in_range(const void *p, const void *base, size_t size)
{
    uintptr_t a = (uintptr_t)p, b = (uintptr_t)base;
    return a >= b && a - b < size && size - (a - b) >= sizeof(struct jdom_value);
}

struct jdom_value *jdom_mut(struct jdom_doc *doc, const struct jdom_value *v)
{
    if (doc == NULL || v == NULL || doc->kind == DOC_BORROWED) return NULL;
    if (v == &doc->root) return &doc->root;
    if (doc->kind == DOC_CLONE && in_range(v, doc, doc->clone_bytes)) {
        return (struct jdom_value *)v;
    }
    for (const struct jdom_arena_block *b = doc->arena.head; b != NULL; b = b->next) {
        if (in_range(v, b->data, b->used)) return (struct jdom_value *)v;
    }
    return NULL;
}

/* the arguments of an edit are usable */
static bool editable(const struct jdom_doc *doc, const struct jdom_value *v)
{
    return doc != NULL && v != NULL && doc->kind != DOC_BORROWED;
}

/* strict UTF-8: no overlong forms, surrogates, or code points above U+10FFFF */
static bool utf8_valid(const char *str, size_t len)
{
    const unsigned char *s = (const unsigned char *)str;
    size_t i = 0;
    while (i < len) {
        unsigned char b = s[i];
        if (b < 0x80) {
            ++i;
            continue;
        }
        size_t n;
        unsigned char lo = 0x80, hi = 0xbf; /* the range of the second byte */
        if (b >= 0xc2 && b <= 0xdf) {
            n = 2;
        } else if (b >= 0xe0 && b <= 0xef) {
            n = 3;
            if (b == 0xe0) lo = 0xa0;
            if (b == 0xed) hi = 0x9f;
        } else if (b >= 0xf0 && b <= 0xf4) {
            n = 4;
            if (b == 0xf0) lo = 0x90;
            if (b == 0xf4) hi = 0x8f;
        } else {
            return false;
        }
        if (n > len - i || s[i + 1] < lo || s[i + 1] > hi) return false;
        for (size_t k = 2; k < n; ++k) {
            if ((s[i + k] & 0xc0) != 0x80) return false;
        }
        i += n;
    }
    return true;
}

/* a NUL-terminated copy of a key or string in doc's arena; NULL if invalid or out of memory */
static const char *doc_string(struct jdom_doc *doc, const char *s, size_t len)
{
    if (len > UINT32_MAX || (s == NULL && len != 0) || !utf8_valid(s, len)) return NULL;
    char *copy = (char *)arena_alloc(&doc->arena, len + 1, 1);
    if (copy == NULL) return NULL;
    if (len) memcpy(copy, s, len);
    copy[len] = 0;
    return copy;
}

static void set_scalar(struct jdom_value *v, uint32_t tag)
{
    v->tag = tag;
    v->len = 0;
    memset(&v->u, 0, sizeof(v->u));
}

bool jdom_set_null(struct jdom_doc *doc, struct jdom_value *v)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_NULL);
    return true;
}

bool jdom_set_bool(struct jdom_doc *doc, struct jdom_value *v, bool b)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_BOOL);
    v->u.b = b;
    return true;
}

bool jdom_set_int64(struct jdom_doc *doc, struct jdom_value *v, int64_t i)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_INT);
    v->u.i = i;
    return true;
}

bool jdom_set_uint64(struct jdom_doc *doc, struct jdom_value *v, uint64_t u)
{
    if (!editable(doc, v)) return false;
    if (u <= INT64_MAX) {
        set_scalar(v, JDOM_INT);
        v->u.i = (int64_t)u;
    } else {
        set_scalar(v, JDOM_UINT);
        v->u.u = u;
    }
    return true;
}

bool jdom_set_double(struct jdom_doc *doc, struct jdom_value *v, double d)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_DOUBLE | PREC_NONE << TAG_PREC_SHIFT);
    v->u.d = d;
    return true;
}

bool jdom_set_string(struct jdom_doc *doc, struct jdom_value *v, const char *s, size_t len)
{
    if (!editable(doc, v)) return false;
    const char *copy = doc_string(doc, s, len);
    if (copy == NULL) return false;
    set_scalar(v, JDOM_STRING);
    v->len = (uint32_t)len;
    v->u.s = copy;
    return true;
}

bool jdom_set_array(struct jdom_doc *doc, struct jdom_value *v)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_ARRAY);
    return true;
}

bool jdom_set_object(struct jdom_doc *doc, struct jdom_value *v)
{
    if (!editable(doc, v)) return false;
    set_scalar(v, JDOM_OBJECT | ((doc->flags & JDOM_DUP_KEEP_FIRST) ? TAG_LOOKUP_FIRST : 0));
    return true;
}

bool jdom_set_copy(struct jdom_doc *doc, struct jdom_value *v, const struct jdom_value *src)
{
    if (!editable(doc, v) || src == NULL) return false;
    struct clone_size sz = {0, 0, 0, 0, false};
    struct walk w;
    walk_init(&w);
    bool ok = clone_measure(src, JDOM_CLONE_ALL, &sz) && walk_reserve(&w, sz.max_stack);
    char *mem = NULL;
    if (ok && sz.values + sz.strings != 0) {
        mem = (char *)arena_alloc(&doc->arena, sz.values + sz.strings, alignof(struct jdom_member));
        ok = mem != NULL;
    }
    if (ok) {
        /* copy completely before replacing v: src may be inside v */
        struct jdom_value copy;
        struct clone_cursor c = {mem, mem ? mem + sz.values : NULL}; /* (NULL + 0 is undefined) */
        clone_copy(&copy, src, JDOM_CLONE_ALL, &c, &w);
        *v = copy;
    }
    walk_fini(&w);
    return ok;
}

static size_t capacity(const struct jdom_value *c)
{
    unsigned k = (c->tag >> TAG_CAP_SHIFT) & TAG_CAP_MASK;
    return k ? (size_t)1 << k : c->len;
}

/* room for need children in container c (elem bytes each), moving them if necessary */
static bool reserve_children(struct jdom_doc *doc, struct jdom_value *c, size_t need, size_t elem)
{
    if (need <= capacity(c)) return true;
    if (need > UINT32_MAX) return false;
    size_t cap = 4;
    unsigned k = 2;
    while (cap < need && k < TAG_CAP_MAX_LOG2) {
        cap <<= 1;
        ++k;
    }
    if (cap < need) {
        cap = need; /* over 2^31 entries: exactly sized */
        k = 0;
    }
    if (cap > SIZE_MAX / elem) return false;
    void *mem = arena_alloc(&doc->arena, cap * elem, alignof(struct jdom_member));
    if (mem == NULL) return false;
    if (c->len) memcpy(mem, TYPE(c) == JDOM_ARRAY ? (const void *)c->u.items : (const void *)c->u.members,
                       (size_t)c->len * elem);
    if (TYPE(c) == JDOM_ARRAY) {
        c->u.items = (const struct jdom_value *)mem;
    } else {
        c->u.members = (const struct jdom_member *)mem;
    }
    c->tag = (c->tag & ~(TAG_CAP_MASK << TAG_CAP_SHIFT)) | (uint32_t)k << TAG_CAP_SHIFT;
    return true;
}

struct jdom_value *jdom_array_insert(struct jdom_doc *doc, struct jdom_value *a, size_t i)
{
    if (!editable(doc, a) || TYPE(a) != JDOM_ARRAY || i > a->len) return NULL;
    if (!reserve_children(doc, a, (size_t)a->len + 1, sizeof(struct jdom_value))) return NULL;
    struct jdom_value *items = (struct jdom_value *)a->u.items; /* the document's own memory */
    memmove(items + i + 1, items + i, (a->len - i) * sizeof(struct jdom_value));
    set_scalar(&items[i], JDOM_NULL);
    ++a->len;
    return &items[i];
}

struct jdom_value *jdom_array_append(struct jdom_doc *doc, struct jdom_value *a)
{
    return a == NULL ? NULL : jdom_array_insert(doc, a, a->len);
}

bool jdom_array_remove(struct jdom_doc *doc, struct jdom_value *a, size_t i)
{
    if (!editable(doc, a) || TYPE(a) != JDOM_ARRAY || i >= a->len) return false;
    struct jdom_value *items = (struct jdom_value *)a->u.items;
    memmove(items + i, items + i + 1, (a->len - i - 1) * sizeof(struct jdom_value));
    --a->len;
    return true;
}

struct jdom_value *jdom_object_addn(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                                    size_t key_len)
{
    if (!editable(doc, o) || TYPE(o) != JDOM_OBJECT || key == NULL) return NULL;
    const char *copy = doc_string(doc, key, key_len);
    if (copy == NULL) return NULL;
    if (!reserve_children(doc, o, (size_t)o->len + 1, sizeof(struct jdom_member))) return NULL;
    struct jdom_member *m = (struct jdom_member *)o->u.members + o->len++;
    m->key = copy;
    m->key_len = (uint32_t)key_len;
    set_scalar(&m->value, JDOM_NULL);
    return &m->value;
}

struct jdom_value *jdom_object_add(struct jdom_doc *doc, struct jdom_value *o, const char *key)
{
    return key == NULL ? NULL : jdom_object_addn(doc, o, key, strlen(key));
}

struct jdom_value *jdom_object_putn(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                                    size_t key_len)
{
    if (!editable(doc, o) || TYPE(o) != JDOM_OBJECT || key == NULL) return NULL;
    /* a member of o, which is the document's own (modifiable) memory */
    struct jdom_value *found = (struct jdom_value *)jdom_object_getn(o, key, key_len);
    return found != NULL ? found : jdom_object_addn(doc, o, key, key_len);
}

struct jdom_value *jdom_object_put(struct jdom_doc *doc, struct jdom_value *o, const char *key)
{
    return key == NULL ? NULL : jdom_object_putn(doc, o, key, strlen(key));
}

size_t jdom_object_removen(struct jdom_doc *doc, struct jdom_value *o, const char *key,
                           size_t key_len)
{
    if (!editable(doc, o) || TYPE(o) != JDOM_OBJECT || key == NULL) return 0;
    struct jdom_member *m = (struct jdom_member *)o->u.members;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < o->len; ++i) {
        if (m[i].key_len == key_len && memcmp(m[i].key, key, key_len) == 0) continue;
        if (kept != i) m[kept] = m[i];
        ++kept;
    }
    size_t removed = o->len - kept;
    o->len = kept;
    return removed;
}

size_t jdom_object_remove(struct jdom_doc *doc, struct jdom_value *o, const char *key)
{
    return key == NULL ? 0 : jdom_object_removen(doc, o, key, strlen(key));
}

bool jdom_object_remove_at(struct jdom_doc *doc, struct jdom_value *o, size_t i)
{
    if (!editable(doc, o) || TYPE(o) != JDOM_OBJECT || i >= o->len) return false;
    struct jdom_member *m = (struct jdom_member *)o->u.members;
    memmove(m + i, m + i + 1, (o->len - i - 1) * sizeof(struct jdom_member));
    --o->len;
    return true;
}

/* ------------------------------------------------------------ JSON Pointer */

/* does the escaped pointer token tok match key? (the escapes are already validated) */
static bool token_matches(const char *tok, size_t tok_len, const char *key, size_t key_len)
{
    size_t i = 0, j = 0;
    while (i < tok_len) {
        char ch = tok[i];
        if (ch == '~') {
            ch = tok[i + 1] == '0' ? '~' : '/';
            i += 2;
        } else {
            ++i;
        }
        if (j == key_len || key[j] != ch) return false;
        ++j;
    }
    return j == key_len;
}

static const struct jdom_value *pointer_step(const struct jdom_value *v, const char *tok,
                                             size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        if (tok[i] == '~' && (i + 1 == len || (tok[i + 1] != '0' && tok[i + 1] != '1'))) {
            return NULL; /* malformed escape */
        }
    }
    if (TYPE(v) == JDOM_OBJECT) {
        const struct jdom_member *m = v->u.members;
        if (v->tag & TAG_LOOKUP_FIRST) {
            for (uint32_t i = 0; i < v->len; ++i) {
                if (token_matches(tok, len, m[i].key, m[i].key_len)) return &m[i].value;
            }
        } else {
            for (uint32_t i = v->len; i-- > 0;) {
                if (token_matches(tok, len, m[i].key, m[i].key_len)) return &m[i].value;
            }
        }
        return NULL;
    }
    if (TYPE(v) == JDOM_ARRAY) {
        /* canonical decimal: 0, or a nonzero digit followed by digits */
        if (len == 0 || (tok[0] == '0' && len > 1)) return NULL;
        size_t idx = 0;
        for (size_t i = 0; i < len; ++i) {
            if (tok[i] < '0' || tok[i] > '9') return NULL;
            if (idx > (SIZE_MAX - 9) / 10) return NULL;
            idx = idx * 10 + (size_t)(tok[i] - '0');
        }
        return idx < v->len ? &v->u.items[idx] : NULL;
    }
    return NULL;
}

const struct jdom_value *jdom_pointern(const struct jdom_value *root, const char *ptr,
                                       size_t len)
{
    if (root == NULL || ptr == NULL) return NULL;
    if (len == 0) return root;
    if (ptr[0] != '/') return NULL;
    const struct jdom_value *v = root;
    size_t pos = 1;
    for (;;) {
        size_t end = pos;
        while (end < len && ptr[end] != '/') ++end;
        v = pointer_step(v, ptr + pos, end - pos);
        if (v == NULL || end == len) return v;
        pos = end + 1;
    }
}

const struct jdom_value *jdom_pointer(const struct jdom_value *root, const char *ptr)
{
    return ptr == NULL ? NULL : jdom_pointern(root, ptr, strlen(ptr));
}

/* ------------------------------------------------------------------ writer */

/* writer stack entries */
#define WS_OBJECT 1u
#define WS_ENTRIES 2u

static bool w_fail(struct jdom_writer_impl *w)
{
    w->ok = false;
    return false;
}

static void w_flush(struct jdom_writer_impl *w)
{
    if (w->ok && w->n != 0) w->ok = w->out(w->cargo, w->buf, w->n);
    w->n = 0;
}

static void w_put(struct jdom_writer_impl *w, const char *s, size_t n)
{
    if (n > sizeof(w->buf) - w->n) {
        w_flush(w);
        if (n > sizeof(w->buf)) {
            if (w->ok) w->ok = w->out(w->cargo, s, n);
            return;
        }
    }
    memcpy(w->buf + w->n, s, n);
    w->n += n;
}

static void w_char(struct jdom_writer_impl *w, char c)
{
    if (w->n == sizeof(w->buf)) w_flush(w);
    w->buf[w->n++] = c;
}

static void w_line_break(struct jdom_writer_impl *w)
{
    if (w->flags & JDOM_WRITE_CRLF) w_char(w, '\r');
    w_char(w, '\n');
}

/* in indented output, a line break and the indentation for depth */
static void w_indent(struct jdom_writer_impl *w, unsigned depth)
{
    unsigned indent = w->flags & JDOM_WRITE_INDENT_MASK;
    if (indent == 0) return;
    w_line_break(w);
    static const char spaces[] = "                                                                ";
    static const char tabs[] = "\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t\t";
    const char *fill = spaces;
    size_t total, chunk = sizeof(spaces) - 1;
    if (indent == JDOM_WRITE_TABS) {
        fill = tabs;
        chunk = sizeof(tabs) - 1;
        total = depth;
    } else {
        total = (size_t)depth * (indent > 8 ? 8 : indent);
    }
    while (total > 0) {
        size_t k = total < chunk ? total : chunk;
        w_put(w, fill, k);
        total -= k;
    }
}

static const char hex_digits[] = "0123456789abcdef";

static void w_u_escape(struct jdom_writer_impl *w, unsigned c)
{
    char e[6] = {'\\', 'u', hex_digits[(c >> 12) & 0xf], hex_digits[(c >> 8) & 0xf],
                 hex_digits[(c >> 4) & 0xf], hex_digits[c & 0xf]};
    w_put(w, e, 6);
}

/* decode one UTF-8 sequence (jdom strings are valid UTF-8); returns its length */
static size_t utf8_decode(const unsigned char *s, size_t avail, uint32_t *cp)
{
    unsigned char b = s[0];
    size_t n = b < 0xe0 ? 2 : b < 0xf0 ? 3 : 4;
    if (b < 0xc2 || b > 0xf4 || n > avail) {
        *cp = 0xfffd;
        return 1;
    }
    uint32_t c = b & (0x7f >> n);
    for (size_t i = 1; i < n; ++i) {
        if ((s[i] & 0xc0) != 0x80) {
            *cp = 0xfffd;
            return i;
        }
        c = (c << 6) | (s[i] & 0x3f);
    }
    *cp = c;
    return n;
}

/* a string's quoted, escaped form (s is valid UTF-8) */
static void w_string(struct jdom_writer_impl *w, const char *s, size_t len)
{
    const unsigned char *p = (const unsigned char *)s;
    unsigned flags = w->flags;
    w_char(w, '"');
    size_t run = 0; /* bytes copied as is, not yet written */
    for (size_t i = 0; i < len;) {
        unsigned char c = p[i];
        bool plain;
        if (c >= 0x20 && c < 0x80) {
            plain = c != '"' && c != '\\' &&
                    !(c == '/' && (flags & JDOM_WRITE_ESCAPE_SLASH)) &&
                    !((c == '<' || c == '>' || c == '&') && (flags & JDOM_WRITE_ESCAPE_HTML));
        } else if (c >= 0x80) {
            plain = !(flags & JDOM_WRITE_ASCII) &&
                    !(c == 0xe2 && (flags & JDOM_WRITE_ESCAPE_JS) && i + 2 < len &&
                      p[i + 1] == 0x80 && (p[i + 2] == 0xa8 || p[i + 2] == 0xa9));
        } else {
            plain = false;
        }
        if (plain) {
            ++run;
            ++i;
            continue;
        }
        w_put(w, s + i - run, run);
        run = 0;
        size_t width = 1;
        switch (c) {
            case '"': w_put(w, "\\\"", 2); break;
            case '\\': w_put(w, "\\\\", 2); break;
            case '/': w_put(w, "\\/", 2); break;
            case '\b': w_put(w, "\\b", 2); break;
            case '\f': w_put(w, "\\f", 2); break;
            case '\n': w_put(w, "\\n", 2); break;
            case '\r': w_put(w, "\\r", 2); break;
            case '\t': w_put(w, "\\t", 2); break;
            default:
                if (c < 0x80) {
                    w_u_escape(w, c); /* control characters, < > & */
                } else {
                    uint32_t cp;
                    width = utf8_decode(p + i, len - i, &cp);
                    if (cp >= 0x10000) {
                        cp -= 0x10000;
                        w_u_escape(w, 0xd800 + (cp >> 10));
                        w_u_escape(w, 0xdc00 + (cp & 0x3ff));
                    } else {
                        w_u_escape(w, cp);
                    }
                }
                break;
        }
        i += width;
    }
    w_put(w, s + len - run, run);
    w_char(w, '"');
}

/* decimal digits of u, ending at end; returns the first */
static char *format_u64(char *end, uint64_t u)
{
    do {
        *--end = (char)('0' + u % 10);
        u /= 10;
    } while (u != 0);
    return end;
}

static void w_int64(struct jdom_writer_impl *w, int64_t i)
{
    char num[24];
    char *end = num + sizeof(num);
    char *p = format_u64(end, i < 0 ? 0 - (uint64_t)i : (uint64_t)i);
    if (i < 0) *--p = '-';
    w_put(w, p, (size_t)(end - p));
}

static void w_uint64(struct jdom_writer_impl *w, uint64_t u)
{
    char num[24];
    char *end = num + sizeof(num);
    char *p = format_u64(end, u);
    w_put(w, p, (size_t)(end - p));
}

/* %.*g, in the current locale */
static void format_g(char *num, size_t size, int prec, double d)
{
    snprintf(num, size, "%.*g", prec, d);
}

static const double exact_pow10[23] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                       1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                       1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};

/*
 * printf's %.*g (with '.' for the decimal point) for a finite, nonzero d and
 * precision P <= 15, without printf; 0 if this can't be sure of the answer
 * (the caller then uses printf).
 *
 * %.Pg prints the P-digit decimal nearest d. With P <= 15 (DBL_DIG), P-digit
 * decimals are further apart than doubles, so if some P-digit decimal reads
 * back as d, it is that nearest one. So: estimate M = |d| * 10^k (M of P
 * digits), and check that M / 10^k reads back as |d|. Both operands are exact
 * (M < 2^53, |k| <= 22), so that one division (or multiplication) is
 * correctly rounded, and the check is exact.
 */
static size_t fast_g(char *out, double d, int P)
{
    static const uint64_t ipow10[16] = {1u,
                                        10u,
                                        100u,
                                        1000u,
                                        10000u,
                                        100000u,
                                        1000000u,
                                        10000000u,
                                        100000000u,
                                        1000000000u,
                                        10000000000u,
                                        100000000000u,
                                        1000000000000u,
                                        10000000000000u,
                                        100000000000000u,
                                        1000000000000000u};
    double a = fabs(d);
    int e10 = (int)floor(log10(a)); /* the decimal exponent, give or take one */
    uint64_t m = 0;
    int k = 0;
    bool found = false;
    for (int tries = 0; tries < 3 && !found; ++tries) {
        k = P - 1 - e10;
        if (k > 22 || k < -22) return 0;
        double x = k >= 0 ? a * exact_pow10[k] : a / exact_pow10[-k];
        if (!(x < 1e16)) return 0;
        m = (uint64_t)(x + 0.5);
        if (m >= ipow10[P]) {
            ++e10;
        } else if (m < ipow10[P - 1]) {
            --e10;
        } else {
            found = true;
        }
    }
    if (!found) return 0;
    double back = k >= 0 ? (double)m / exact_pow10[k] : (double)m * exact_pow10[-k];
    if (back != a) return 0;
    /* the P digits of m, without trailing zeros (as %g drops them) */
    char digits[16];
    for (int i = P; i-- > 0;) {
        digits[i] = (char)('0' + m % 10);
        m /= 10;
    }
    int n = P;
    while (n > 1 && digits[n - 1] == '0') --n;
    char *o = out;
    if (d < 0) *o++ = '-';
    if (e10 < -4 || e10 >= P) {
        /* d.ddde+XX */
        *o++ = digits[0];
        if (n > 1) {
            *o++ = '.';
            memcpy(o, digits + 1, (size_t)(n - 1));
            o += n - 1;
        }
        *o++ = 'e';
        *o++ = e10 < 0 ? '-' : '+';
        int x = e10 < 0 ? -e10 : e10;
        if (x >= 100) *o++ = (char)('0' + x / 100);
        *o++ = (char)('0' + x / 10 % 10);
        *o++ = (char)('0' + x % 10);
    } else if (e10 >= 0) {
        /* ddd.ddd: e10 + 1 integer digits */
        for (int i = 0; i <= e10; ++i) *o++ = i < n ? digits[i] : '0';
        if (n > e10 + 1) {
            *o++ = '.';
            memcpy(o, digits + e10 + 1, (size_t)(n - e10 - 1));
            o += n - e10 - 1;
        }
    } else {
        /* 0.000ddd */
        *o++ = '0';
        *o++ = '.';
        for (int i = -1; i > e10; --i) *o++ = '0';
        memcpy(o, digits, (size_t)n);
        o += n;
    }
    *o = 0;
    return (size_t)(o - out);
}

/*
 * A double, in a form that reads back as a double whatever the C locale.
 * prec is the recorded precision (0-17), or PREC_NONE for the shortest
 * round-trip form. Returns false for a NaN or infinity under
 * JDOM_WRITE_NONFINITE_ERROR.
 */
static bool w_double(struct jdom_writer_impl *w, double d, unsigned prec)
{
    if (!isfinite(d)) {
        switch (w->flags & JDOM_WRITE_NONFINITE_MASK) {
            case JDOM_WRITE_NONFINITE_ERROR: return false;
            case JDOM_WRITE_NONFINITE_JSON5:
                if (isnan(d)) w_put(w, "NaN", 3);
                else if (d > 0) w_put(w, "Infinity", 8);
                else w_put(w, "-Infinity", 9);
                return true;
            default: w_put(w, "null", 4); return true; /* strict JSON has no NaN or Infinity */
        }
    }
    bool shortest = prec == PREC_NONE || (w->flags & JDOM_WRITE_SHORTEST);
    int p = shortest ? 15 : prec < 1 ? 1 : prec > 17 ? 17 : (int)prec;
    /* integers below 10^15: %.*g prints them without an exponent when they have
     * at most p digits, and so does this (the shortest form starts at 15) */
    if (d > -1e15 && d < 1e15 && d == (double)(int64_t)d && !(d == 0 && signbit(d))) {
        int64_t i = (int64_t)d;
        uint64_t mag = i < 0 ? 0 - (uint64_t)i : (uint64_t)i;
        int digits = 1;
        for (uint64_t m = mag; m >= 10; m /= 10) ++digits;
        if (digits <= p) {
            w_int64(w, i);
            w_put(w, ".0", 2);
            return true;
        }
    }
    char num[40];
    if (d != 0 && p <= 15) {
        /* (for shortest: if 15 digits read back, %.15g is the answer) */
        size_t n = fast_g(num, d, p);
        if (n != 0) {
            w_put(w, num, n);
            if (memchr(num, '.', n) == NULL && memchr(num, 'e', n) == NULL) w_put(w, ".0", 2);
            return true;
        }
    }
    format_g(num, sizeof(num), p, d);
    if (shortest) {
        /* the first of 15, 16, 17 digits that reads back exactly (17 always
         * does); strtod reads the same locale's decimal point */
        while (p < 17 && strtod(num, NULL) != d) format_g(num, sizeof(num), ++p, d);
    }
    /* the locale's decimal point (e.g. ',') becomes '.' */
    const char *dp = w->decimal_point;
    if (!(dp[0] == '.' && dp[1] == 0)) {
        size_t dpl = strlen(dp);
        char *q = dpl ? strstr(num, dp) : NULL;
        if (q != NULL) {
            *q = '.';
            memmove(q + 1, q + dpl, strlen(q + dpl) + 1);
        }
    }
    size_t n = strlen(num);
    w_put(w, num, n);
    if (memchr(num, '.', n) == NULL && memchr(num, 'e', n) == NULL) {
        w_put(w, ".0", 2); /* 1.0, not 1 (an integer) */
    }
    return true;
}

void jdom_writer_init(struct jdom_writer *pub, unsigned flags, jdom_write_cb out, void *cargo)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    memset(w, 0, offsetof(struct jdom_writer_impl, buf));
    w->out = out;
    w->cargo = cargo;
    w->flags = flags;
    /* reserved bits, or the unused NONFINITE value, fail every call */
    w->ok = out != NULL && (flags & ~JDOM_WRITE_KNOWN_FLAGS) == 0 &&
            (flags & JDOM_WRITE_NONFINITE_MASK) != JDOM_WRITE_NONFINITE_MASK;
    w->stack = w->stack_inline;
    w->stack_cap = JDOM_WRITER_INLINE_STACK;
    /* the locale's decimal point, looked up once */
    const char *dp = localeconv()->decimal_point;
    size_t dpl = dp ? strlen(dp) : 0;
    if (dpl == 0 || dpl >= sizeof(w->decimal_point)) {
        dp = ".";
        dpl = 1;
    }
    memcpy(w->decimal_point, dp, dpl + 1);
}

/* before any value: check the structure, and write the separator */
static bool w_before_value(struct jdom_writer_impl *w)
{
    if (!w->ok) return false;
    if (w->depth == 0) return w->done ? w_fail(w) : true;
    uint8_t *top = &w->stack[w->depth - 1];
    if (*top & WS_OBJECT) {
        if (!w->after_key) return w_fail(w);
        w->after_key = false;
        return true;
    }
    if (*top & WS_ENTRIES) w_char(w, ',');
    *top |= WS_ENTRIES;
    w_indent(w, w->depth);
    return true;
}

/* after a complete value (a scalar, or a container's end) */
static bool w_after_value(struct jdom_writer_impl *w)
{
    if (w->depth == 0) {
        w->done = true;
        if (w->flags & JDOM_WRITE_FINAL_NEWLINE) w_line_break(w);
    }
    return w->ok;
}

static bool w_begin(struct jdom_writer_impl *w, uint8_t type)
{
    if (!w_before_value(w)) return false;
    if (w->depth == w->stack_cap) {
        if (w->stack_cap > UINT_MAX / 2) return w_fail(w);
        unsigned cap = w->stack_cap * 2;
        uint8_t *stack;
        if (w->stack == w->stack_inline) {
            stack = (uint8_t *)JDOM_MALLOC(cap);
            if (stack != NULL) memcpy(stack, w->stack_inline, w->depth);
        } else {
            stack = (uint8_t *)JDOM_REALLOC(w->stack, cap);
        }
        if (stack == NULL) return w_fail(w);
        w->stack = stack;
        w->stack_cap = cap;
    }
    w->stack[w->depth++] = type;
    w_char(w, type & WS_OBJECT ? '{' : '[');
    return w->ok;
}

static bool w_end(struct jdom_writer_impl *w, uint8_t type)
{
    if (!w->ok) return false;
    if (w->depth == 0 || (w->stack[w->depth - 1] & WS_OBJECT) != type || w->after_key) {
        return w_fail(w);
    }
    bool entries = w->stack[--w->depth] & WS_ENTRIES;
    if (entries) w_indent(w, w->depth);
    w_char(w, type & WS_OBJECT ? '}' : ']');
    return w_after_value(w);
}

bool jdom_writer_begin_array(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    return w && w_begin(w, 0);
}
bool jdom_writer_end_array(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    return w && w_end(w, 0);
}
bool jdom_writer_begin_object(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    return w && w_begin(w, WS_OBJECT);
}
bool jdom_writer_end_object(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    return w && w_end(w, WS_OBJECT);
}

/* a key that is already known to be valid UTF-8 */
static bool w_key(struct jdom_writer_impl *w, const char *key, size_t len)
{
    if (!w->ok) return false;
    if (w->depth == 0 || !(w->stack[w->depth - 1] & WS_OBJECT) || w->after_key) {
        return w_fail(w);
    }
    uint8_t *top = &w->stack[w->depth - 1];
    if (*top & WS_ENTRIES) w_char(w, ',');
    *top |= WS_ENTRIES;
    w_indent(w, w->depth);
    w_string(w, key, len);
    if (w->flags & JDOM_WRITE_INDENT_MASK) w_put(w, ": ", 2);
    else w_char(w, ':');
    w->after_key = true;
    return w->ok;
}

bool jdom_writer_key(struct jdom_writer *pub, const char *key, size_t len)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL) return false;
    if ((key == NULL && len != 0) || !utf8_valid(key, len)) return w_fail(w);
    return w_key(w, key, len);
}

bool jdom_writer_null(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL || !w_before_value(w)) return false;
    w_put(w, "null", 4);
    return w_after_value(w);
}

bool jdom_writer_bool(struct jdom_writer *pub, bool b)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL || !w_before_value(w)) return false;
    if (b) w_put(w, "true", 4);
    else w_put(w, "false", 5);
    return w_after_value(w);
}

bool jdom_writer_int64(struct jdom_writer *pub, int64_t i)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL || !w_before_value(w)) return false;
    w_int64(w, i);
    return w_after_value(w);
}

bool jdom_writer_uint64(struct jdom_writer *pub, uint64_t u)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL || !w_before_value(w)) return false;
    w_uint64(w, u);
    return w_after_value(w);
}

bool jdom_writer_double(struct jdom_writer *pub, double d)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL || !w_before_value(w)) return false;
    if (!w_double(w, d, PREC_NONE)) return w_fail(w);
    return w_after_value(w);
}

bool jdom_writer_string(struct jdom_writer *pub, const char *s, size_t len)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL) return false;
    if ((s == NULL && len != 0) || !utf8_valid(s, len)) return w_fail(w);
    if (!w_before_value(w)) return false;
    w_string(w, s, len);
    return w_after_value(w);
}

/* a scalar from a tree, or the start of a container */
static bool w_tree_value(struct jdom_writer_impl *w, const struct jdom_value *v)
{
    switch (TYPE(v)) {
        case JDOM_ARRAY: return w_begin(w, 0);
        case JDOM_OBJECT: return w_begin(w, WS_OBJECT);
        case JDOM_BOOL:
            if (!w_before_value(w)) return false;
            if (v->u.b) w_put(w, "true", 4);
            else w_put(w, "false", 5);
            return w_after_value(w);
        case JDOM_INT:
            if (!w_before_value(w)) return false;
            w_int64(w, v->u.i);
            return w_after_value(w);
        case JDOM_UINT:
            if (!w_before_value(w)) return false;
            w_uint64(w, v->u.u);
            return w_after_value(w);
        case JDOM_DOUBLE:
            if (!w_before_value(w)) return false;
            if (!w_double(w, v->u.d, (v->tag >> TAG_PREC_SHIFT) & TAG_PREC_MASK)) return w_fail(w);
            return w_after_value(w);
        case JDOM_STRING:
            if (!w_before_value(w)) return false;
            w_string(w, v->u.s, v->len);
            return w_after_value(w);
        default:
            if (!w_before_value(w)) return false;
            w_put(w, "null", 4);
            return w_after_value(w);
    }
}

/* JDOM_WRITE_SORT_KEYS: a member and its position, ordered by key, then position */
struct sort_entry {
    const struct jdom_member *m;
    size_t pos;
};

static int sort_compare(const void *a, const void *b)
{
    const struct sort_entry *x = a, *y = b;
    size_t n = x->m->key_len < y->m->key_len ? x->m->key_len : y->m->key_len;
    int c = n ? memcmp(x->m->key, y->m->key, n) : 0;
    if (c != 0) return c;
    if (x->m->key_len != y->m->key_len) return x->m->key_len < y->m->key_len ? -1 : 1;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

struct sort_buffer {
    struct sort_entry *e;
    size_t n, cap;
};

/* append object o's members to sb, sorted; false if out of memory */
static bool sort_members(struct sort_buffer *sb, const struct jdom_value *o)
{
    if (o->len == 0) return true; /* (sb->e may be NULL, and NULL + 0 is undefined) */
    size_t need = sb->n + o->len;
    if (need > sb->cap) {
        size_t cap = sb->cap * 2 > need ? sb->cap * 2 : need;
        if (cap > SIZE_MAX / sizeof(struct sort_entry)) return false;
        struct sort_entry *e =
            (struct sort_entry *)JDOM_REALLOC(sb->e, cap * sizeof(struct sort_entry));
        if (e == NULL) return false;
        sb->e = e;
        sb->cap = cap;
    }
    for (uint32_t i = 0; i < o->len; ++i) {
        sb->e[sb->n + i].m = &o->u.members[i];
        sb->e[sb->n + i].pos = i;
    }
    qsort(sb->e + sb->n, o->len, sizeof(struct sort_entry), sort_compare);
    sb->n = need;
    return true;
}

bool jdom_writer_value(struct jdom_writer *pub, const struct jdom_value *v)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL) return false;
    if (v == NULL) return w_fail(w);
    bool sort = (w->flags & JDOM_WRITE_SORT_KEYS) != 0;
    struct sort_buffer sb = {NULL, 0, 0};
    struct walk walk;
    walk_init(&walk);
    /* each frame's dst is its first entry in sb, as an offset (sorted objects) */
    bool ok = w_tree_value(w, v);
    bool container = TYPE(v) == JDOM_ARRAY || TYPE(v) == JDOM_OBJECT;
    if (ok && container) {
        size_t base = sb.n;
        ok = (!sort || TYPE(v) != JDOM_OBJECT || sort_members(&sb, v)) &&
             walk_push(&walk, v, (void *)(uintptr_t)base);
    }
    while (ok && walk.n != 0) {
        struct walk_frame *f = &walk.f[walk.n - 1];
        const struct jdom_value *c = f->v;
        if (f->i == c->len) {
            ok = w_end(w, TYPE(c) == JDOM_OBJECT ? WS_OBJECT : 0);
            if (sort && TYPE(c) == JDOM_OBJECT) sb.n = (size_t)(uintptr_t)f->dst;
            --walk.n;
            continue;
        }
        uint32_t i = f->i++;
        const struct jdom_value *child;
        if (TYPE(c) == JDOM_ARRAY) {
            child = &c->u.items[i];
        } else {
            const struct jdom_member *m =
                sort ? sb.e[(size_t)(uintptr_t)f->dst + i].m : &c->u.members[i];
            if (!w_key(w, m->key, m->key_len)) break;
            child = &m->value;
        }
        ok = w_tree_value(w, child);
        if (ok && (TYPE(child) == JDOM_ARRAY || TYPE(child) == JDOM_OBJECT)) {
            size_t base = sb.n;
            ok = (!sort || TYPE(child) != JDOM_OBJECT || sort_members(&sb, child)) &&
                 walk_push(&walk, child, (void *)(uintptr_t)base);
        }
    }
    walk_fini(&walk);
    JDOM_FREE(sb.e);
    if (!ok) w->ok = false;
    return w->ok;
}

bool jdom_writer_finish(struct jdom_writer *pub)
{
    struct jdom_writer_impl *w = jdom_writer_impl(pub);
    if (w == NULL) return false;
    w_flush(w);
    if (w->stack != w->stack_inline) JDOM_FREE(w->stack);
    w->stack = w->stack_inline;
    w->stack_cap = JDOM_WRITER_INLINE_STACK;
    bool ok = w->ok && w->done && w->depth == 0;
    w->ok = false; /* finished: no more writing */
    return ok;
}

bool jdom_write(const struct jdom_value *v, unsigned flags, jdom_write_cb out, void *cargo)
{
    if (v == NULL) return false;
    struct jdom_writer w;
    jdom_writer_init(&w, flags, out, cargo);
    jdom_writer_value(&w, v);
    return jdom_writer_finish(&w);
}

struct string_out {
    char *buf;
    size_t sz, cap;
};

static bool string_append(void *cargo, const char *bytes, size_t n)
{
    struct string_out *so = cargo;
    if (n + 1 > so->cap - so->sz) {
        size_t cap = so->cap * 2 + n + 1;
        char *tmp = (char *)JDOM_REALLOC(so->buf, cap);
        if (tmp == NULL) return false;
        so->buf = tmp;
        so->cap = cap;
    }
    memcpy(so->buf + so->sz, bytes, n);
    so->sz += n;
    return true;
}

char *jdom_write_string(const struct jdom_value *v, unsigned flags, size_t *len)
{
    struct string_out so = {NULL, 0, 0};
    if (!jdom_write(v, flags, string_append, &so) || !string_append(&so, "", 0)) {
        JDOM_FREE(so.buf);
        return NULL;
    }
    so.buf[so.sz] = 0; /* string_append always leaves room for this */
    if (len != NULL) *len = so.sz;
    return so.buf;
}

void jdom_free(void *p) { JDOM_FREE(p); }
