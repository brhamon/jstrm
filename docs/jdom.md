# jdom API reference

jdom builds document trees with the [jstrm](jstrm.md) parser, lets you
modify them or build new ones, and writes them as JSON.
Everything is declared in `jdom.h`, which includes `jstrm.h`; link with
`libjdom.a` and then `libjstrm.a`.

- [Concepts](#concepts): documents, borrowed and owned trees, values
- [Parsing a buffer](#parsing-a-buffer): `jdom_parse`, `jdom_parse_all`
- [Parsing a stream](#parsing-a-stream): `jdom_parser_init`, `jdom_parser_update`, `jdom_parser_finish`, and friends
- [Matches](#matches): `jdom_parser_match`, patterns, and detaching values
- [Documents](#documents): `jdom_root`, `jdom_doc_index`, `jdom_doc_warnings`, `jdom_doc_memory`, `jdom_doc_truncated`, `jdom_doc_free`
- [Values](#values): `jdom_type`, `jdom_is_null`, `jdom_get_bool`, `jdom_get_int64`, `jdom_get_uint64`, `jdom_get_double`, `jdom_double_precision`, `jdom_get_string`
- [Arrays](#arrays): `jdom_array_size`, `jdom_array_get`, `jdom_array_begin`, `jdom_array_end`
- [Objects](#objects): `jdom_object_size`, `jdom_object_get`, `jdom_object_getn`, `jdom_object_begin`, `jdom_object_end`
- [JSON Pointer](#json-pointer): `jdom_pointer`, `jdom_pointern`
- [Cloning](#cloning): `jdom_clone`, `jdom_is_truncated`, `jdom_truncated_type`, `jdom_truncated_size`
- [Modifying documents](#modifying-documents): `jdom_doc_new`, `jdom_mut`, `jdom_set_*`, `jdom_array_append`, `jdom_array_insert`, `jdom_array_remove`, `jdom_object_put`, `jdom_object_add`, `jdom_object_remove`, `jdom_object_remove_at`
- [Writing JSON](#writing-json): `jdom_write`, `jdom_write_string`, `jdom_free`, [write options](#write-options), and [the streaming writer](#the-streaming-writer) (`jdom_writer_*`)
- [Options](#options): flags and [duplicate keys](#duplicate-keys)
- [Errors](#errors): `struct jdom_error`, error codes, `jdom_strerror`
- [Memory, limits, and threads](#memory-limits-and-threads)

## Concepts

**Documents.** A document is one top-level value in the input: an object, an
array, or a scalar. Strict JSON has exactly one; with `JSTRM_MULTI_VALUE` or
JSON Lines there may be any number. jdom represents each as a `struct
jdom_doc`, whose root value you get with `jdom_root`.

**Borrowed and owned.** The streaming parser passes each document, or each
value you ask for with a [pattern](#matches), to your callback as soon as it
is complete. What it passes is **borrowed**: it and every pointer into it
are valid only until the callback returns, because jdom reuses its memory. To keep a document or any part
of it, copy it with `jdom_clone`.

Documents from `jdom_parse`, `jdom_parse_all`, `jdom_clone`, and
`jdom_doc_new` are **owned**: they are yours until you free them with
`jdom_doc_free`.

**Read-only by default.** Every value pointer the accessors give you is
`const`. To modify an owned document, ask it for a modifiable pointer with
`jdom_mut` (see [Modifying documents](#modifying-documents)).

**Missing values.** Every accessor accepts `NULL` and returns a "missing"
result for it (`NULL`, `0`, `false`, or `JDOM_MISSING`). Lookups return
`NULL` when what you asked for isn't there or the value has a different type.
So lookups can be chained, with one check at the end:

```c
const char *city = jdom_get_string(
    jdom_object_get(jdom_object_get(root, "address"), "city"), NULL);
if (city != NULL) ...
```

**Values.** A `struct jdom_value` is 16 bytes. An array's elements, or an
object's members, are stored contiguously. The struct is public so that you
can step through children with ordinary pointers, but read values through the
accessors rather than the fields.

```c
struct jdom_value {
    uint32_t tag;  /* type and flags; private */
    uint32_t len;  /* string bytes, array elements, or object members */
    union { ... } u;
};

struct jdom_member {
    const char *key;   /* NUL-terminated, but may contain NUL; key_len is the length */
    uint32_t key_len;
    struct jdom_value value;
};
```

## Parsing a buffer

### jdom_parse

```c
struct jdom_doc *jdom_parse(const char *json, size_t sz, unsigned flags,
                            struct jdom_error *err);
```

Parses `sz` bytes holding exactly one document and returns it, owned. On
failure it returns `NULL` and fills in `*err`, if `err` is not `NULL`; on
success `err->code` is 0.

`flags` are jstrm flags and jdom [options](#options). `JSTRM_MULTI_VALUE`,
`JSTRM_JSONL`, and `JSTRM_RECOVER_LINES` are rejected with `jdom_err_flags`;
use `jdom_parse_all` for those.

```c
struct jdom_error err;
struct jdom_doc *doc = jdom_parse(text, len, JSTRM_JSONC, &err);
if (doc == NULL) {
    fprintf(stderr, "%zu:%zu: %s\n", err.line, err.col, err.message);
} else {
    use(jdom_root(doc));
    jdom_doc_free(doc);
}
```

### jdom_parse_all

```c
bool jdom_parse_all(const char *json, size_t sz, unsigned flags,
                    struct jdom_doc ***docs, size_t *count,
                    struct jdom_error *err);
```

Parses a buffer of any number of documents (`JSTRM_MULTI_VALUE` is implied).
Sets `*docs` to a new array of `*count` owned documents, in input order, or
to `NULL` when there are none. Returns `true` on success. On failure it
returns `false` and fills in `*err`, and the array holds the documents
completed before the error. Either way, the caller frees each document with
`jdom_doc_free` and then the array with `jdom_free`.

```c
struct jdom_doc **docs;
size_t n;
struct jdom_error err;
if (!jdom_parse_all(text, len, JSTRM_JSONL, &docs, &n, &err)) {
    fprintf(stderr, "error: %s\n", err.message);
}
for (size_t i = 0; i < n; ++i) {
    use(jdom_root(docs[i]));
    jdom_doc_free(docs[i]);
}
jdom_free(docs);
```

## Parsing a stream

The streaming parser works like jstrm: feed it input in pieces of any size.
It builds the documents, and calls you with the parts you ask for with
[matches](#matches): each whole document (the pattern `.`), or values inside
documents as soon as each is complete.

```c
void jdom_parser_init(struct jdom_parser *p, unsigned flags);
void jdom_parser_set_max_string(struct jdom_parser *p, size_t max_bytes);
void jdom_parser_set_max_depth(struct jdom_parser *p, unsigned max_depth);
bool jdom_parser_update(struct jdom_parser *p, const char *input, size_t sz);
bool jdom_parser_finish(struct jdom_parser *p);
const struct jdom_error *jdom_parser_error(const struct jdom_parser *p);
size_t jdom_parser_documents(const struct jdom_parser *p);
size_t jdom_parser_skipped(const struct jdom_parser *p);
```

`struct jdom_parser` is storage of a fixed size
(`JDOM_PARSER_STORAGE_SIZE`, 1024 bytes), so it can live on the stack, but
its contents are private. Don't copy a parser once it has been initialized.
Unlike the accessors and the writer functions, the parser functions don't
accept a `NULL` parser.

### jdom_parser_init

Prepares `p` to parse with `flags` (jstrm flags and jdom
[options](#options)). Add patterns with
[`jdom_parser_match`](#jdom_parser_match) before the first
`jdom_parser_update`. A parser with no patterns only checks its input.

### jdom_parser_set_max_string

Limits the length in bytes of any one string or key, as
[`jstrm_set_max_string`](jstrm.md#jstrm_set_max_string) does. Call it after
`jdom_parser_init` and before the first `jdom_parser_update`.

### jdom_parser_set_max_depth

Limits how deeply arrays and objects may nest, as
[`jstrm_set_max_depth`](jstrm.md#jstrm_set_max_depth) does (default 1024).
jdom doesn't recurse on nesting, so any limit is safe for the C stack. Call
it after `jdom_parser_init` and before the first `jdom_parser_update`.

### jdom_parser_update

Parses the next piece of input. Pieces may be split anywhere. Returns `false`
once there has been a fatal error; after that, further calls do nothing.

### jdom_parser_finish

Ends the input, delivers the last document if it is complete, and frees all
of the parser's memory, its patterns included. Always call it, even after an
error. Returns `true` if there was no fatal error.

### jdom_parser_error

The first fatal error, or one with `code` 0 if there was none. Valid until
`p` is reinitialized, including after `jdom_parser_finish`.

### jdom_parser_documents, jdom_parser_skipped

The number of documents completed, and, with `JSTRM_RECOVER_LINES`, the
number of lines dropped because of errors. A dropped line's error isn't
reported through `jdom_parser_error`, since it is not fatal; only the count
is kept. Both may be called after `jdom_parser_finish`.

### Example

```c
#include <stdio.h>
#include "jdom.h"

static bool on_doc(void *cargo, const struct jdom_match *m)
{
    long *total = cargo;
    int64_t qty;
    if (jdom_get_int64(jdom_object_get(m->value, "qty"), &qty)) *total += qty;
    return true;
}

int main(void)
{
    long total = 0;
    struct jdom_parser p;
    jdom_parser_init(&p, JSTRM_RECOVER_LINES);
    jdom_parser_match(&p, ".", 0, on_doc, &total, NULL);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        if (!jdom_parser_update(&p, buf, n)) break;
    }
    bool ok = jdom_parser_finish(&p);
    if (!ok) fprintf(stderr, "%s\n", jdom_parser_error(&p)->message);
    printf("total %ld from %zu records, %zu bad lines\n", total,
           jdom_parser_documents(&p), jdom_parser_skipped(&p));
    return ok ? 0 : 1;
}
```

Because each document's memory is reused for the next, this runs in memory
proportional to the largest record, not to the input.

## Matches

A match calls you back with each value that completes at a path you name.
The pattern `.` names each whole document; other patterns name values
inside documents, delivered as soon as each one is complete, without
waiting for the rest of the document. With `JDOM_MATCH_DETACH` the values
are also dropped from the document after the callback, so a huge array, or
one that arrives slowly over a network, is processed in the memory of one
element.

```c
struct jdom_match {
    const struct jdom_value *value; /* borrowed: valid until the callback returns */
    const struct jdom_doc *doc;     /* for a "." match, the finished document; else NULL */
    int pattern;                    /* the id jdom_parser_match returned */
    size_t document;                /* which top-level document, from 0 */
    size_t index;                   /* position in its array or object; SIZE_MAX for "." */
    const char *key;                /* its member key (NUL-terminated), or NULL */
    size_t key_len;
};

typedef bool (*jdom_match_cb)(void *cargo, const struct jdom_match *m);

#define JDOM_MATCH_DETACH (1u << 0)

int jdom_parser_match(struct jdom_parser *p, const char *pattern, unsigned options,
                      jdom_match_cb cb, void *cargo, struct jdom_error *err);
```

### Patterns

Patterns are jq paths:

| Pattern | Names |
|---|---|
| `.` | each document |
| `.name` | the member `name` of an object |
| `.["any key"]`, `."any key"` | a member whose key isn't only letters, digits and `_` |
| `[N]` | element N of an array (from 0) |
| `[]` | every element of an array, and every member of an object |

Steps follow one another: `.data[].id`, `.["a b"][0]`, `.choices[].delta.content`.
A `[` may follow a step without a dot, and may also have one (`.a[0]` and
`.a.[0]` are the same). `.name` is shorthand for `.["name"]`. Quoted keys
are JSON strings, with JSON's escapes, and must be valid UTF-8. Nothing
else is accepted: no whitespace outside strings, negative indexes, slices,
`..`, `?`, `|`, or filters.

`[N]` and `[]` never match a scalar, a name never matches an array element,
and `[N]` never matches an object member. So `.[42]` is element 42 of an
array, and `.["42"]` the member with key `"42"`.

`[]` matches both elements and members, as in jq. A callback that wants
only one kind, or only some keys, checks the match and returns `true` at
once for the rest: `m->key` is `NULL` for an array element and the key for
an object member.

For the input `{"a":42,"b":[1,2,3]}`:

| Pattern(s) | Callbacks, in order |
|---|---|
| `.b[]` | `1`, `2`, `3` (index 0, 1, 2), each as soon as it is parsed |
| `.b` | `[1,2,3]` (key `"b"`, index 1), when its `]` arrives |
| `.b[]` and `.b` | `1`, `2`, `3`, then `[1,2,3]` |
| `.b[]` detached, and `.b` | `1`, `2`, `3`, then `[]` |
| `.b[]` and `.` | `1`, `2`, `3`, then the document |
| `.a[]` | none |

### jdom_parser_match

Adds a pattern to `p`. Call it after `jdom_parser_init` and before the first
`jdom_parser_update` or `jdom_parser_finish`; a parser takes at most 64
patterns, `.` included. The pattern is copied. `options` is 0 or
`JDOM_MATCH_DETACH`. Several patterns may share a callback; `m->pattern`
tells them apart.

Returns the pattern's id (0 for the first, then 1, 2, ...), or -1 with `*err`
set if `err` isn't `NULL`:

- `jdom_err_pattern` for a syntax error (`err->offset` and `err->col` point
  into the pattern), a 65th pattern, or a call after parsing started
- `jdom_err_flags` for unknown options
- `jstrm_err_nomem` when out of memory

A failed call doesn't affect the parser.

### When callbacks are called

- **As values complete:** a scalar as soon as it is parsed, an array or
  object when it closes. Nested matches come innermost first. If several
  patterns match one value, they are called in the order they were added.
- **Before the document is known to be valid.** If the input turns out to
  be bad later, or a JSON Lines line is dropped by `JSTRM_RECOVER_LINES`,
  the values already delivered stand.
- **`.` is the exception:** it is called at the end of each document that
  completed, after every other match in it. `m->value` is the root,
  `m->doc` the document, and `m->document` its index. For other matches
  `m->doc` is `NULL`, because the document isn't finished.
- **Borrowed:** `m->value` and `m->key` are valid only until the callback
  returns. Copy what you keep with `jdom_clone`.
- **Duplicate keys:** a value that `JDOM_DUP_FIRST_WINS` discards isn't
  delivered; one that replaces an earlier value (`JDOM_DUP_LAST_WINS`) is.
- **`m->index`** is the value's position in its array or object, counting
  in input order, detached values and discarded duplicates included.
- **Stopping:** a callback returns `true` to continue, or `false` to stop
  parsing, which `jdom_parser_finish` reports as `jstrm_err_cancel`. A
  callback must not call `jdom_parser_update` or `jdom_parser_finish`.

### Detaching

With `JDOM_MATCH_DETACH`, after the value's callbacks it is dropped from its
parent and the memory it used is reused. Matches of enclosing values, and
`.`, see the document without it. For example, `.data[]` detached, plus
`.`, delivers each item and then the rest of the document, with an empty
`data`. A detached member is no longer considered by duplicate-key
checking. Detaching has no effect on `.`. With a `NULL` callback, a detached
pattern just drops values from the documents.

```c
/* each run as it arrives, in the memory of one run */
static bool on_run(void *cargo, const struct jdom_match *m)
{
    const char *branch = jdom_get_string(jdom_object_get(m->value, "headBranch"), NULL);
    if (branch != NULL) printf("run %zu: %s\n", m->index, branch);
    return true;
}

jdom_parser_init(&p, 0);
jdom_parser_match(&p, ".[]", JDOM_MATCH_DETACH, on_run, NULL, NULL);
```

## Documents

```c
const struct jdom_value *jdom_root(const struct jdom_doc *doc);
```

The document's root value.

```c
size_t jdom_doc_index(const struct jdom_doc *doc);
```

The document's position among the documents in the input: 0, 1, 2, and so
on. Documents dropped by `JSTRM_RECOVER_LINES` don't take a number. A clone's
index is 0.

```c
size_t jdom_doc_warnings(const struct jdom_doc *doc);
```

The number of recoverable problems in the document: invalid UTF-8 or unpaired
surrogates that were replaced with U+FFFD. A clone's count is 0.

```c
size_t jdom_doc_memory(const struct jdom_doc *doc);
```

The bytes of memory the document holds. For a parsed document this includes
unused space in its last memory block; a clone is allocated at its exact size.
After edits, it includes storage that replaced values no longer use.

```c
size_t jdom_doc_truncated(const struct jdom_doc *doc);
```

For a clone, the number of containers that `jdom_clone`'s depth limit
replaced with null; 0 for anything else.

```c
void jdom_doc_free(struct jdom_doc *doc);
```

Frees an owned document (from `jdom_parse`, `jdom_parse_all`, `jdom_clone`,
or `jdom_doc_new`). Does nothing for `NULL` or for a borrowed document.

## Values

```c
enum jdom_type {
    JDOM_MISSING = 0, /* only for a NULL value pointer */
    JDOM_NULL,
    JDOM_BOOL,
    JDOM_INT,    /* fits int64_t */
    JDOM_UINT,   /* above INT64_MAX, fits uint64_t */
    JDOM_DOUBLE, /* a fraction or exponent, a larger integer, NaN, Infinity */
    JDOM_STRING,
    JDOM_ARRAY,
    JDOM_OBJECT,
};

enum jdom_type jdom_type(const struct jdom_value *v);
```

The value's type, or `JDOM_MISSING` for `NULL`. A number's type follows from
how it was written, as described for
[jstrm's number callbacks](jstrm.md#values): `10` is `JDOM_INT`, `10.0` and
`1e1` are `JDOM_DOUBLE`.

```c
bool jdom_is_null(const struct jdom_value *v);
```

`true` if `v` is a JSON `null` (including a null that replaced a container in
a [clone](#cloning)); `false` for anything else, including `NULL`.

```c
bool jdom_get_bool(const struct jdom_value *v, bool *out);
```

If `v` is `true` or `false`, stores it in `*out` and returns `true`;
otherwise returns `false` and leaves `*out` alone.

### Numbers

```c
bool jdom_get_int64(const struct jdom_value *v, int64_t *out);
bool jdom_get_uint64(const struct jdom_value *v, uint64_t *out);
bool jdom_get_double(const struct jdom_value *v, double *out);
```

Each stores the number in `*out` and returns `true` if the conversion is
exact. Otherwise it returns `false` and leaves `*out` alone.

| Function | Succeeds for |
|---|---|
| `jdom_get_int64` | `JDOM_INT`; a `JDOM_DOUBLE` that is a whole number in range (`1e3`, `-0.0`) |
| `jdom_get_uint64` | a non-negative `JDOM_INT`; `JDOM_UINT`; a `JDOM_DOUBLE` that is a whole number from 0 to below 2^64 |
| `jdom_get_double` | any number. Integers above 2^53 are rounded to the nearest double |

So `2.5` fails `jdom_get_int64`, `-1` fails `jdom_get_uint64`, and
`18446744073709551615` fails `jdom_get_int64` but succeeds with
`jdom_get_uint64`.

```c
int jdom_double_precision(const struct jdom_value *v);
```

For a `JDOM_DOUBLE`, the number of significant digits it had in the input
(0 to 17), as jstrm reports it; for example, 3 for `2.50`. It is 0 for `NaN`,
`Infinity`, and zeros such as `0.0`, and for a double set with
`jdom_set_double`. Returns -1 if `v` is not a double. The writer uses it to
write numbers with their original digits.

### Strings

```c
const char *jdom_get_string(const struct jdom_value *v, size_t *len);
```

If `v` is a string, returns its UTF-8 bytes and, if `len` is not `NULL`,
stores the length in `*len`. The bytes are NUL-terminated, but a string may
contain NUL (from `\u0000`), so use `len` when that matters. Returns `NULL` if
`v` is not a string.

## Arrays

```c
size_t jdom_array_size(const struct jdom_value *a);
const struct jdom_value *jdom_array_get(const struct jdom_value *a, size_t i);
const struct jdom_value *jdom_array_begin(const struct jdom_value *a);
const struct jdom_value *jdom_array_end(const struct jdom_value *a);
```

- `jdom_array_size`: the number of elements; 0 if `a` is not an array.
- `jdom_array_get`: element `i`, or `NULL` if `a` is not an array or `i` is
  out of range.
- `jdom_array_begin` and `jdom_array_end`: the elements as a range, for

  ```c
  for (const struct jdom_value *e = jdom_array_begin(a); e != jdom_array_end(a); ++e)
  ```

  Both are `NULL` if `a` is not an array, so the loop doesn't run. For an
  empty array they are equal (and may be `NULL`).

## Objects

```c
size_t jdom_object_size(const struct jdom_value *o);
const struct jdom_value *jdom_object_get(const struct jdom_value *o, const char *key);
const struct jdom_value *jdom_object_getn(const struct jdom_value *o, const char *key,
                                          size_t key_len);
const struct jdom_member *jdom_object_begin(const struct jdom_value *o);
const struct jdom_member *jdom_object_end(const struct jdom_value *o);
```

- `jdom_object_size`: the number of members, counting duplicated keys
  separately unless a [duplicate policy](#duplicate-keys) removed them; 0 if
  `o` is not an object.
- `jdom_object_get`: the value of the member named by the NUL-terminated
  `key`, or `NULL` if there is none (or `o` is not an object, or `key` is
  `NULL`).
- `jdom_object_getn`: the same for a key of `key_len` bytes, which may
  contain NUL.
- `jdom_object_begin` and `jdom_object_end`: the members in input order, as a
  range, with the same conventions as for arrays:

  ```c
  for (const struct jdom_member *m = jdom_object_begin(o); m != jdom_object_end(o); ++m)
      printf("%.*s\n", (int)m->key_len, m->key);
  ```

If an object has more than one member with the key, the lookup returns the
last one by default, or the first with `JDOM_DUP_KEEP_FIRST`; see
[Duplicate keys](#duplicate-keys). Lookups compare keys byte for byte and
scan the members, so they take time proportional to the object's size. For
repeated lookups in a large object, iterate over it once instead.

## JSON Pointer

```c
const struct jdom_value *jdom_pointer(const struct jdom_value *root, const char *ptr);
const struct jdom_value *jdom_pointern(const struct jdom_value *root, const char *ptr,
                                       size_t len);
```

Finds a value by [RFC 6901](https://www.rfc-editor.org/rfc/rfc6901) JSON
Pointer. `jdom_pointer` takes a NUL-terminated pointer; `jdom_pointern` takes
`len` bytes.

- `""` is `root` itself.
- Otherwise the pointer is a series of `/`-prefixed tokens, each a member key
  or array index: `/items/0/name`.
- In a token, `~1` stands for `/` and `~0` for `~`: `/a~1b` names the member
  `a/b`.
- An array index must be decimal without leading zeros (`0`, `17`, not
  `01`).

Returns `NULL` if a step is not found, the pointer is malformed (it doesn't
start with `/`, or has a `~` not followed by `0` or `1`), or `root` is `NULL`.
The token `-`, which RFC 6901 defines as the position after the last element,
is never found. Object steps follow the same duplicate-key rule as
`jdom_object_get`.

```c
double price;
if (jdom_get_double(jdom_pointer(root, "/items/3/price"), &price)) ...
```

## Cloning

```c
#define JDOM_CLONE_ALL 0u

struct jdom_doc *jdom_clone(const struct jdom_value *v, unsigned max_depth);
```

Deep-copies `v` and everything below it into a new owned document, whose root
is the copy of `v`. The clone is a single allocation of exactly the size it
needs. Free it with `jdom_doc_free`. Returns `NULL` if `v` is `NULL` or memory
runs out.

`v` may be any value in any document, borrowed or owned; cloning is how you
keep part of a borrowed document after the callback returns.

`max_depth` limits how much is copied. With `JDOM_CLONE_ALL`, everything is
copied. Otherwise it is the number of container levels kept below `v`: `v` is
level 0, its children are level 1, and so on. A container (array or object)
at level `max_depth` is replaced by a `null`. Scalars at that level are kept.

```c
/* {"id":7,"tags":["a"],"owner":{"name":"x","roles":[1]}} */
jdom_clone(root, 1);  /* {"id":7,"tags":null,"owner":null}                       2 truncated */
jdom_clone(root, 2);  /* {"id":7,"tags":["a"],"owner":{"name":"x","roles":null}} 1 truncated */
jdom_clone(root, JDOM_CLONE_ALL);  /* everything */
```

`max_depth` doesn't apply to `v` itself: `jdom_clone(v, 1)` of an array copies
the array and its scalar elements.

Replacement nulls are marked, so they can be told apart from nulls that were
in the input:

```c
bool jdom_is_truncated(const struct jdom_value *v);
enum jdom_type jdom_truncated_type(const struct jdom_value *v);
size_t jdom_truncated_size(const struct jdom_value *v);
```

- `jdom_is_truncated`: `true` for a null that a clone put in place of a
  container. `jdom_is_null` is also `true` for it.
- `jdom_truncated_type`: the type it replaced, `JDOM_ARRAY` or `JDOM_OBJECT`;
  `JDOM_MISSING` for any other value.
- `jdom_truncated_size`: the element or member count of the container it
  replaced; 0 for any other value.

`jdom_doc_truncated` on the clone gives the number of replacements. Cloning a
clone keeps the marks, but the new document's count covers only containers
that the new clone replaced.

A clone can be modified. Objects created in it look up the first occurrence
of a duplicated key if any object it copied does (`JDOM_DUP_KEEP_FIRST`).


## Modifying documents

Owned documents can be modified in place: those from `jdom_parse`,
`jdom_parse_all`, `jdom_clone`, and `jdom_doc_new`. A borrowed document
can't be; clone it first.

```c
struct jdom_doc *jdom_doc_new(unsigned flags);
```

A new owned document whose root is `null`. `flags` may be 0 or
`JDOM_DUP_KEEP_FIRST`, which makes objects created in the document look up
the first occurrence of a duplicated key. Any other flag returns `NULL`, as
running out of memory does.

```c
struct jdom_value *jdom_mut(struct jdom_doc *doc, const struct jdom_value *v);
```

`v` as a modifiable pointer, if `doc` is owned and `v` belongs to it: its
root, or a value stored in its memory. Returns `NULL` otherwise, and for
`NULL` arguments. Find values with the usual accessors, then ask for a
modifiable pointer:

```c
struct jdom_value *items = jdom_mut(doc, jdom_pointer(jdom_root(doc), "/items"));
```

The check costs one comparison per memory block of the document. There are
few blocks, since they double in size up to 16 MiB.

### Setting values

```c
bool jdom_set_null(struct jdom_doc *doc, struct jdom_value *v);
bool jdom_set_bool(struct jdom_doc *doc, struct jdom_value *v, bool b);
bool jdom_set_int64(struct jdom_doc *doc, struct jdom_value *v, int64_t i);
bool jdom_set_uint64(struct jdom_doc *doc, struct jdom_value *v, uint64_t u);
bool jdom_set_double(struct jdom_doc *doc, struct jdom_value *v, double d);
bool jdom_set_string(struct jdom_doc *doc, struct jdom_value *v, const char *s, size_t len);
bool jdom_set_array(struct jdom_doc *doc, struct jdom_value *v);   /* empty */
bool jdom_set_object(struct jdom_doc *doc, struct jdom_value *v);  /* empty */
bool jdom_set_copy(struct jdom_doc *doc, struct jdom_value *v, const struct jdom_value *src);
```

Each setter replaces whatever `v` held.

- `jdom_set_uint64` stores a `JDOM_INT` if the value fits `int64_t`, as the
  parser does.
- A double set with `jdom_set_double` has no recorded precision
  (`jdom_double_precision` gives 0). The writer writes it in the shortest
  form that reads back to the identical double, such as `0.1`.
- `jdom_set_string` copies `len` bytes, which must be valid UTF-8; NUL is
  allowed. `s` may be `NULL` if `len` is 0. Invalid UTF-8 fails, so every
  string in a document is valid and the writer never produces invalid JSON.
- `jdom_set_copy` replaces `v` with a deep copy of `src`, which may be in any
  document, borrowed or owned, including `doc` itself or a value inside `v`.
- Values are always copied, never shared, so editing one place in a tree
  can't change another.

### Arrays and objects

```c
struct jdom_value *jdom_array_append(struct jdom_doc *doc, struct jdom_value *a);
struct jdom_value *jdom_array_insert(struct jdom_doc *doc, struct jdom_value *a, size_t i);
bool jdom_array_remove(struct jdom_doc *doc, struct jdom_value *a, size_t i);

struct jdom_value *jdom_object_put(struct jdom_doc *doc, struct jdom_value *o, const char *key);
struct jdom_value *jdom_object_putn(struct jdom_doc *doc, struct jdom_value *o,
                                    const char *key, size_t key_len);
struct jdom_value *jdom_object_add(struct jdom_doc *doc, struct jdom_value *o, const char *key);
struct jdom_value *jdom_object_addn(struct jdom_doc *doc, struct jdom_value *o,
                                    const char *key, size_t key_len);
size_t jdom_object_remove(struct jdom_doc *doc, struct jdom_value *o, const char *key);
size_t jdom_object_removen(struct jdom_doc *doc, struct jdom_value *o,
                           const char *key, size_t key_len);
bool jdom_object_remove_at(struct jdom_doc *doc, struct jdom_value *o, size_t i);
```

The calls that add an entry return a pointer to its value. The value starts
as `null`, ready for a setter.

- `jdom_array_insert` inserts before element `i`; `i` may be the array's size,
  which is what `jdom_array_append` does. `jdom_array_remove` removes element
  `i`.
- `jdom_object_put` returns the value of the member `jdom_object_get` would
  find (the last one with the key, or the first if the object looks up first
  occurrences), or adds a member if there is none.
- `jdom_object_add` always adds a member, even if the key is already there.
  It is O(1), while `put` scans the object; use `add` to build large objects
  whose keys you know are unique.
- `jdom_object_remove` removes every member with the key and returns how many
  there were. `jdom_object_remove_at` removes the `i`-th member in iteration
  order.
- Keys are copied, and must be valid UTF-8; they may contain NUL with the `n`
  variants.

Appending is amortized O(1). Inserting and removing shift the later entries.

### Chaining and failure

Every call accepts `NULL` and then fails, like the accessors, so a chain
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

A call fails (returning `false`, `NULL`, or 0) for any of these:

- a `NULL` argument, or a borrowed document
- the wrong type, such as `jdom_array_append` on an object
- an index out of range
- more than 2^32 - 1 bytes or entries
- invalid UTF-8
- lack of memory

A failed call leaves the document's contents unchanged.

### Pointer validity

This works like a C++ `std::vector`:

- Adding or removing entries in a container may move its direct children.
  Pointers to them become invalid, including one an earlier append returned.
  Look them up again (or keep the container's pointer and an index).
- Pointers to the container itself, and to values nested more deeply, stay
  valid.
- A setter invalidates pointers into the value's old contents.

### Memory

Edits allocate from the document's arena; a clone gets one on its first
edit. Replaced strings and outgrown child arrays stay allocated until the
document is freed, and `jdom_doc_memory` counts them. To compact a heavily
edited document, clone it and free the original.

## Writing JSON

```c
typedef bool (*jdom_write_cb)(void *cargo, const char *bytes, size_t n);
bool jdom_write(const struct jdom_value *v, unsigned flags, jdom_write_cb out, void *cargo);

char *jdom_write_string(const struct jdom_value *v, unsigned flags, size_t *len);
void jdom_free(void *p);
```

`jdom_write` writes `v` as JSON, passing the text to `out(cargo, bytes, n)`
in pieces. `out` returns `true` to continue, or `false` to stop. `jdom_write`
returns `false` in these cases:

- `v` is `NULL`
- `out` stopped it
- a NaN or infinity met `JDOM_WRITE_NONFINITE_ERROR`
- memory ran out (only possible with `JDOM_WRITE_SORT_KEYS`, or a tree more
  than 32 levels deep)

`jdom_write_string` writes `v` to a newly allocated NUL-terminated string,
stores its length in `*len` if `len` is not `NULL`, and returns it. Free it
with `jdom_free`. Returns `NULL` on failure.

The writer doesn't recurse, so it handles trees of any depth.

### Write options

`flags` is a combination of these; 0 gives compact, strict RFC 8259 JSON.

| Option | Effect |
|---|---|
| `JDOM_WRITE_INDENT(n)` | one element or member per line, indented by `n` spaces (1-8) per level, with a space after each `:`; empty containers stay `[]` and `{}` |
| `JDOM_WRITE_PRETTY` | `JDOM_WRITE_INDENT(2)` |
| `JDOM_WRITE_TABS` | like `JDOM_WRITE_INDENT`, with one tab per level |
| `JDOM_WRITE_ASCII` | every non-ASCII character as a `\uXXXX` escape (a surrogate pair above U+FFFF), so the output is pure ASCII |
| `JDOM_WRITE_SORT_KEYS` | members in bytewise key order (a shorter key first if one is a prefix of the other); duplicates keep their relative order. The tree isn't changed |
| `JDOM_WRITE_SHORTEST` | every double in the shortest form that reads back exactly, instead of its recorded precision |
| `JDOM_WRITE_NONFINITE_NULL` | NaN and infinities as `null` (the default) |
| `JDOM_WRITE_NONFINITE_ERROR` | NaN and infinities make the write fail |
| `JDOM_WRITE_NONFINITE_JSON5` | `NaN`, `Infinity`, and `-Infinity`; the output is then JSON5, not strict JSON |
| `JDOM_WRITE_ESCAPE_SLASH` | `/` as `\/` |
| `JDOM_WRITE_ESCAPE_HTML` | `<`, `>`, and `&` as `<`, `>`, and `&`, for JSON inside an HTML `<script>` |
| `JDOM_WRITE_ESCAPE_JS` | U+2028 and U+2029 as ` ` and ` `, for JavaScript older than ES2019 |
| `JDOM_WRITE_CRLF` | line breaks are `\r\n` |
| `JDOM_WRITE_FINAL_NEWLINE` | end the output with a line break |

`JDOM_WRITE_INDENT_MASK` and `JDOM_WRITE_NONFINITE_MASK` select those
fields.

Bits 14 to 31 are reserved, and so is the fourth value of the NONFINITE
field (`3u << 7`). With any of them, `jdom_write` and `jdom_write_string`
fail, and a streaming writer fails every call, so a program that uses an
option from a newer version fails cleanly with an older library.

### What is written

- Strings are escaped minimally: `"`, `\`, and control characters (`\n`,
  `\t`, and so on, and `\u00XX` for the rest). Other characters are written
  as they are unless an escape option says otherwise.
- Integers are written exactly.
- A parsed double is written with the number of significant digits it had in
  the input, so `2.50` becomes `2.5`. A double without a recorded precision
  (from `jdom_set_double` or `jdom_writer_double`), or any double with
  `JDOM_WRITE_SHORTEST`, is written in the shortest form that reads back to
  the identical double. Either way it reads back as a double: a whole number
  gets `.0` (`100.0`) or an exponent (`1e2` becomes `1e+02`). The decimal
  point is always `.`, whatever the locale.
- Duplicate keys in the tree are written.

Parsing the output gives an equal tree, apart from non-finite numbers
becoming `null`, and writing that tree again gives identical text. jdom's
tests check both for every file in JSONTestSuite.

```c
char *s = jdom_write_string(jdom_root(doc), JDOM_WRITE_PRETTY | JDOM_WRITE_SORT_KEYS, NULL);
if (s != NULL) {
    puts(s);
    jdom_free(s);
}
```

### The streaming writer

`struct jdom_writer` writes JSON from a sequence of calls, with no tree, with
the same options and output as `jdom_write`.

```c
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
bool jdom_writer_value(struct jdom_writer *w, const struct jdom_value *v);
bool jdom_writer_finish(struct jdom_writer *w);
```

```c
struct jdom_writer w;
jdom_writer_init(&w, JDOM_WRITE_PRETTY, out, cargo);
jdom_writer_begin_object(&w);
jdom_writer_key(&w, "id", 2);
jdom_writer_int64(&w, 7);
jdom_writer_key(&w, "data", 4);
jdom_writer_value(&w, jdom_root(doc));   /* a whole tree as one value */
jdom_writer_end_object(&w);
if (!jdom_writer_finish(&w)) ...
```

- `struct jdom_writer` is storage of a fixed size
  (`JDOM_WRITER_STORAGE_SIZE`, 4608 bytes, mostly a 4 KiB output buffer), so
  it can live on the stack, but its contents are private. Don't copy one once
  it has been initialized.
- The writer checks the structure. These fail the call:
  - a key outside an object, or a value where a key is due
  - an end that doesn't match, or that leaves a key without a value
  - a second top-level value
  - a key or string that isn't valid UTF-8
  - a NaN or infinity with `JDOM_WRITE_NONFINITE_ERROR`

  After a call fails, every later call fails too, so it's enough to check
  `jdom_writer_finish`.
- `jdom_writer_value` writes a tree or subtree as one value, and
  `JDOM_WRITE_SORT_KEYS` applies within it. Members passed one at a time are
  written in the order given.
- Always call `jdom_writer_finish`: it flushes the output and frees any
  memory, which is needed only for nesting more than 32 levels deep. It
  returns `true` if exactly one complete value was written and every call
  succeeded.

## Options

jdom takes jstrm's flags and its own options in one `unsigned`: jstrm uses
the low 16 bits (`JSTRM_FLAGS_MASK`) and jdom the high 16. Any of
[jstrm's flags](jstrm.md#flags) may be used.

```c
jdom_parser_init(&p, JSTRM_JSON5 | JDOM_DUP_LAST_WINS);
```

### Duplicate keys

RFC 8259 says object keys SHOULD be unique, but doesn't require it. Bits 16 to
18 select what jdom does with a key that appears more than once in an object:

| Option | Bits | Members stored | Lookups return |
|---|---|---|---|
| `JDOM_DUP_KEEP_LAST` | `000` | all, in input order (default) | the last occurrence |
| `JDOM_DUP_KEEP_FIRST` | `001` | all, in input order | the first occurrence |
| `JDOM_DUP_LAST_WINS` | `010` | one per key: the last value, in the first one's position | the only occurrence |
| `JDOM_DUP_FIRST_WINS` | `011` | one per key: the first value | the only occurrence |
| `JDOM_DUP_ERROR` | `1xx` | the document is rejected with `jdom_err_duplicate_key` | |

```
{"a":1,"b":2,"a":3}

KEEP_LAST, KEEP_FIRST   {"a":1,"b":2,"a":3}
LAST_WINS               {"a":3,"b":2}
FIRST_WINS              {"a":1,"b":2}
ERROR                   error 100 at offset 16 (the colon after the second "a")
```

The default keeps everything, so jdom accepts all RFC 8259 JSON and
`jdom_write` reproduces it. The keep options (`00x`) cost nothing. The others
check every key: objects of up to 16 members are scanned, and larger ones use
a hash index, so the check stays fast for large objects.

With `JDOM_DUP_FIRST_WINS`, a later duplicate's value is still parsed and must
be valid; it is then discarded. With `JDOM_DUP_ERROR` and
`JSTRM_RECOVER_LINES`, a duplicate drops only the line it is on.

`JDOM_DUP_SHIFT` (16) and `JDOM_DUP_MASK` give the field's position and mask.

### Reserved bits

Bits 19 to 31 are reserved for future jdom options. Setting one makes the
parser fail with `jdom_err_flags` before it parses anything:
`jdom_parser_update` and `jdom_parser_finish` return `false`, and
`jdom_parse` and `jdom_parse_all` return failure. jstrm's reserved bits (8 to
15) fail the same way, with `jstrm_err_flags`. A program that uses an option
from a newer version therefore fails cleanly with an older library.

## Errors

```c
struct jdom_error {
    int code;       /* 0 if there was no error */
    size_t offset;  /* 0-based byte offset in the input */
    size_t line;    /* 1-based */
    size_t col;     /* 1-based, in code points */
    char message[96];
};

const char *jdom_strerror(int code);
```

`code` is one of [jstrm's error codes](jstrm.md#error-codes), or one of
jdom's:

| Code | Value | Meaning |
|---|---|---|
| `jdom_err_duplicate_key` | 100 | a duplicate key, with `JDOM_DUP_ERROR`. The position is the `:` after the repeated key |
| `jdom_err_too_large` | 101 | a string, key, array, or object with more than 2^32 - 1 bytes or entries |
| `jdom_err_flags` | 102 | flags not allowed by the function, such as `JSTRM_MULTI_VALUE` for `jdom_parse`, or [reserved bits](#reserved-bits) |
| `jdom_err_pattern` | 103 | a bad [`jdom_parser_match`](#jdom_parser_match) pattern, a 65th pattern, or one added after parsing started. The position is in the pattern |

The values are fixed: later versions may add codes, but never change these.

`message` is a specific description, such as `"expected } or ,"`.
`jdom_strerror(code)` gives the general description of a code, such as
`"duplicate object key"`, for jdom's and jstrm's codes alike.

Recoverable Unicode problems are not errors; they are counted by
`jdom_doc_warnings` (unless `JSTRM_STRICT_UNICODE` makes them fatal). With
`JSTRM_RECOVER_LINES`, errors that drop a line are counted by
`jdom_parser_skipped` and are not reported as errors.

## Memory, limits, and threads

**Memory.** A parsed document lives in an arena: blocks starting at 64 KiB
and doubling up to 16 MiB. The streaming parser keeps its blocks after each
document and reuses them for the next, so a stream of small documents
allocates almost nothing after the first. A value is 16 bytes and an object
member 32, plus each string's bytes; expect a parsed tree to take about 1.3
to 2.6 times the size of the input, depending on how much of it is strings.

When `jdom_parse` or `jdom_parse_all` returns a document, it hands over the
arena if the arena is at least half full, and otherwise returns an
exact-size clone and keeps the arena for the next document.

jdom allocates through `JDOM_MALLOC`, `JDOM_REALLOC`, and `JDOM_FREE`, which
default to jstrm's [allocation hooks](jstrm.md#memory). So compiling both
libraries with `-DJSTRM_MALLOC=...` etc. replaces the allocator for both.
Define the `JDOM_` names to replace jdom's separately. Out of memory is
reported as `jstrm_err_nomem`, never a crash, and everything allocated is
freed.

**Limits.** jstrm's [limits](jstrm.md#limits) apply: 1024 levels of nesting
and 16 MiB strings by default. In addition, a string or container may hold at
most 2^32 - 1 bytes or entries (`jdom_err_too_large`).

**Threads.** A parser may be used by one thread at a time; separate parsers
are independent. Any number of threads may read an owned document at once,
as long as none is modifying it. A document being modified belongs to one
thread. jdom has no global state; the writer reads the locale's decimal
point (`localeconv`) once per write, which is safe as long as no thread
changes the locale while writing.

## Speed

On one core of a recent x86-64 machine with `-O3`, jstrm alone parses 180 to
480 MB/s, depending on how much of the input is strings. jdom builds trees
at about 130 MB/s for input of many small values, and at nearly jstrm's
speed for string-heavy input. It writes at 180 to 500 MB/s. Doubles with up
to 15 significant digits are formatted without `printf`; doubles needing 16
or 17 digits use it, and are slower.
