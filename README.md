# jstrm and jdom

Two small C11 libraries for JSON:

- **jstrm** is a streaming, SAX-style parser. You feed it input in pieces of
  any size and it calls your functions for each value, key, and container
  boundary. Its memory use doesn't depend on the size of the input.
- **jdom** builds a document tree (DOM) on top of jstrm. It hands you one
  complete tree per top-level value as the input streams in, and has
  accessors, JSON Pointer lookup, depth-limited cloning, in-place editing,
  and a writer with formatting options. The writer can also produce JSON
  from a sequence of calls, with no tree.

Both are strict RFC 8259 parsers by default. Flags turn on concatenated JSON,
JSON Lines (with per-line error recovery), comments, trailing commas,
NaN/Infinity, and the rest of JSON5.

| Document | Contents |
|---|---|
| [docs/jstrm.md](docs/jstrm.md) | jstrm API reference: every function, callback, flag, and error code |
| [docs/jdom.md](docs/jdom.md) | jdom API reference: parsing, accessors, cloning, the writer, options |
| [docs/jdom_dump.md](docs/jdom_dump.md) | the `jdom_dump` program: options, flags, output, and examples |
| [notes/dom-design.md](notes/dom-design.md) | jdom's design and the reasons behind it |
| [state.dot](state.dot) | jstrm's state machine; `make dots` renders it as `state.dot.png` and `state.dot.pdf` (needs Graphviz) |

## Features

- **Streaming input.** Input can be split anywhere, even inside a UTF-8
  character or an escape sequence, and the results are the same.
- **Exact numbers.** Integers arrive as `int64_t` or, above `INT64_MAX`, as
  `uint64_t`. Everything else arrives as a `double`, together with the number
  of significant digits the input used, so it can be written back out without
  inventing digits.
- **Locale independent.** Number parsing and jdom's writer behave the same in
  a locale whose decimal point is a comma.
- **Unicode.** Strings are delivered as UTF-8. Invalid UTF-8 and unpaired
  surrogate escapes become U+FFFD with a warning, or are errors with
  `JSTRM_STRICT_UNICODE`. A leading byte order mark is ignored.
- **Errors with positions.** Every error carries a byte offset, a line, and a
  column.
- **Bounded resources.** Nesting is limited to 1024 levels and strings to 16 MiB
  by default (adjustable). Out of memory is reported as an error, never a
  crash.
- **Tested.** Unit tests run under AddressSanitizer and UBSan, including a
  simulated failure at every allocation. Both libraries pass all of
  [JSONTestSuite](https://github.com/nst/JSONTestSuite), and both have
  libFuzzer harnesses.

## Building

Requirements: a C11 compiler (gcc or clang) and make or CMake 3.14+, on
Linux or another POSIX system. The libraries use only standard C11 and the C library; numbers
are converted with `strtod_l` where the C library has it (glibc, macOS, the
BSDs, and `_strtod_l` with MSVC), and otherwise with `strtod` (see
[Numbers and locales](docs/jstrm.md#numbers-and-locales)).

```sh
make                 # libjstrm.a, libjdom.a, and the demo programs (debug build)
make BUILD=release   # the same, with -O3 -DNDEBUG
make test            # unit tests for both libraries, with sanitizers
```

### CMake

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release   # add -DBUILD_SHARED_LIBS=ON for shared libraries
cmake --build build
ctest --test-dir build
cmake --install build --prefix /usr/local
```

| Option | Default | Effect |
|---|---|---|
| `BUILD_SHARED_LIBS` | `OFF` | shared libraries (`libjstrm.so.0.2`; the soname carries the minor version until 1.0) |
| `JSTRM_BUILD_TESTS` | `ON`* | the unit tests, for `ctest` |
| `JSTRM_BUILD_TOOLS` | `ON`* | `jdom_dump` and the demo programs (POSIX only) |
| `JSTRM_INSTALL` | `ON`* | install rules |
| `JSTRM_SANITIZE` | `OFF` | build the tests with AddressSanitizer and UBSan |
| `JSTRM_WERROR` | `OFF` | treat warnings as errors |

\* `OFF` when jstrm is included in another project with `add_subdirectory`
or `FetchContent`, so only the libraries are built.

The install puts the headers in `include/jstrm`, and installs CMake package
files and pkg-config files. In another CMake project:

```cmake
find_package(jstrm 0.2 REQUIRED)       # or add_subdirectory(path/to/jstrm)
target_link_libraries(myprog PRIVATE jstrm::jdom)   # or jstrm::jstrm for the parser alone
```

Before 1.0, `find_package` accepts only the same minor version (0.2.x).

### pkg-config

`make install` (the static libraries, headers, pkg-config files, and
`jdom_dump`; `PREFIX` defaults to `/usr/local`, and `DESTDIR` is supported)
and the CMake install both provide `jstrm.pc` and `jdom.pc`:

```sh
make BUILD=release && make install PREFIX=$HOME/.local
cc -std=c11 myprog.c $(pkg-config --static --cflags --libs jdom)   # static libraries
cc -std=c11 myprog.c $(pkg-config --cflags --libs jdom)            # shared (CMake install)
```

`--static` adds `-lm`, which static linking needs.

### Without installing

Compile with the headers in this directory and link the archives, jdom first
because it depends on jstrm:

```sh
cc -std=c11 -I path/to/jstrm myprog.c path/to/jstrm/libjdom.a path/to/jstrm/libjstrm.a -lm
```

A program that uses only jstrm needs only `libjstrm.a`.

## jstrm in brief

Fill in a table of callbacks (any of them may be `NULL`), then call
`jstrm_init`, call `jstrm_update` for each piece of input, and finish with
`jstrm_finish`. `jstrm_finish` must always be called, because it frees the
parser's memory.

```c
#include <stdio.h>
#include "jstrm.h"

static bool on_key(void *cargo, const char *key, size_t len)
{
    (void)cargo;
    printf("key %.*s\n", (int)len, key);
    return true; /* false would cancel the parse */
}

static bool on_int(void *cargo, int64_t v)
{
    (void)cargo;
    printf("int %lld\n", (long long)v);
    return true;
}

static const struct jstrm_sax callbacks = {
    .key_cb = on_key,
    .number_int_cb = on_int,
};

int main(void)
{
    struct jstrm p;
    jstrm_init(&p, &callbacks, NULL, 0); /* 0: strict RFC 8259 */
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0) {
        if (!jstrm_update(&p, buf, n)) break; /* a fatal error */
    }
    return jstrm_finish(&p) ? 0 : 1;
}
```

Strings passed to callbacks are borrowed: copy them if you need them after
the callback returns. Add a `parse_error_cb` to learn what went wrong and
where. See [docs/jstrm.md](docs/jstrm.md).

## jdom in brief

The simplest call parses a buffer holding one document:

```c
#include <stdio.h>
#include <string.h>
#include "jdom.h"

int main(void)
{
    const char *json = "{\"items\":[{\"name\":\"pen\",\"price\":1.25}]}";
    struct jdom_error err;
    struct jdom_doc *doc = jdom_parse(json, strlen(json), 0, &err);
    if (doc == NULL) {
        fprintf(stderr, "line %zu, column %zu: %s\n", err.line, err.col, err.message);
        return 1;
    }
    double price;
    if (jdom_get_double(jdom_pointer(jdom_root(doc), "/items/0/price"), &price)) {
        printf("price %g\n", price);
    }
    jdom_doc_free(doc);
    return 0;
}
```

Every accessor accepts `NULL` and returns a "not found" result for it, so a
chain of lookups needs only one check at the end.

For streams, `jdom_parser_init`, `jdom_parser_update`, and
`jdom_parser_finish` work like jstrm's functions, and your callback gets each
top-level document as soon as it is complete. That document is borrowed and
is reused for the next one, so it stays small even for an endless stream of
JSON Lines. `jdom_clone` copies a tree (or part of one) that you want to
keep.

Owned documents can be edited, and new ones built from scratch:

```c
struct jdom_doc *doc = jdom_doc_new(0);
struct jdom_value *root = jdom_mut(doc, jdom_root(doc));
bool ok = jdom_set_object(doc, root)
       && jdom_set_string(doc, jdom_object_put(doc, root, "name"), "pen", 3)
       && jdom_set_double(doc, jdom_object_put(doc, root, "price"), 1.25);
char *s = ok ? jdom_write_string(root, JDOM_WRITE_PRETTY | JDOM_WRITE_SORT_KEYS, NULL) : NULL;
```

See [docs/jdom.md](docs/jdom.md).

## Flags

One `unsigned` configures both libraries. jstrm uses the low 16 bits and jdom
the high 16, so a jdom flags word can include jstrm flags:

| Flag | Effect |
|---|---|
| `JSTRM_MULTI_VALUE` | any number of top-level values (concatenated JSON) |
| `JSTRM_JSONL` | JSON Lines: one value per line |
| `JSTRM_RECOVER_LINES` | JSON Lines, skipping lines that have errors |
| `JSTRM_ALLOW_COMMENTS` | `//` and `/* */` comments |
| `JSTRM_ALLOW_TRAILING_COMMAS` | `[1,2,]` and `{"a":1,}` |
| `JSTRM_ALLOW_NAN_INF` | `NaN`, `Infinity`, `-Infinity` |
| `JSTRM_JSON5_SYNTAX` | the rest of JSON5: single quotes, unquoted keys, hex, ... |
| `JSTRM_STRICT_UNICODE` | invalid UTF-8 or surrogates are errors, not warnings |
| `JSTRM_JSONC` | comments and trailing commas (VS Code style) |
| `JSTRM_JSON5` | all of JSON5 |
| `JDOM_DUP_*` | jdom only: what to do with duplicate object keys |

The full descriptions are in [docs/jstrm.md](docs/jstrm.md#flags) and
[docs/jdom.md](docs/jdom.md#duplicate-keys).

## Programs

| Program | Purpose |
|---|---|
| `jdom_dump` | parse with jdom and write each document back out, compact or pretty |
| `main` | parse with jstrm and echo the input (`-s minimal`), or run the `flatten` demo |
| `example` | print every jstrm callback as it happens |

```
jdom_dump [-p] [-i indent] [-a] [-w option,...] [-q] [-b bufsize] [-x flag,...]
          [-c depth] [FILE|-]
    -p  pretty-print            -a  escape non-ASCII as \uXXXX
    -i  indent: 0-8 spaces, or t for tabs
    -w  comma-separated writer options: sort-keys, shortest, nonfinite-error,
        nonfinite-json5, escape-slash, escape-html, escape-js, crlf
    -q  parse only, no output   -b  read size in bytes (default 4096)
    -c  write a clone of each document limited to depth container levels
    -x  comma-separated flags: multi, jsonl, recover, comments, trailing-commas,
        nan-inf, json5-syntax, strict-unicode, jsonc, json5, dup-keep-last,
        dup-keep-first, dup-last-wins, dup-first-wins, dup-error

main [-s minimal|flatten] [-b bufsize] [-x flag,...] [-p] [-v] [-P] FILE...|-
    -p  pretty-print            -v  print callback counts
    -P  show progress           -x  the jstrm flags above
```

See [docs/jdom_dump.md](docs/jdom_dump.md) for more about `jdom_dump`. Both exit
with 0 if the input parsed and 1 if it didn't. `jdom_dump` exits
with 2 for a usage error.

```sh
$ echo '{"a":[1,2.50,"x"]}' | ./jdom_dump -p
{
  "a": [
    1,
    2.5,
    "x"
  ]
}
$ printf '{"ok":1}\n{"bad":}\n[2]\n' | ./jdom_dump -x recover
{"ok":1}
[2]
1 lines skipped
```

## Testing

| Command | What it runs |
|---|---|
| `make test` | `jstrm_test` and `jdom_test`, with ASan and UBSan; both also accept JSON files to check (`y_*` must parse, `n_*` must fail) |
| `make test-locale` | the same in a decimal-comma locale (de_DE, compiled locally; no root needed) |
| `make jsonts JSONTS=dir` | [JSONTestSuite](https://github.com/nst/JSONTestSuite) through jstrm and jdom, at two read sizes |
| `make fuzz` / `make fuzz-jdom` | libFuzzer (needs clang); `FUZZ_TIME`, `FUZZ_JOBS`, `FUZZ_SEEDS` |
| `make fuzz-replay` / `make fuzz-jdom-replay` | rerun the saved corpus and regression inputs with any compiler |
| `make int_vector_test` | the vector container tests |

The expected JSONTestSuite results are in
[notes/JSONTestSuite.results.txt](notes/JSONTestSuite.results.txt). The
`i_` (implementation-defined) cases jstrm rejects are deliberate: a number too
large for a double (`i_number_huge_exp.json`) and UTF-16 input, which RFC 8259
doesn't allow.

## Source layout

| Files | Contents |
|---|---|
| `jstrm.h`, `jstrm.c` | the streaming parser |
| `jdom.h`, `jdom.c` | the DOM |
| `jstrm_alloc.h`, `jdom_alloc.h` | allocation hooks (see [Memory](docs/jstrm.md#memory)) |
| `vector.h`, `*_vectors.[ch]` | type-safe growable arrays generated by macros |
| `jdom_dump.c`, `main.c`, `minimal.c`, `flatten.c`, `example.c` | programs |
| `Makefile`, `CMakeLists.txt`, `cmake/`, `*.pc.in` | the builds, CMake package and pkg-config templates |
| `test/` | unit tests, JSONTestSuite runner, fuzz harnesses |
| `notes/` | design notes, test results, reference material |
| `state.dot` | the state machine diagram (`make dots` renders it with Graphviz) |

## License

MIT; see [LICENSE](LICENSE).
