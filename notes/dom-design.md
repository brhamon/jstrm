# jdom: a DOM library layered on jstrm (design, revision 6)

Status: implemented through revision 6. Revision 5 (modifiable documents
and writer options) has its sections marked **(rev 5)**; revision 6
(callbacks at paths, replacing the per-document callback) is
[Matches (rev 6)](#matches-callbacks-at-paths-rev-6).

Decisions so far:

- name `jdom`
- documents are borrowed; callers copy what they keep, using `jdom_clone`
- duplicate-key policy chosen by option bits; the default is RFC 8259
  behavior (keep all, look up the last occurrence)
- clone depth limit: deeper containers become `null`, which is counted and
  marked
- one `unsigned` for both libraries' flags, split at bit 16
- the writer is included
- same directory as jstrm, separate archive
- (rev 5) owned documents can be modified in place and built from
  scratch, with the same value layout and the same read-only accessors
- (rev 5) writer options are all bits of one `unsigned`; there is
  no options struct

Revision 5 at a glance:

| Area | Change |
|---|---|
| Modifying | `jdom_doc_new`, `jdom_mut`, setters, array and object edits, deep copy between documents |
| Layout | unchanged 16-byte values; 6 spare tag bits record a container's capacity |
| Writer | indentation width or tabs, sorted keys, shortest round-trip doubles, NaN/Infinity policy, escaping options, CRLF, trailing newline |
| Writer internals | iterative (no recursion), locale lookup once per call, integer and digit formatting without `snprintf` |
| Streaming writer | `jdom_writer`: emit JSON from calls, with no tree, sharing the formatting code (optional; see Open questions) |

## Goals

- Build an in-memory tree from jstrm's SAX events, for programs that want to
  navigate a document rather than react to a stream.
- Keep the streaming style. jdom calls back once per completed document (an
  object, array, or scalar at the top level of the input). A blocking
  interface that returns every document is a small wrapper on top of that.
- Keep jstrm's other properties: input split anywhere, no recursion in
  parsing, bounded nesting, allocator hooks, every jstrm extension flag.
- Compact and cache-friendly: few allocations, contiguous storage, one call
  frees a whole document.
- Read-only access by default: accessors return `const` pointers into the
  document; whatever a caller needs to own, it clones. (rev 5) An owned
  document can also be modified, through a separate, explicit set of calls.
- Typed, NULL-safe accessors, so lookups chain without checks at every step.
- JSON Pointer (RFC 6901) lookup.

Non-goals for this release: preserving number text exactly, preserving
whitespace and comments, schema validation, JSON Patch (RFC 6902; it can be
built on the modification calls later).

## Layering

```
application
   |  jdom.h: jdom_parser_*, jdom_parse*, accessors, pointer, clone, writer
jdom (libjdom.a)        builds trees from SAX events; arena; accessors
   |  jstrm.h: jstrm_init/update/finish, struct jstrm_sax, jstrm_position
jstrm (libjstrm.a)
```

jdom is an ordinary jstrm client. jstrm needs one small addition, which is
generally useful anyway:

```c
/* Position of the character being processed: valid inside a callback. */
void jstrm_position(const struct jstrm *self, size_t *ofs, size_t *line, size_t *col);
```

jdom uses it to report positions for errors it detects itself (duplicate
keys, a container over the size limit). jstrm records the current offset
already; this just exposes it.

## Data model

Eight value types, the same as jstrm's callbacks:

| type              | payload                                   |
|-------------------|-------------------------------------------|
| `JDOM_NULL`       | -                                         |
| `JDOM_BOOL`       | `bool`                                    |
| `JDOM_INT`        | `int64_t`                                 |
| `JDOM_UINT`       | `uint64_t` (only values above INT64_MAX)  |
| `JDOM_DOUBLE`     | `double`, plus jstrm's precision (0-17)   |
| `JDOM_STRING`     | UTF-8 bytes, length, NUL-terminated       |
| `JDOM_ARRAY`      | contiguous elements                       |
| `JDOM_OBJECT`     | contiguous members (key + value), in input order |

`jdom_type(NULL)` returns `JDOM_MISSING`, which makes NULL-chaining work.

As in jstrm, an integer that fits `int64_t` is `JDOM_INT` and one that only
fits `uint64_t` is `JDOM_UINT`. Larger integers and all numbers with a
fraction or exponent are `JDOM_DOUBLE`. NaN and Infinity, when enabled, are
doubles. Strings may contain NUL; the length is authoritative.

## Memory layout

### Values: 16 bytes

```c
struct jdom_value {
    uint32_t tag;  /* bits 0-3 type; 4-8 double precision; 9 truncated (clone);
                      10-13 the type a truncated null replaced */
    uint32_t len;  /* string bytes, array elements, or object members */
    union {
        bool b;
        int64_t i;
        uint64_t u;
        double d;
        const char *s;                     /* NUL-terminated */
        const struct jdom_value *items;    /* array: len elements */
        const struct jdom_member *members; /* object: len members */
    } u;
};

struct jdom_member {
    const char *key;   /* NUL-terminated */
    uint32_t key_len;
    struct jdom_value value;
};                     /* 32 bytes on LP64 */
```

The structs are in the header so accessors can be inline and children can be
walked with plain pointers. Every pointer jdom hands out is `const`. A
32-bit length limits one string to 4 GiB (jstrm's default string limit is
16 MiB) and one container to 2^32 - 1 entries; the builder reports an error
rather than wrapping.

### Children are contiguous

Every array's elements, and every object's members, sit in one contiguous
block. That gives:

- O(1) `jdom_array_get(a, i)`
- iteration with a pointer and a count, and no linked lists
- 16 bytes per array element and 32 per object member, with no per-node
  allocation header

A "tape" in document order (as in simdjson) would avoid copying during the
build, but makes `array[i]` O(n). Contiguous children cost one copy of each
value when its container closes, which is cheap next to parsing.

### Arena

Each document lives in an arena: a list of large blocks (starting at 64 KiB
and doubling, capped at 16 MiB per block) with bump allocation. All values,
members, strings, and keys of the document live there.

- **The parser's arena** holds the document being built. After the document
  callback returns, the arena is reset, keeping its blocks, so a long JSON
  Lines stream reaches a steady state with no allocation at all.
- **A clone** is a separate document in one exactly sized allocation (see
  Cloning).

Allocations go through `JDOM_MALLOC` and `JDOM_FREE` hooks, which default
to jstrm's `JSTRM_MALLOC` and `JSTRM_FREE`, so the tests can inject
allocation failures as they do for jstrm.

### Size estimate

For `{"id":1,"name":"item 1","tags":["a","bb"]}` (42 bytes of JSON) the tree
is 16 (root) + 3 * 32 (members) + 2 * 16 (array) + 25 bytes of strings and
keys = 169 bytes: about 4x the text for small, structure-heavy documents. It
approaches 1x for documents dominated by long strings.

## Building the tree

jdom's SAX callbacks feed a builder with two scratch stacks, both vector.h
instantiations:

- `pending`: a `jdom_member` vector of the finished children of every open
  container, in order. Array elements use the same slot type with no key.
- `frames`: one entry per open container: its type, where its children begin
  in `pending`, and (for large objects) its key index (see Duplicate keys).

Events:

- **scalar**: build a `jdom_value`, copying strings into the arena, and push
  it to `pending` with the current key, if any.
- **key**: check the duplicate policy (below), copy the key into the arena,
  and remember it for the next value.
- **start_array / start_object**: push a frame.
- **end_array / end_object**: n = pending.size - start. Allocate n slots in
  the arena, copy them out of `pending`, truncate `pending` to `start`, pop
  the frame, and push the finished container as a value of its parent.
- **end_document(true)**: the single remaining value is the root. Call the
  document callback, then reset the arena and the scratch stacks.
- **end_document(false)** (`JSTRM_RECOVER_LINES`): discard the partial
  document. No callback; the line is counted as skipped.

Each value is copied once, when its container closes. There is no recursion;
jstrm already limits nesting (`jstrm_set_max_depth`, default 1024).

## Options

One `unsigned` holds both libraries' flags. jstrm owns the low 16 bits (8
are used today; the rest are reserved for jstrm), and jdom's options start at
bit 16. jdom passes the low 16 bits to `jstrm_init`, so
`jdom_parser_init(&p, JSTRM_JSON5 | JDOM_DUP_LAST_WINS, on_doc, ctx)`
configures both.

```c
#define JSTRM_FLAGS_MASK 0xffffu        /* in jstrm.h: bits reserved for jstrm */

#define JDOM_DUP_SHIFT       16
#define JDOM_DUP_MASK        (7u << JDOM_DUP_SHIFT)
#define JDOM_DUP_KEEP_LAST   (0u << JDOM_DUP_SHIFT)  /* 000: keep all, look up the last (default) */
#define JDOM_DUP_KEEP_FIRST  (1u << JDOM_DUP_SHIFT)  /* 001: keep all, look up the first */
#define JDOM_DUP_LAST_WINS   (2u << JDOM_DUP_SHIFT)  /* 010: store only the last occurrence */
#define JDOM_DUP_FIRST_WINS  (3u << JDOM_DUP_SHIFT)  /* 011: store only the first occurrence */
#define JDOM_DUP_ERROR       (4u << JDOM_DUP_SHIFT)  /* 1xx: a duplicate key is an error */
```

So bit 18 means "error"; below that, bit 17 means "resolve while building",
and bit 16 picks the occurrence: 0 = last, 1 = first. The default, 0, is
keep all and look up the last occurrence. jstrm already ignores flags it doesn't know,
but `jstrm_init` will mask its argument with `JSTRM_FLAGS_MASK`, so the
partition is explicit on both sides.

### Duplicate keys

RFC 8259 says names SHOULD be unique, and that when they are not, behavior
varies between implementations. So the default accepts duplicates and
stores the object exactly as written.

- **keep all (00x)**: no checking, and no cost. Every member is stored, in
  input order, and iteration sees them all. Bit 16 chooses what
  `jdom_object_get` returns for a duplicated key:
  - 000 (default): the last occurrence, as `JSON.parse` and Python's `json`
    do (the lookup scans from the end)
  - 001: the first occurrence (the lookup scans from the start)
  The document records the choice, so lookups need no extra argument.
- **last wins (010)**: the later value replaces the earlier one in its
  original position, so member order stays first-appearance order.
- **first wins (011)**: the later member's value is parsed (it must still be
  valid) and then discarded.
- **error (1xx)**: reported at the duplicate key's position (via
  `jstrm_position`) as `jdom_err_duplicate_key`. Parsing stops, except with
  `JSTRM_RECOVER_LINES`, where the document is dropped like any other bad
  line: no callback, counted as skipped.

With first wins, last wins, and error, a stored object never contains
duplicate keys, so `jdom_object_get` finds the one member with that key.

Those three policies cost a key comparison per member. Objects with up to
16 members are scanned linearly (nearly always faster than hashing for
small objects). Once an object reaches 17 members, the builder builds a hash
index of its keys in reusable scratch space, so detection stays O(1) per
key and large objects are not quadratic. The index is build-time only and
is not stored in the document. The default policy skips all of this.

## API

### The parser: streaming, one callback per document

(Revision 6 replaces the callback below with
[matches](#matches-callbacks-at-paths-rev-6); the per-document callback
becomes the pattern `.`.)

This follows jstrm's pattern: a caller-allocated struct, `init`, any number
of `update` calls, and a `finish` that must always be called.

```c
struct jdom_doc;      /* opaque */
struct jdom_parser {  /* in the header so it can live on the stack; treat as opaque */
    struct jstrm sax;
    /* builder state, arena, counters ... */
};

/* Called for each completed document: an object, array, or scalar at the
 * top level of the input. The document is borrowed. It and every value in it
 * are valid only until the callback returns; to keep anything, clone it.
 * Return false to stop parsing. */
typedef bool (*jdom_document_cb)(void *cargo, const struct jdom_doc *doc);

void jdom_parser_init(struct jdom_parser *p, unsigned flags,
                      jdom_document_cb cb, void *cargo);
void jdom_parser_set_max_string(struct jdom_parser *p, size_t max_bytes);
bool jdom_parser_update(struct jdom_parser *p, const char *input, size_t sz);
bool jdom_parser_finish(struct jdom_parser *p);   /* always call; frees memory */

/* results, valid after finish too */
const struct jdom_error *jdom_parser_error(const struct jdom_parser *p);
size_t jdom_parser_documents(const struct jdom_parser *p); /* delivered */
size_t jdom_parser_skipped(const struct jdom_parser *p);   /* JSTRM_RECOVER_LINES */
```

Inside the callback:

```c
const struct jdom_value *jdom_root(const struct jdom_doc *doc);
int jdom_doc_warnings(const struct jdom_doc *doc);    /* e.g. invalid UTF-8 replaced */
size_t jdom_doc_index(const struct jdom_doc *doc);    /* 0, 1, 2, ... in the input */
```

Errors:

```c
struct jdom_error {
    int code;           /* jstrm_err_* or jdom_err_* */
    size_t offset, line, col;
    char message[96];
};
```

### Blocking wrappers

Built on the parser, for when the input is in hand and owning every document
is fine:

```c
/* Parse a buffer holding exactly one document (multi-value and JSON Lines
 * flags are rejected). Returns an owned document, or NULL with *err set
 * (err may be NULL). */
struct jdom_doc *jdom_parse(const char *json, size_t sz, unsigned flags,
                            struct jdom_error *err);

/* Parse a buffer of any number of documents (implies JSTRM_MULTI_VALUE).
 * *docs is set to a new array of *count owned documents (NULL when there
 * are none); the caller frees each, then the array with jdom_free. */
bool jdom_parse_all(const char *json, size_t sz, unsigned flags,
                    struct jdom_doc ***docs, size_t *count,
                    struct jdom_error *err);

void jdom_doc_free(struct jdom_doc *doc);   /* owned documents only */
```

Internally the wrappers don't clone. They give each document its own arena
and hand the arena over (zero copy). That handover stays private: in the
public API, owning something always means cloning it.

### Accessors

Every accessor accepts NULL and returns a "missing" result (NULL, 0, or
false), and every pointer returned is `const`:

```c
const struct jdom_value *v =
    jdom_object_get(jdom_array_get(jdom_object_get(root, "items"), 3), "price");
double price;
if (jdom_get_double(v, &price)) ...
```

```c
enum jdom_type jdom_type(const struct jdom_value *v);

bool jdom_is_null(const struct jdom_value *v);
bool jdom_get_bool(const struct jdom_value *v, bool *out);
bool jdom_get_int64(const struct jdom_value *v, int64_t *out);
bool jdom_get_uint64(const struct jdom_value *v, uint64_t *out);
bool jdom_get_double(const struct jdom_value *v, double *out);
int  jdom_double_precision(const struct jdom_value *v);
const char *jdom_get_string(const struct jdom_value *v, size_t *len);
bool jdom_is_truncated(const struct jdom_value *v);           /* see Cloning */
enum jdom_type jdom_truncated_type(const struct jdom_value *v);  /* see Cloning */

size_t jdom_array_size(const struct jdom_value *a);
const struct jdom_value *jdom_array_get(const struct jdom_value *a, size_t i);
const struct jdom_value *jdom_array_begin(const struct jdom_value *a);
const struct jdom_value *jdom_array_end(const struct jdom_value *a);

size_t jdom_object_size(const struct jdom_value *o);
const struct jdom_value *jdom_object_get(const struct jdom_value *o, const char *key);
const struct jdom_value *jdom_object_getn(const struct jdom_value *o,
                                          const char *key, size_t key_len);
const struct jdom_member *jdom_object_begin(const struct jdom_value *o);
const struct jdom_member *jdom_object_end(const struct jdom_value *o);
```

Number conversions are exact or they fail:

- `get_int64` accepts `JDOM_INT`, and a `JDOM_DOUBLE` that is integral and in
  range.
- `get_uint64` accepts non-negative ints, uints, and integral, in-range
  doubles.
- `get_double` accepts any number. Integers above 2^53 round, which is
  expected.

`jdom_object_get` is a linear scan (from the end, or with
`JDOM_DUP_KEEP_FIRST` from the start), which is right for the small objects
that dominate real JSON. A lookup index for large objects can come later
without changing the API.

### Cloning

```c
#define JDOM_CLONE_ALL 0u

/* Deep-copy v into a new, owned document (free it with jdom_doc_free).
 * If max_depth is not JDOM_CLONE_ALL, it is the number of container levels
 * kept: any container nested max_depth levels below v is replaced by a
 * null (v itself is level 0). Returns NULL if out of memory. */
struct jdom_doc *jdom_clone(const struct jdom_value *v, unsigned max_depth);

/* number of containers a clone replaced with null (0 for parsed documents) */
size_t jdom_doc_truncated(const struct jdom_doc *doc);
```

For example, with `v` = `{"id":7,"tags":["a"],"owner":{"name":"x","roles":[1]}}`:

| max_depth | clone | `jdom_doc_truncated` |
|-----------|-------|----------------------|
| `JDOM_CLONE_ALL` | identical to v | 0 |
| 2 | `{"id":7,"tags":["a"],"owner":{"name":"x","roles":null}}` | 1 |
| 1 | `{"id":7,"tags":null,"owner":null}` | 2 |

(A max_depth of 0 means everything, so a clone always keeps at least v and
its direct members. Cloning a scalar ignores max_depth.)

- A replacement is an ordinary `JDOM_NULL`, so accessors, JSON Pointer, and
  the writer treat it exactly like `null` in the input. The writer just
  writes `null`.
- Each replacement is also **marked**, and `jdom_is_truncated(v)` tells it
  apart from a real `null`. The mark is a spare bit in the tag, so it
  costs nothing. `jdom_truncated_type(v)` returns the type it replaced
  (`JDOM_ARRAY` or `JDOM_OBJECT`), and `len` keeps the original element or
  member count, so a summary can say "owner: object of 2 members" without the
  members themselves.
- The count tells a caller whether anything was cut at all, without walking
  the tree.
- Any value can be cloned, not just a root. A JSON Lines consumer can keep
  only `jdom_pointer(root, "/payload/items")` and let the rest go.
- A clone takes two passes: measure the exact size, then copy into one
  allocation. No arena slack, and freeing it is a single free.

### JSON Pointer (RFC 6901)

```c
const struct jdom_value *jdom_pointer(const struct jdom_value *root, const char *ptr);
const struct jdom_value *jdom_pointern(const struct jdom_value *root,
                                       const char *ptr, size_t len);
```

- `""` is the root.
- `/a/0/b~1c` means member `a`, element 0, member `b/c`; `~0` is `~`.
- Array indexes must be canonical decimal. `-` (one past the end) is never
  found.
- A malformed pointer returns NULL, like one that matches nothing.

### Writer

```c
#define JDOM_WRITE_PRETTY    1u  /* newlines and 2-space indentation */
#define JDOM_WRITE_ASCII     2u  /* escape all non-ASCII as \uXXXX */

typedef bool (*jdom_write_cb)(void *cargo, const char *bytes, size_t n);
bool jdom_write(const struct jdom_value *v, unsigned flags, jdom_write_cb out, void *cargo);
char *jdom_write_string(const struct jdom_value *v, unsigned flags, size_t *len); /* malloc'd */
```

- Output is always strict RFC 8259.
- Doubles are written with their recorded precision (`1.5` stays `1.5`).
- NaN and Infinity, which strict JSON cannot represent, are written as
  `null`.

## Modifying documents (rev 5)

### Which documents

Owned documents can be modified: those from `jdom_parse`, `jdom_parse_all`,
`jdom_clone`, and the new `jdom_doc_new`. A borrowed document (the one the
parser hands to its callback) stays read-only; to edit it, clone it first.

```c
/* A new owned document whose root is null. Lookups in it return the last
 * occurrence of a duplicated key, unless flags includes JDOM_DUP_KEEP_FIRST
 * (the only flag it accepts). NULL if out of memory. */
struct jdom_doc *jdom_doc_new(unsigned flags);
```

### Getting a modifiable value

Navigation stays read-only. You find a value with the usual accessors or
JSON Pointer, then ask the document for a modifiable pointer to it:

```c
/* v as a modifiable pointer, if v belongs to doc (its root, or a value stored
 * in its memory); otherwise NULL. */
struct jdom_value *jdom_mut(struct jdom_doc *doc, const struct jdom_value *v);
```

```c
struct jdom_value *items = jdom_mut(doc, jdom_pointer(jdom_root(doc), "/items"));
```

This adds one function instead of a modifiable copy of every accessor. It
also catches the most likely mistake: editing a value from some other
document, or from a borrowed one. The check costs O(memory blocks in the
document). Blocks double in size up to 16 MiB, so even a 1 GiB document has
fewer than 80 of them.

### Setting values

Each setter replaces whatever `v` held. If `v` was a container, its old
contents are no longer part of the document.

```c
bool jdom_set_null(struct jdom_doc *doc, struct jdom_value *v);
bool jdom_set_bool(struct jdom_doc *doc, struct jdom_value *v, bool b);
bool jdom_set_int64(struct jdom_doc *doc, struct jdom_value *v, int64_t i);
bool jdom_set_uint64(struct jdom_doc *doc, struct jdom_value *v, uint64_t u);
bool jdom_set_double(struct jdom_doc *doc, struct jdom_value *v, double d);
/* copies the bytes; they must be valid UTF-8 (NUL is allowed) */
bool jdom_set_string(struct jdom_doc *doc, struct jdom_value *v, const char *s, size_t len);
bool jdom_set_array(struct jdom_doc *doc, struct jdom_value *v);   /* empty */
bool jdom_set_object(struct jdom_doc *doc, struct jdom_value *v);  /* empty */
/* deep copy of src, from any document, including doc itself or a value inside v */
bool jdom_set_copy(struct jdom_doc *doc, struct jdom_value *v, const struct jdom_value *src);
```

- The data model's rules still hold. `jdom_set_uint64` stores a `JDOM_INT`
  if the value fits `int64_t`. Strings and containers are limited to
  2^32 - 1 bytes or entries.
- A double set this way has no recorded precision, so the writer uses the
  shortest form that reads back exactly (see Writer options).
- Setting an invalid UTF-8 string fails. Every string in a document is valid
  UTF-8, as the parser already guarantees, so the writer never has to check.
- Values are always copied into the document, never shared. Two places in a
  tree never alias the same children, so editing one can't change another.

### Arrays and objects

The calls that add an entry return a pointer to it. The entry starts as
`null`, ready to pass to a setter:

```c
/* arrays */
struct jdom_value *jdom_array_append(struct jdom_doc *doc, struct jdom_value *a);
struct jdom_value *jdom_array_insert(struct jdom_doc *doc, struct jdom_value *a, size_t i);
bool jdom_array_remove(struct jdom_doc *doc, struct jdom_value *a, size_t i);

/* objects */
/* the member's value if the key is present (the one lookups find), else a new null member */
struct jdom_value *jdom_object_put(struct jdom_doc *doc, struct jdom_value *o, const char *key);
struct jdom_value *jdom_object_putn(struct jdom_doc *doc, struct jdom_value *o,
                                    const char *key, size_t key_len);
/* always appends a new member, even if the key is present */
struct jdom_value *jdom_object_add(struct jdom_doc *doc, struct jdom_value *o, const char *key);
struct jdom_value *jdom_object_addn(struct jdom_doc *doc, struct jdom_value *o,
                                    const char *key, size_t key_len);
/* removes every member with this key; returns how many there were */
size_t jdom_object_remove(struct jdom_doc *doc, struct jdom_value *o, const char *key);
size_t jdom_object_removen(struct jdom_doc *doc, struct jdom_value *o,
                           const char *key, size_t key_len);
/* removes the i-th member (in iteration order) */
bool jdom_object_remove_at(struct jdom_doc *doc, struct jdom_value *o, size_t i);
```

Every call accepts NULL and then fails, as the accessors do, so a chain only
needs one check at the end:

```c
struct jdom_doc *doc = jdom_doc_new(0);
struct jdom_value *root = jdom_mut(doc, jdom_root(doc));
bool ok = jdom_set_object(doc, root)
       && jdom_set_string(doc, jdom_object_put(doc, root, "name"), "widget", 6)
       && jdom_set_array(doc, jdom_object_put(doc, root, "tags"));
struct jdom_value *tags = jdom_mut(doc, jdom_object_get(root, "tags"));
ok = ok && jdom_set_int64(doc, jdom_array_append(doc, tags), 7);
/* {"name":"widget","tags":[7]} */
```

**Failure.** A call fails, returning false or NULL, for any of these:

- a NULL argument
- the wrong type (`jdom_array_append` on an object)
- an index out of range
- a size limit
- out of memory
- invalid UTF-8

A failed call leaves the document unchanged. Each call allocates everything
it needs before it changes anything.

**Pointer validity.** This works like a C++ `std::vector`:

- Adding or removing entries in a container may move that container's
  direct children. Pointers to those children become invalid, including any
  pointer an earlier append returned.
- Pointers to the container itself, and to values nested more deeply, stay
  valid. Grandchildren live in their own blocks, which don't move.
- A setter invalidates pointers into the value's old contents.

**Duplicate keys.** `put` follows the document's lookup direction. It finds
the same member `jdom_object_get` would, the last one by default. `add` lets
a caller build objects with duplicate keys on purpose. It is also O(1),
where `put` is O(members), because `jdom_object_get` is a linear scan.

### Layout and memory

The value layout doesn't change, so reading a modified document costs
exactly what reading a parsed one does, and the writer and clone work
unchanged.

- **Capacity.** A container needs a capacity so that appends are amortized
  O(1). It is stored as a base-2 logarithm in six of the tag's spare bits
  (bits 15-20; bits 0-14 are in use). 0 means "exactly `len`", which is how
  parsed and cloned containers are laid out. The first append to such a
  container copies its children into a new block, sized to the next power of
  two (at least 4). Later appends fill that block until it runs out.
  Removing entries shrinks a container in place. Inserting and removing
  shift the later entries, so they are O(n).
- **Where new data goes.** New blocks, strings, and keys come from the
  document's arena. A clone, which has no arena (it is one exactly sized
  block), gets one on its first modification.
- **Garbage.** Replaced strings and outgrown blocks stay in the arena until
  the document is freed. `jdom_doc_memory` counts them. To compact a
  document that has been heavily edited, clone it and free the original.
  This keeps the arena a bump allocator, with no free lists and no per-value
  headers.

### Thread safety

A document that is being modified must not be read or modified from any
other thread at the same time. Once modification stops, the existing rule
applies again: any number of threads may read it.

## Writer options (rev 5)

All options are bits of the existing `flags` argument, so `jdom_write` and
`jdom_write_string` keep their signatures. A struct would need a size or
version field to stay ABI-compatible as options are added. Bits don't, and
32 of them are plenty.

```c
/* bits 0-3: indentation. 0 = compact (the default). */
#define JDOM_WRITE_INDENT(n)  ((unsigned)(n) & 0xfu) /* n = 1-8 spaces per level */
#define JDOM_WRITE_TABS       0xfu                   /* one tab per level */
#define JDOM_WRITE_PRETTY     JDOM_WRITE_INDENT(2)   /* was 1u in 0.x; see below */

#define JDOM_WRITE_ASCII         (1u << 4)  /* escape all non-ASCII as \uXXXX */
#define JDOM_WRITE_SORT_KEYS     (1u << 5)  /* members in bytewise key order; stable for duplicates */
#define JDOM_WRITE_SHORTEST      (1u << 6)  /* every double in shortest round-trip form */

/* bits 7-8: NaN and Infinity */
#define JDOM_WRITE_NONFINITE_NULL   (0u << 7)  /* write null (the default) */
#define JDOM_WRITE_NONFINITE_ERROR  (1u << 7)  /* fail: jdom_write returns false */
#define JDOM_WRITE_NONFINITE_JSON5  (2u << 7)  /* NaN, Infinity, -Infinity: not strict JSON */

#define JDOM_WRITE_ESCAPE_SLASH  (1u << 9)   /* "/" as "\/" */
#define JDOM_WRITE_ESCAPE_HTML   (1u << 10)  /* < > & as < > &, for <script> */
#define JDOM_WRITE_ESCAPE_JS     (1u << 11)  /* U+2028 and U+2029 as escapes, for older JavaScript */
#define JDOM_WRITE_CRLF          (1u << 12)  /* indented output uses \r\n */
#define JDOM_WRITE_FINAL_NEWLINE (1u << 13)  /* end the output with a newline */
```

- **Indentation.** In indented output, `": "` separates keys from values,
  and empty containers stay `[]` and `{}`. `JDOM_WRITE_PRETTY` becomes
  `JDOM_WRITE_INDENT(2)`, which is 2 instead of 1. That keeps source
  compatibility, which is all that matters before 1.0.
- **Doubles.** By default a parsed double keeps its recorded precision, as
  today (`2.50` is written `2.5`, `1e2` is written `1e+02`). A double set by
  `jdom_set_double` uses the shortest form that reads back to the identical
  double. `JDOM_WRITE_SHORTEST` applies that form to every double. Either
  way, a double is always written so that it reads back as a double (`1.0`,
  never `1`).
- **Sorting** applies to every object at every level. It compares key bytes
  like `memcmp`, with the shorter key first on a tie, and it is stable, so
  duplicates keep their relative order. It sorts a scratch index; the
  document isn't touched. It is the one option that allocates, so with it
  `jdom_write` can fail for lack of memory.
- **Escaping options** only add escapes. Output stays valid JSON, apart from
  `NONFINITE_JSON5`.

### Writer internals

- **No recursion.** `w_value` currently recurses once per container level.
  That was safe while every tree came from the parser, which limits depth,
  but a tree built by modification can be any depth. The writer will walk
  with an explicit stack instead: a small inline stack, growing on the heap.
  That growth is the writer's second possible allocation failure.
  `clone_measure` and `clone_copy` recurse the same way and get the same
  fix. This is already a problem today: with
  `jdom_parser_set_max_depth(p, UINT_MAX)`, a deep enough input can overflow
  the C stack in `jdom_write` or `jdom_clone`.
- **Speed.** `jdom_dump` writes num.json at 71 MB/s, against 180 MB/s for
  parsing it. The cost is `snprintf` plus a `localeconv` call per double.
  The plan:
  - look up the decimal point once per `jdom_write` call, not once per double
  - format integers with a digit loop instead of `snprintf`
  - write integral doubles that fit in their recorded precision with the
    integer loop plus `.0`; `%.*g` prints those without an exponent, so the
    output is identical
  - shortest round-trip: try `%.15g`, `%.16g`, then `%.17g`, keeping the
    first that reads back exactly (`strtod` reads the same locale's decimal
    point that `snprintf` wrote). This is simple and correct but costs up to three
    `snprintf` calls and three `strtod` calls. A dedicated algorithm
    (Ryu or Schubfach) is several hundred lines plus about 10 KB of tables,
    and is worth it only if benchmarks call for it.

### Streaming writer (optional)

The writer can be split into a tree walk on top of a public event-driven
emitter. That lets a program produce JSON without building a tree, with the
same options and formatting:

```c
struct jdom_writer;  /* in the header so it can live on the stack; treat as opaque */
void jdom_writer_init(struct jdom_writer *w, unsigned flags, jdom_write_cb out, void *cargo);
bool jdom_writer_begin_array(struct jdom_writer *w);
bool jdom_writer_end_array(struct jdom_writer *w);
bool jdom_writer_begin_object(struct jdom_writer *w);
bool jdom_writer_end_object(struct jdom_writer *w);
bool jdom_writer_key(struct jdom_writer *w, const char *key, size_t len);
bool jdom_writer_null(struct jdom_writer *w);
bool jdom_writer_bool(struct jdom_writer *w, bool b);
bool jdom_writer_int64(struct jdom_writer *w, int64_t i);
bool jdom_writer_uint64(struct jdom_writer *w, uint64_t u);
bool jdom_writer_double(struct jdom_writer *w, double d);
bool jdom_writer_string(struct jdom_writer *w, const char *s, size_t len);
bool jdom_writer_value(struct jdom_writer *w, const struct jdom_value *v);  /* a whole subtree */
/* true if the output is one complete value and every write succeeded */
bool jdom_writer_finish(struct jdom_writer *w);
```

- The emitter checks the structure. A key outside an object, a value where a
  key is due, an unbalanced end, or invalid UTF-8 each fail the call, and
  the writer stays failed.
- `JDOM_WRITE_SORT_KEYS` can't apply here, since members arrive one at a
  time. The emitter ignores it; only `jdom_writer_value` sorts.

## Matches: callbacks at paths (rev 6)

### Why

The parser delivers whole documents. That suits JSON Lines and
concatenated documents, but not a single document that arrives slowly or
is very large:

- Some HTTP APIs stream one JSON array an element at a time (Gemini's
  `streamGenerateContent` without `alt=sse`). The caller wants each element
  when it arrives, not when the array closes.
- A large REST response such as `{"data":[...a million items...]}` should
  be processed in the memory of one item, not of the whole tree.

OpenAI's streaming APIs aren't this case: they send Server-Sent Events, each
carrying a complete JSON object (Chat Completions `chat.completion.chunk`
objects ending with `data: [DONE]`; Responses API events such as
`response.output_text.delta`). The per-document callback handles those
once the SSE framing is removed, and that framing belongs to HTTP, so it
stays out of the library; an example shows it.

Matches give the DOM layer what only jstrm offered before: work on values as
they complete, in bounded memory, but receiving each one as a finished
tree, with no hand-written state machine.

### API

```c
/* A value the parser just completed, at a path that matches a pattern. */
struct jdom_match {
    const struct jdom_value *value; /* borrowed: valid until the callback returns */
    const struct jdom_doc *doc;     /* for a "." match, the finished document; else NULL */
    int pattern;                    /* the id jdom_parser_match returned */
    size_t document;                /* which top-level document, from 0 */
    size_t index;                   /* position in its array or object, in input
                                       order (detached values count); SIZE_MAX
                                       for a document */
    const char *key;                /* its member key, or NULL */
    size_t key_len;
    /* may gain fields in a minor release: read it only through the pointer */
};

/* Return false to stop parsing (jstrm_err_cancel). */
typedef bool (*jdom_match_cb)(void *cargo, const struct jdom_match *m);

/* after the callbacks, drop the value from its parent and reclaim its memory */
#define JDOM_MATCH_DETACH (1u << 0)

void jdom_parser_init(struct jdom_parser *p, unsigned flags);   /* no callback now */

/* Call after jdom_parser_init and before the first update or finish. The
 * pattern is copied. Returns the pattern's id (0, 1, ...), or -1 with *err
 * set (err may be NULL): jdom_err_pattern for bad syntax (offset and col
 * point into the pattern), too many patterns, or a call after parsing has
 * started; jstrm_err_nomem when out of memory. */
int jdom_parser_match(struct jdom_parser *p, const char *pattern, unsigned options,
                      jdom_match_cb cb, void *cargo, struct jdom_error *err);
```

`jdom_document_cb` is removed. The old form becomes:

```c
jdom_parser_init(&p, flags);
jdom_parser_match(&p, ".", 0, on_doc, ctx, NULL);   /* on_doc reads m->doc */
```

A parser with no patterns only validates its input. `jdom_parse` and
`jdom_parse_all` keep their signatures; internally they still receive owned
documents. New error code: `jdom_err_pattern = 103`. Options bits 1-31 of
`jdom_parser_match` are reserved and rejected (`jdom_err_flags`).

### Patterns

The path subset of jq, so a path from a jq script works unchanged:

```
pattern  = "." | segment { segment }        (the first segment starts with ".")
segment  = "." name | "." string | [ "." ] "[" [ select ] "]"
select   = index | string
name     = (ASCII letter | "_") { ASCII letter | digit | "_" }
index    = "0" | nonzero-digit { digit }     (canonical, no sign)
string   = a JSON string literal, escapes included; valid UTF-8
```

| Pattern | Matches |
|---|---|
| `.` | each document (fires at the end of the document; see below) |
| `.data` | the member `data` of a document that is an object |
| `.["A really long name"]`, `."A really long name"` | a member whose key needs quoting |
| `.items[0]`, `.items.[0]` | element 0 of `items` |
| `.[]` | every element of an array document, or every member of an object document |
| `.choices[].delta.content` | `content` in `delta` in every element of `choices` |

- `.name` is shorthand for `.["name"]`, and `."name"` too: all three
  compile to the same step. `[N]`, `[]` and `["key"]` may follow a segment
  without a dot. So `.b[]`, `.["b"][]` and `."b".[]` are the same pattern.
- `[]` matches every array element and every object member, as jq's
  `.[]` does. `[N]` matches only array elements, and `.name` or `["name"]`
  only object members.
- Not supported, rejected as `jdom_err_pattern`: whitespace outside strings,
  negative indexes and slices (the end isn't known while streaming),
  `..`, `?`, `|`, `,`, filters and functions. Any of these could be added
  later without breaking a valid pattern.
- At most 64 patterns per parser, `.` included.

### When callbacks fire

1. **As values complete:** a scalar as soon as it is parsed, an array or
   object when it closes. Nested matches fire innermost first; several
   patterns matching one value fire in registration order.
2. **Before the document is known to be valid.** If the input fails later
   (or a JSON Lines line is abandoned under `JSTRM_RECOVER_LINES`), values
   already delivered stand. This is what streaming needs, and is documented.
3. **`.` is the exception:** it fires at the end of the document, where the
   document callback fired, only for documents that completed, and after
   every nested match in the document. So it keeps the old callback's
   guarantee exactly, and `m->doc` gives `jdom_doc_index`,
   `jdom_doc_warnings` and `jdom_doc_memory`. For every other match `doc`
   is NULL: the document is half built.
4. **Borrowed:** the value is valid only during the callback. To keep it,
   copy it with `jdom_clone`.
5. **Duplicate keys:** a value the duplicate-key policy discards
   (`JDOM_DUP_FIRST_WINS`) doesn't fire; a replacing one (`LAST_WINS`) does.
6. **Detach:** if any pattern matching the value has `JDOM_MATCH_DETACH`,
   then after all its callbacks the value isn't added to its parent and the
   arena memory it used is reclaimed. Enclosing matches and the `.` match see
   the document without it: `.data[]` with detach, plus `.`, gives each item
   in turn and then the surrounding object with an empty `data`. Detach on
   `.` has no effect (a document is always released after its callback).
   Duplicate checking sees only members that stay.

### Example

For the input `{"a":42,"b":[1,2,3]}`:

| Pattern(s) | Callbacks, in order |
|---|---|
| `.b[]` | `1`, `2`, `3` (index 0, 1, 2; key NULL), each as soon as it is parsed |
| `.b` | `[1,2,3]` (key `"b"`, index 1), when its `]` arrives |
| `.b[]` and `.b` | `1`, `2`, `3`, then `[1,2,3]` |
| `.b[]` with detach, and `.b` | `1`, `2`, `3`, then `[]` |
| `.b[]` and `.` | `1`, `2`, `3`, then the document `{"a":42,"b":[1,2,3]}` |
| `.a[]` | none: `42` is neither an array nor an object |

### Implementation

- **Compiled patterns** are kept on the heap (`JDOM_MALLOC`), behind a
  pointer in `jdom_parser_impl`, and freed by `jdom_parser_finish`. The
  parser's fixed storage has room (848 of 1024 bytes used on x86-64).
- **Matching** uses the existing frame stack, so there is no recursion. Each
  frame gains a 64-bit mask of the patterns whose steps match the path to
  it, and a count of the children seen. When a key arrives (objects) or a
  value starts (arrays), the live patterns' next step is tested against the
  key or position, giving the child's mask. When the value completes, the
  patterns in that mask whose length equals the depth fire; if the value is
  a container, its frame starts with the rest of the mask. `add_value` is
  the one place every value completes.
- **No cost without patterns:** one predictable branch in `jd_key`,
  `jd_start` and `add_value`. To be confirmed with interleaved, aligned
  benchmark builds and callgrind, as for any hot-path change.
- **Detach:** the arena is a bump allocator, so when a value that will be
  detached begins (before its key, for members), the parser records the
  arena position (head block and its `used`). After the callbacks it
  rewinds: blocks allocated since go to the spare list, and the head's
  `used` is restored. The value is never pushed onto `pending`. A detached
  member's slot in a duplicate-check hash index must be removed too.
- **`.`** is matched in `jd_doc` (end of document, `complete == true`), not in
  `add_value`.

### Users and examples

- `jdom_dump`, `echo_jdom`, `jdom_test`, `fuzz_jdom` and `fuzz_jdom_edit`
  move to `jdom_parser_match(&p, ".", ...)`.
- `ghruns_jdom` streams: `.[]` with `JDOM_MATCH_DETACH`, so each run is
  filtered and printed as it arrives, in the memory of one run, with the
  same `jdom_object_get` calls and the same output as `ghruns_jstrm`.
- `sse_jdom` strips Server-Sent Events framing and matches
  `.choices[].delta.content` (or any `-p` pattern) to print tokens as they
  arrive.
- The whole-input style (`jdom_parse`) stays in the `jdom.md` examples and
  `jdom_dump`.

### Testing

- Pattern grammar: tables of accepted and rejected patterns, with error
  positions.
- Semantics: every rule above, including firing order, `RECOVER_LINES`,
  duplicate policies, detach with bounded memory (`jdom_doc_memory` at `.`),
  and stopping from a callback.
- Allocation failure at every allocation, in registration and in parsing.
- Differential fuzzing in `fuzz_jdom`, with patterns derived from the
  input: without detach, every match's value must equal the value at the
  reported path in the finished document; with detach, the finished
  document must equal the undetached one with those values removed.

## Decisions (rev 5)

The open questions were settled as recommended:

1. The streaming writer is in 1.0, and `jdom_write` is built on it.
2. `jdom_mut` checks that the value belongs to the document.
3. `jdom_set_string`, keys, and the streaming writer reject invalid UTF-8.
4. Shortest doubles use the 15, 16, 17-digit search, not a dedicated
   algorithm.
5. `put` on large objects stays a linear scan; a lookup index can come later.

Found during implementation:

- **Clones and lookup direction.** A clone has no parser flags, so objects
  created in an edited clone would have looked up the last occurrence of a
  key even when the copied objects look up the first. A clone now takes
  `JDOM_DUP_KEEP_FIRST` as its document flag if any object it copies has it.
  The edit fuzzer found this.
- **Formatting doubles without printf.** Hoisting `localeconv` didn't help;
  `printf`'s `%g` was the cost. For precision P <= 15 the writer now computes
  the digits itself. P-digit decimals are further apart than doubles, so if
  some P-digit decimal reads back as d, it is the nearest one, which is what
  `%.Pg` prints. The writer estimates M = |d| * 10^k with P digits, and
  accepts it only if M / 10^k reads back as |d|. With M < 2^53 and |k| <= 22,
  that is one correctly rounded operation on exact operands, so the check is
  exact. Otherwise it falls back to `snprintf`. Shortest form starts at 15
  digits, so it takes the same path. A differential test compares the output
  with `snprintf` on 200,000 random values. Writing num.json went from 65 to
  185 MB/s.

## Decisions (rev 6)

1. Callbacks at paths (matches) replace the per-document callback, which
   becomes the pattern `.`; `jdom_parser_init` loses its callback
   arguments. This breaks the API, so it lands before 1.0.
2. Patterns are the path subset of jq. `[]` matches object members as well
   as array elements, as in jq; keys that need quoting are written
   `.["..."]` (or jq's `."..."`). The ambiguity of `[]` is deliberate: a
   callback that wants only elements, only members, or only some keys checks
   `m->key` and returns early. That also covers globbing, so the pattern
   language gains no `[*]` or wildcards of its own.
3. At most 64 patterns per parser.
4. A match reports the innermost key and index; full-path accessors can be
   added later without breaking anything.

Found during implementation:

- **Quoted keys are decoded by jstrm.** The pattern compiler hands each
  quoted key to a small jstrm parse (with `JSTRM_STRICT_UNICODE`), so its
  escapes and UTF-8 rules are exactly those of keys in the input.
- **Cost.** Matching is gated on a flag that is set only when a pattern
  other than `.` exists, so `.` alone costs what no patterns cost.
  `deliver` and `child_begin` are `JSTRM_NOINLINE`: inlined, they made
  `add_value` big enough that gcc stopped inlining two vector helpers into
  `jd_end`. What remains is one check per key, string, and container start:
  callgrind counts 0.8% more instructions than 0.3.0's parser on a 3.6 MB
  sample, and wall-clock medians on 45 MB (aligned builds, interleaved runs)
  show no difference (166.8 MB/s before; 168.3 with no patterns, 167.2 with
  `.`). With patterns: `.data[]` over 250,000 items 159 MB/s,
  `.data[].meta.c` 154 MB/s, and `.data[]` detached 181 MB/s, faster than
  no patterns because the memory is reused.
- **The differential fuzz check** (`fuzz_jdom`) builds patterns from the
  parsed document itself, so they match often; random pattern text almost
  never would.

## Thread safety

A finished document (a clone, or one from the blocking wrappers) is
immutable; any number of threads may read it concurrently. A parser, and
the borrowed documents it delivers, belong to one thread.

## Files and build

- `jdom.h`, `jdom.c`: the library. The arena and builder are internal to
  jdom.c.
- `jdom_vectors.c`: vector.h instantiations for the builder's scratch
  stacks and the array `jdom_parse_all` collects. They're declared in
  `jdom_impl.h`; no vector is public.
- `jdom_impl.h` (private, not installed): `struct jdom_doc`, the contents of
  the fixed-size `struct jdom_parser` and `struct jdom_writer`, and the
  builder's vectors. `jstrm_impl.h` does the same for `struct jstrm`.
- `libjdom.a`, in the same directory as jstrm, linked before `libjstrm.a`.
- `jstrm.c`/`jstrm.h`: add `jstrm_position`.
- `test/jdom_test.c`: unit tests with sanitizers and allocation-failure
  injection, in the same style as jstrm_test.
- `jdom_dump.c`: a CLI that parses and writes compact or pretty output, with
  `-x` flags and a duplicate-policy option. It is also the JSONTestSuite
  client for jdom.
- `test/fuzz/fuzz_jdom.c`: build, write, parse again, and require an
  identical tree; also require that the tree matches jstrm's event log for
  the same input, and exercise clone at random depths.

## Testing plan

1. Unit tests: every type and accessor, NULL chaining, number conversion
   edge cases (2^53, INT64_MIN, uint above INT64_MAX, -0.0); all four
   duplicate policies, including large objects that switch to the hash
   index; JSON Pointer including RFC 6901's example table; clone at every
   depth, with the replacement count, the marks, and the replaced types; multi-document and JSON Lines with
   borrowed documents; recover mode; allocation failure at every
   allocation.
2. JSONTestSuite through jdom_dump: the same accept and reject results as
   jstrm with the default policy, and also with first wins and last wins.
   With the error policy exactly two y_ files are rejected, by design:
   y_object_duplicated_key.json and y_object_duplicated_key_and_value.json.
   The suite target checks that too.
3. Round trip: for every y_ file, write(parse(x)) must parse to an equal
   tree, and writing that tree must reproduce the same output exactly.
4. Fuzzing as above.
5. Benchmark against the SAX-only parse, to measure what tree building
   costs.
6. (rev 5) Modification: unit tests for every call, including NULL and
   wrong-type arguments, pointer validity across growth, and allocation
   failure at every allocation with the document checked unchanged
   afterwards. A fuzzer applies random edit sequences to a document and to
   a simple reference model, then compares the written output of both.
7. (rev 5) Writer options: every option combination must produce output
   that parses back (with `JSTRM_ALLOW_NAN_INF` for `NONFINITE_JSON5`) to an
   equal tree. Shortest doubles must round-trip bitwise over random doubles,
   as `double_value_tests` does for parsing. Sorted output must be the same
   for any member order in the input. Deep trees built by modification must
   write without recursion.
