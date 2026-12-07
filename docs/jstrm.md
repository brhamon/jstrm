# jstrm API reference

jstrm is a streaming JSON parser with SAX-style callbacks. Everything is
declared in `jstrm.h`; link with `libjstrm.a`.

- [Overview](#overview)
- [Parser lifecycle](#parser-lifecycle): `jstrm_init`, `jstrm_update`, `jstrm_finish`, `jstrm_set_max_string`, `jstrm_set_max_depth`
- [Callbacks](#callbacks): `struct jstrm_sax` and the callback types
- [Flags](#flags)
- [Errors](#errors): `jstrm_parse_error_cb`, error codes, `jstrm_strerror`
- [Status and position](#status-and-position): `jstrm_errors`, `jstrm_warnings`, `jstrm_documents`, `jstrm_flags`, `jstrm_position`, `jstrm_state_name`
- [Utility](#utility): `jstrm_utf8_to_json_string`, `jstrm_free`
- [Version](#version): `JSTRM_VERSION`, `jstrm_version`, `jstrm_version_string`
- [Limits](#limits)
- [Numbers and locales](#numbers-and-locales)
- [Memory](#memory)
- [Thread safety](#thread-safety)

## Overview

```c
struct jstrm p;
jstrm_init(&p, &callbacks, my_context, flags);
while (more input)
    if (!jstrm_update(&p, piece, piece_len)) break;
bool ok = jstrm_finish(&p);
```

The parser is a `struct jstrm` that you allocate, usually on the stack. It is
storage of a fixed size (`JSTRM_STORAGE_SIZE`, 512 bytes) whose contents are
private, so it can change between versions without changing the ABI. Don't
copy a parser once it has been initialized. The parser pointer passed to the
functions must not be `NULL`.
You give it a table of callbacks and a `cargo` pointer, which every callback
receives as its first argument.

Input must be UTF-8. Pieces passed to `jstrm_update` are consecutive parts of
one input. They may be split anywhere, even inside a UTF-8 character, a
number, or an escape sequence, and the callbacks are the same however the
input is split.

## Parser lifecycle

### jstrm_init

```c
void jstrm_init(struct jstrm *self, const struct jstrm_sax *vtab, void *cargo,
                unsigned flags);
```

Prepares `self` for a new parse. It does not allocate memory.

| Parameter | Meaning |
|---|---|
| `self` | the parser to initialize |
| `vtab` | the callbacks. jstrm keeps the pointer, so the table must outlive the parse; a `static const` table is typical |
| `cargo` | passed unchanged as the first argument of every callback |
| `flags` | `0` for strict RFC 8259, or a combination of the [flags](#flags). Only the low 16 bits (`JSTRM_FLAGS_MASK`) are used; the rest are ignored, which leaves them free for libraries such as jdom |

`JSTRM_RECOVER_LINES` implies `JSTRM_JSONL`, which implies
`JSTRM_MULTI_VALUE`; `jstrm_init` sets the implied flags itself.

### jstrm_update

```c
bool jstrm_update(struct jstrm *self, const char *input, size_t input_sz);
```

Parses the next `input_sz` bytes of input, making callbacks as values are
recognized. jstrm copies what it needs, so `input` can be reused once the call
returns.

Returns `true` if there has been no fatal error so far, and `false` once there
has been one. After a fatal error, further calls do nothing and return
`false`, so you can stop feeding input at the first `false`. Recoverable
errors (warnings) don't make it return `false`.

A value at the end of a piece may not be complete yet. For example, `12` may
be the start of `123`. Such a value is delivered when a later piece, or
`jstrm_finish`, shows that it is complete.

### jstrm_finish

```c
bool jstrm_finish(struct jstrm *self);
```

Ends the input: delivers any value still pending, checks that the input is
complete, and frees all memory the parser allocated. Always call it, even
after an error. After it returns, `self` may be reinitialized with
`jstrm_init` or discarded.

Returns `true` only if the parse had no fatal errors, and:

- without `JSTRM_MULTI_VALUE`, the input was exactly one complete value
  (surrounded by optional whitespace);
- with `JSTRM_MULTI_VALUE` or `JSTRM_JSONL`, the input was any number of
  complete values, including none. Input that ends inside a value is an
  error, or with `JSTRM_RECOVER_LINES`, an abandoned line.

The status functions below may still be called after `jstrm_finish`.

### jstrm_set_max_string

```c
void jstrm_set_max_string(struct jstrm *self, size_t max_bytes);
```

Limits the length in bytes (as UTF-8) of any one string or key. A longer one
is the fatal error `jstrm_err_str_too_long`. The default is
`JSTRM_DEFAULT_MAX_STRING` (16 MiB); pass `SIZE_MAX` for no limit. Call it
after `jstrm_init` and before the first `jstrm_update`.

The limit bounds the parser's memory use: apart from the input buffer, which
holds only the unconsumed part of the current piece, jstrm's memory is the
string being collected.

### jstrm_set_max_depth

```c
void jstrm_set_max_depth(struct jstrm *self, unsigned max_depth);
```

Limits how deeply arrays and objects may nest. A scalar has depth 0, `[1]`
depth 1, and `[[1]]` or `{"a":{}}` depth 2. Input that nests deeper is the
fatal error `jstrm_err_nest_too_deep`, reported at the `[` or `{` that went
too deep. The default is `JSTRM_DEFAULT_MAX_DEPTH` (1024); pass `UINT_MAX`
for no limit but memory. Call it after `jstrm_init` and before the first
`jstrm_update`.

The parser keeps up to 32 levels inside `struct jstrm` and moves to the heap
for deeper input, using about 2 bytes per level. The limit costs nothing in
speed; it exists to bound memory and to protect code that recurses once per
level, such as jdom's clone and writer.

## Callbacks

```c
struct jstrm_sax {
    jstrm_null_cb null_cb;
    jstrm_boolean_cb boolean_cb;
    jstrm_number_int_cb number_int_cb;
    jstrm_number_unsigned_cb number_unsigned_cb;
    jstrm_number_double_cb number_double_cb;
    jstrm_start_object_cb start_object_cb;
    jstrm_end_object_cb end_object_cb;
    jstrm_start_array_cb start_array_cb;
    jstrm_end_array_cb end_array_cb;
    jstrm_key_cb key_cb;
    jstrm_string_cb string_cb;
    jstrm_parse_error_cb parse_error_cb;
    jstrm_end_document_cb end_document_cb;
};
```

The layout of `struct jstrm_sax` is fixed for a major version: no callback is
added to it in a 1.x release, since a program built against an older version
would pass a shorter table. A new event would come with a new function to
install it.

Any member may be `NULL`, and that event is then ignored; designated
initializers make this convenient:

```c
static const struct jstrm_sax callbacks = {
    .string_cb = on_string,
    .parse_error_cb = on_error,
};
```

Every callback returns `bool`: `true` to continue, `false` to cancel the
parse. Cancelling is a fatal error with code `jstrm_err_cancel`, which is
reported to `parse_error_cb` like any other. The exception is
`parse_error_cb`, whose return value means something else; see
[Errors](#errors).

Callbacks must not call `jstrm_update` or `jstrm_finish` on the parser that
called them. The status functions, such as `jstrm_position`, may be called.

### Order of events

The callbacks follow the structure of the input:

```
{"a": [1, "x"], "b": null}

start_object  key("a")  start_array  number_int(1)  string("x")  end_array
              key("b")  null  end_object  end_document(true)
```

- In an object, `key_cb` precedes each member's value.
- `end_document_cb` follows each top-level value.
- A top-level scalar, such as the input `42`, is delivered when it ends, just
  before `end_document_cb`.
- When the input contains an error, the callbacks up to that point have still
  been made. With `JSTRM_RECOVER_LINES`, discard what was received for a
  line when `end_document_cb` is called with `complete = false`.

### Values

```c
typedef bool (*jstrm_null_cb)(void *cargo);
typedef bool (*jstrm_boolean_cb)(void *cargo, bool value);
```

`null`, `true`, and `false`.

```c
typedef bool (*jstrm_number_int_cb)(void *cargo, int64_t value);
typedef bool (*jstrm_number_unsigned_cb)(void *cargo, uint64_t value);
typedef bool (*jstrm_number_double_cb)(void *cargo, double value, int precision);
```

Numbers. Each number uses exactly one of these:

| Number | Callback |
|---|---|
| an integer (no fraction or exponent) from `INT64_MIN` to `INT64_MAX` | `number_int_cb` |
| an integer from `INT64_MAX + 1` to `UINT64_MAX` | `number_unsigned_cb` |
| anything else: a fraction or exponent (`1.0`, `1e3`), a larger integer, `NaN`, `Infinity` | `number_double_cb` |

`-0` is an integer, delivered as `0`; `-0.0` is a double, delivered as
negative zero. A number too large for a double, such as `1e999`, is delivered
as infinity. Doubles are correctly rounded and don't depend on the
program's locale; see [Numbers and locales](#numbers-and-locales).

`precision` is the number of significant digits in the input, from 0 to 17
(`DBL_DECIMAL_DIG`): leading zeros don't count, and digits beyond 17 are
capped at 17. `printf("%.*g", precision, value)` reproduces the input's
digits; for example, `2.50` has precision 3. It is 0 for `NaN` and
`Infinity`, and for a zero with no nonzero digits, such as `0.0`.

With `JSTRM_JSON5_SYNTAX`, hexadecimal integers (`0x1F`) are delivered as
integers and a leading `+` is accepted.

```c
typedef bool (*jstrm_string_cb)(void *cargo, const char *str, size_t sz);
typedef bool (*jstrm_key_cb)(void *cargo, const char *key, size_t sz);
```

A string value, and an object key. The text is UTF-8 with escapes decoded. It
is **borrowed**: the pointer is valid only until the callback returns, so copy
the bytes to keep them. It is NUL-terminated for convenience, but `sz` is the
length: `\u0000` in the input appears as an embedded zero byte.

The text is always valid UTF-8. Invalid UTF-8 in the input and unpaired
surrogate escapes (such as a lone `\ud800`) are replaced with U+FFFD and
reported as recoverable warnings, unless `JSTRM_STRICT_UNICODE` makes them
errors.

### Containers

```c
typedef bool (*jstrm_start_object_cb)(void *cargo);
typedef bool (*jstrm_end_object_cb)(void *cargo);
typedef bool (*jstrm_start_array_cb)(void *cargo);
typedef bool (*jstrm_end_array_cb)(void *cargo);
```

Called at `{`, `}`, `[`, and `]`. Containers may nest up to 1024 levels deep
by default; deeper nesting is the fatal error `jstrm_err_nest_too_deep`. See
[`jstrm_set_max_depth`](#jstrm_set_max_depth).

### Documents

```c
typedef bool (*jstrm_end_document_cb)(void *cargo, bool complete);
```

Called after each top-level value ends, with `complete = true`. A "document"
is one top-level value: an object, array, or scalar.

With `JSTRM_RECOVER_LINES` it is also called with `complete = false` when an
error abandons the document on the current line. Everything received since
the previous `end_document_cb` belongs to the abandoned document and should
be discarded. Each line with an error gets exactly one such call, even if the
error came before any value on the line (for example, a line holding just
`]`).

## Flags

Flags for `jstrm_init` select extensions to RFC 8259; `0` is strict. Input
that doesn't use an extension parses at the same speed with or without it.

| Flag | Value | Effect |
|---|---|---|
| `JSTRM_MULTI_VALUE` | `1 << 0` | Accept any number of top-level values: concatenated JSON or NDJSON. Values need whitespace between them only where they would otherwise run together (`1 2`, but `[1][2]` is fine). Empty input is valid (zero documents). |
| `JSTRM_JSONL` | `1 << 1` | [JSON Lines](https://jsonlines.org): one value per line. A value may not span lines, and two values may not share one. Blank lines are allowed. Implies `JSTRM_MULTI_VALUE`. |
| `JSTRM_RECOVER_LINES` | `1 << 2` | With JSON Lines, an error on a line is reported to `parse_error_cb` and counted as a warning. The document on that line is abandoned (`end_document_cb(false)`), the rest of the line is skipped, and parsing continues with the next line. Out of memory, cancellation, internal errors, and `jstrm_err_flags` are still fatal. Implies `JSTRM_JSONL`. |
| `JSTRM_ALLOW_COMMENTS` | `1 << 3` | `// line` and `/* block */` comments wherever whitespace is allowed. |
| `JSTRM_ALLOW_TRAILING_COMMAS` | `1 << 4` | A comma after the last element of an array or member of an object. |
| `JSTRM_ALLOW_NAN_INF` | `1 << 5` | `NaN`, `Infinity`, and `-Infinity` (as written by Python's `json` module), delivered through `number_double_cb` with precision 0. JSON5 also allows `+Infinity` and `+NaN` with `JSTRM_JSON5_SYNTAX`. |
| `JSTRM_JSON5_SYNTAX` | `1 << 6` | The rest of [JSON5](https://spec.json5.org): single-quoted strings; unquoted keys (ASCII letters, digits, `_`, `$`, and any non-ASCII character; `\u` escapes in unquoted keys aren't supported); hexadecimal integers; a leading `+`; numbers such as `.5` and `5.`; the escapes `\'`, `\v`, `\0`, `\xHH`, and line continuations; and more whitespace characters (such as U+00A0 and U+FEFF). |
| `JSTRM_STRICT_UNICODE` | `1 << 7` | Invalid UTF-8 and unpaired surrogate escapes are fatal errors instead of being replaced with U+FFFD. |

Presets:

| Preset | Flags |
|---|---|
| `JSTRM_JSONC` | `JSTRM_ALLOW_COMMENTS \| JSTRM_ALLOW_TRAILING_COMMAS` (JSON with comments, as used by VS Code and TypeScript configuration files) |
| `JSTRM_JSON5` | `JSTRM_JSONC \| JSTRM_ALLOW_NAN_INF \| JSTRM_JSON5_SYNTAX` (all of JSON5) |

`JSTRM_FLAGS_MASK` (`0xffff`) is the part of the flags word jstrm owns. Bits
16 and up are ignored by jstrm and are used by jdom for its own options.

Bits 8 to 15 are reserved for future jstrm flags. Setting one is the fatal
error `jstrm_err_flags`, reported to `parse_error_cb` by the first
`jstrm_update` or `jstrm_finish`, before any input is parsed;
`JSTRM_RECOVER_LINES` doesn't skip it. A program that uses a flag from a
newer version therefore fails cleanly with an older library, rather than
being parsed under different rules.

Example: a log of JSON Lines that may contain comments, skipping bad lines:

```c
jstrm_init(&p, &callbacks, ctx, JSTRM_RECOVER_LINES | JSTRM_ALLOW_COMMENTS);
```

## Errors

```c
typedef bool (*jstrm_parse_error_cb)(void *cargo, size_t ofs, size_t line, size_t col,
                                     const char *msg, int err);
```

Called for every error and warning.

| Parameter | Meaning |
|---|---|
| `ofs` | 0-based byte offset of the offending character in the whole input (across all `jstrm_update` calls) |
| `line` | 1-based line number |
| `col` | 1-based column, counted in code points |
| `msg` | a short description, such as `"expecting ] or ,"`. It is more specific than `jstrm_strerror(err)` |
| `err` | the error code, one of the values below |

For a recoverable error (a warning), returning `false` makes it fatal. For a
fatal error the return value is ignored. Without a `parse_error_cb`, warnings
are counted and parsing continues.

There is at most one fatal error per parse: parsing stops there.

### Error codes

| Code | Value | Meaning |
|---|---|---|
| `jstrm_err_ok` | 0 | no error |
| `jstrm_err_key_not_string` | 1 | an object key is not a string |
| `jstrm_err_utf8_decode` | 2 | invalid UTF-8 (a warning unless `JSTRM_STRICT_UNICODE`) |
| `jstrm_err_nomem` | 3 | memory allocation failed |
| `jstrm_err_utf16_decode` | 4 | an unpaired UTF-16 surrogate escape (a warning unless `JSTRM_STRICT_UNICODE`) |
| `jstrm_err_str_no_quot` | 5 | a string is missing a quotation mark |
| `jstrm_err_nest_too_deep` | 6 | nesting deeper than the `jstrm_set_max_depth` limit |
| `jstrm_err_syntax` | 7 | a syntax error, including unexpected end of input |
| `jstrm_err_num_insane` | 8 | a number more than 120 characters long |
| `jstrm_err_cancel` | 9 | a callback returned `false` |
| `jstrm_err_array_mismatch` | 10 | a `]` that doesn't match |
| `jstrm_err_object_mismatch` | 11 | a `}` that doesn't match |
| `jstrm_err_str_too_long` | 12 | a string or key longer than the `jstrm_set_max_string` limit |
| `jstrm_err_internal` | 13 | a bug in jstrm; please report it with the input |
| `jstrm_err_flags` | 14 | a reserved flag bit was given to `jstrm_init` (see [Flags](#flags)) |

The values are fixed: later versions may add codes, but never change these.

Only `jstrm_err_utf8_decode` and `jstrm_err_utf16_decode` are recoverable;
all others stop the parser, except that `JSTRM_RECOVER_LINES` turns most of
them into warnings (see [Flags](#flags)). Most malformed input is reported as
`jstrm_err_syntax`, with the details in `msg`; codes 1, 5, 10, and 11 are
rarely reported.

### jstrm_strerror

```c
const char *jstrm_strerror(int err);
```

A short, static description of an error code, such as `"syntax error"`.
Unknown codes give `"unknown error"`.

## Status and position

```c
int jstrm_errors(const struct jstrm *self);
size_t jstrm_warnings(const struct jstrm *self);
size_t jstrm_documents(const struct jstrm *self);
unsigned jstrm_flags(const struct jstrm *self);
```

- `jstrm_errors`: the number of fatal errors so far, 0 or 1.
- `jstrm_warnings`: the number of recoverable errors so far (replaced
  Unicode, and lines skipped by `JSTRM_RECOVER_LINES`).
- `jstrm_documents`: the number of complete top-level values so far,
  which is the number of `end_document_cb(true)` calls.
- `jstrm_flags`: the flags in effect. These are the `JSTRM_*` flags given
  to `jstrm_init`, without the bits above `JSTRM_FLAGS_MASK`, plus the ones
  they imply: `JSTRM_RECOVER_LINES` adds `JSTRM_JSONL`, which adds
  `JSTRM_MULTI_VALUE`.

```c
void jstrm_position(const struct jstrm *self, size_t *ofs, size_t *line, size_t *col);
```

The position of the character being processed: its 0-based byte offset in
the whole input, and its 1-based line and column. It is meant to be called
from inside a callback, for example to report an error that your code
detects in the data. During `key_cb` it is the position of the `:` after the
key, since that is what completes a key. Any of the output pointers may be
`NULL`.

```c
const char *jstrm_state_name(const struct jstrm *self);
```

The name of the parser's current state, such as `"after_key"`, for debugging.
The states are shown in [state.dot](../state.dot); `make dots` renders it as
an image (needs Graphviz).

## Utility

```c
char *jstrm_utf8_to_json_string(const char *input, size_t input_sz, size_t *output_sz);
```

Converts UTF-8 text into the body of a JSON string literal, without the
surrounding quotes. Quotation marks, backslashes, and control characters are
escaped, non-ASCII characters are written as `\uXXXX` escapes (with surrogate
pairs above U+FFFF), and invalid UTF-8 becomes `�`. The result is pure
ASCII.

Returns a NUL-terminated string, which the caller releases with
`jstrm_free`, and stores its length in `*output_sz` (`output_sz` may be
`NULL`). Returns `NULL`, with `*output_sz` set to 0, only if memory runs out.
`input` may be `NULL` when `input_sz` is 0.

```c
void jstrm_free(void *p);
```

Releases memory that jstrm returned to the caller. Use it instead of `free`:
it calls the allocator jstrm was built with (`JSTRM_FREE`, if you
[replaced the allocator](#memory)), and on Windows a DLL and the program
using it may each have their own C runtime, so memory allocated in one can't
be freed by the other. `p` may be `NULL`.

## Version

```c
#define JSTRM_VERSION_MAJOR 1
#define JSTRM_VERSION_MINOR 0
#define JSTRM_VERSION_PATCH 0
#define JSTRM_VERSION_STRING "1.0.0"
#define JSTRM_VERSION  /* MAJOR * 10000 + MINOR * 100 + PATCH */

const char *jstrm_version_string(void);
unsigned jstrm_version(void);
```

The macros give the version of the headers a program was compiled with, and
`JSTRM_VERSION` suits `#if` tests (`#if JSTRM_VERSION >= 10000`). The
functions give the version of the library actually linked, which can differ
with shared libraries. jstrm and jdom are released together and share this
version. [compatibility.md](compatibility.md) says what it promises, and
[CHANGELOG.md](../CHANGELOG.md) lists the changes in each release.

## Limits

| Limit | Value | Error |
|---|---|---|
| nesting depth | `JSTRM_DEFAULT_MAX_DEPTH` = 1024, adjustable | `jstrm_err_nest_too_deep` |
| string or key length | `JSTRM_DEFAULT_MAX_STRING` = 16 MiB, adjustable | `jstrm_err_str_too_long` |
| number length | 120 characters | `jstrm_err_num_insane` |
| integer range | `INT64_MIN` to `UINT64_MAX`; integers outside it become doubles | none |

## Numbers and locales

Integers are accumulated exactly in 64 bits; one too large for `uint64_t`
(or, if negative, for `int64_t`) is converted from its text as a double.
JSON5 hexadecimal integers over 64 bits are converted with correct rounding.

Other numbers are converted with `strtod` in the "C" locale, so the result
is correctly rounded (on C libraries whose `strtod` is) and doesn't depend
on the program's locale. Where the C library has `strtod_l` (glibc, macOS,
FreeBSD, NetBSD, DragonFly) or `_strtod_l` (MSVC), jstrm uses it with a
private "C" locale. Elsewhere it uses `strtod`, first writing the number with
the current locale's decimal point; that is correct as long as no other
thread changes the locale during a parse. Compile `jstrm.c` with
`-DJSTRM_USE_STRTOD_L=1` or `=0` to override the choice.

jstrm uses `ldexp` from the math library, so link with `-lm` where the C
library needs it.

## Memory

jstrm allocates only while parsing: an input buffer for the unconsumed
part of each piece, a buffer for the string being collected, and a C locale
object on the first double. `jstrm_finish` frees all of it.

The allocator can be replaced at compile time. Compile `jstrm.c` and
`jstrm_vectors.c` with

```
-DJSTRM_MALLOC=my_malloc -DJSTRM_REALLOC=my_realloc -DJSTRM_FREE=my_free
```

where the three functions have the signatures of `malloc`, `realloc`, and
`free`. The test suite uses this to fail each allocation in turn. If an
allocation fails, the parse stops with `jstrm_err_nomem`, and
`jstrm_finish` still frees everything.

## Thread safety

A parser may be used by one thread at a time. Separate parsers are
independent and may be used concurrently. jstrm has no global state.

## Example

This program counts the documents in a JSON Lines file, reporting and
skipping bad lines:

```c
#include <stdio.h>
#include "jstrm.h"

static bool on_error(void *cargo, size_t ofs, size_t line, size_t col, const char *msg, int err)
{
    (void)cargo, (void)ofs;
    fprintf(stderr, "line %zu, column %zu: %s (%s)\n", line, col, msg, jstrm_strerror(err));
    return true;
}

static const struct jstrm_sax callbacks = {.parse_error_cb = on_error};

int main(int argc, char *argv[])
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : stdin;
    if (f == NULL) return 2;
    struct jstrm p;
    jstrm_init(&p, &callbacks, NULL, JSTRM_RECOVER_LINES);
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (!jstrm_update(&p, buf, n)) break;
    }
    bool ok = jstrm_finish(&p);
    printf("%zu documents, %d lines skipped or repaired\n", jstrm_documents(&p),
           jstrm_warnings(&p));
    return ok ? 0 : 1;
}
```

`examples/saxout.c` shows a callback for every event; `test/jstrm_cli_minimal.c`
reconstructs the input from the callbacks.
