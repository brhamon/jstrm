# jstrm and jdom

[![CI](https://github.com/brhamon/jstrm/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/brhamon/jstrm/actions/workflows/ci.yml)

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
| [docs/compatibility.md](docs/compatibility.md) | what the version number promises: API and ABI stability from 1.0 |
| [CHANGELOG.md](CHANGELOG.md) | changes in each release, including every breaking change |
| [notes/dom-design.md](notes/dom-design.md) | jdom's design and the reasons behind it |
| [state.dot](state.dot) | jstrm's state machine; `make dots` renders it as `out/state.dot.png` and `out/state.dot.pdf` (needs Graphviz) |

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

Requirements: a C11 compiler and make or CMake 3.14+. On Linux and other
POSIX systems, use gcc or clang with either build. On Windows, use MSVC or
clang-cl with CMake (see [Windows](#windows)). The libraries use only
standard C11 and the C library; numbers are converted with `strtod_l` where
the C library has it (glibc, macOS, the BSDs, and `_strtod_l` with MSVC), and
otherwise with `strtod` (see
[Numbers and locales](docs/jstrm.md#numbers-and-locales)).

```sh
make                 # libjstrm.a, libjdom.a, and the programs (debug build)
make BUILD=release   # the same, with -O3 -DNDEBUG
make test            # unit tests for both libraries, with sanitizers
```

Everything built goes under `out/`: the Makefile's builds in `out/make/debug`
and `out/make/release` (so `out/make/debug/jdom_dump`), CMake's in
`out/build`. `make clean` removes `out/make`.

### CMake

```sh
cmake -S . -B out/build/default -DCMAKE_BUILD_TYPE=Release   # add -DBUILD_SHARED_LIBS=ON for shared libraries
cmake --build out/build/default
ctest --test-dir out/build/default
cmake --install out/build/default --prefix /usr/local
```

| Option | Default | Effect |
|---|---|---|
| `BUILD_SHARED_LIBS` | `OFF` | shared libraries (`libjstrm.so.0.3`; the soname carries the minor version until 1.0) |
| `JSTRM_BUILD_TESTS` | `ON`* | the unit tests, for `ctest` |
| `JSTRM_BUILD_TOOLS` | `ON`* | `jdom_dump` and the demo programs |
| `JSTRM_INSTALL` | `ON`* | install rules |
| `JSTRM_SANITIZE` | `OFF` | build the unit tests with AddressSanitizer and UBSan (MSVC: AddressSanitizer only; clang-cl: not supported) |
| `JSTRM_WERROR` | `OFF` | treat warnings as errors |

\* `OFF` when jstrm is included in another project with `add_subdirectory`
or `FetchContent`, so only the libraries are built.

`CMakePresets.json` (CMake 3.25+) names the usual configurations. Each one
builds in `out/build/<preset>` with warnings as errors:

```sh
cmake --preset linux-debug           # also linux-release, linux-release-shared
cmake --build --preset linux-debug
ctest --preset linux-debug
```

`cmake --list-presets` shows the presets for your platform.

The install puts the headers in `include/jstrm`, and installs CMake package
files and pkg-config files. In another CMake project:

```cmake
find_package(jstrm 0.3 REQUIRED)       # or add_subdirectory(path/to/jstrm)
target_link_libraries(myprog PRIVATE jstrm::jdom)   # or jstrm::jstrm for the parser alone
```

Before 1.0, `find_package` accepts only the same minor version (0.3.x); see
[docs/compatibility.md](docs/compatibility.md).

### pkg-config

`make install` (the static libraries, headers, pkg-config files, and
`jdom_dump`; `PREFIX` defaults to `/usr/local`, and `DESTDIR` is supported)
and the CMake install both provide `jstrm.pc` and `jdom.pc`:

```sh
make BUILD=release && make install PREFIX=$HOME/.local
cc -std=c11 myprog.c $(pkg-config --static --cflags --libs jdom)   # static libraries
cc -std=c11 myprog.c $(pkg-config --cflags --libs jdom)            # shared (CMake install)
```

`--static` adds `-lm`, which static linking needs. The pkg-config files of a
static CMake build also add `-DJSTRM_STATIC` (see [Windows](#windows)).

### Without installing

Compile with the headers in this directory and link the archives, jdom first
because it depends on jstrm:

```sh
cc -std=c11 -I path/to/jstrm myprog.c path/to/jstrm/libjdom.a path/to/jstrm/libjstrm.a -lm
```

A program that uses only jstrm needs only `libjstrm.a`.

### Windows

Windows builds use CMake with MSVC or clang-cl. They are tested on x64 with
Visual Studio 2026 (MSVC 14.52 and its clang-cl), for static libraries and
DLLs, in Debug and Release. The libraries, the tests, and the programs all
build and pass there, with no warnings at `/W4`. mingw-w64 and other
architectures are not tested.

**In Visual Studio**, open the folder (File > Open > Folder). Visual Studio
reads `CMakePresets.json`; choose a configuration from the toolbar, build with
Build > Build All, and run the tests from Test Explorer.

| Preset | Builds |
|---|---|
| `x64-debug`, `x64-release` | MSVC, static libraries |
| `x64-debug-dll`, `x64-release-dll` | MSVC, DLLs |
| `x64-asan` | MSVC Debug, unit tests with AddressSanitizer |
| `x64-clang-debug`, `x64-clang-release` | clang-cl, static libraries |

**From the command line**, use a Developer PowerShell (or Developer Command
Prompt) for Visual Studio, so the compiler is on the path:

```powershell
cmake --preset x64-release
cmake --build --preset x64-release
ctest --preset x64-release
cmake --install out/build/x64-release --prefix C:/libs/jstrm
```

Without presets, `cmake -S . -B out/build/default -G Ninja` and the commands in
[CMake](#cmake) work too. So does the Visual Studio generator, with a CMake
new enough to know Visual Studio 2026 (the copy that comes with Visual
Studio is): `cmake -S . -B out/build/default -G "Visual Studio 18 2026"`, then
`cmake --build out/build/default --config Release` and
`ctest --test-dir out/build/default -C Release`. If a separately installed CMake comes
first on your `PATH`, the developer shell runs that one instead.

**Static libraries or DLLs.** The libraries are static unless
`BUILD_SHARED_LIBS` is `ON`. The DLLs, `jstrm.dll` and `jdom.dll`, export
only the documented API; link their import libraries, `jstrm.lib` and
`jdom.lib`. A program that links the *static* libraries must define
`JSTRM_STATIC` before including the headers; otherwise the headers declare
the functions as DLL imports. CMake's `jstrm::jstrm` and `jstrm::jdom`
targets, and the pkg-config files of a static build, define it for you. In a
Visual Studio project that you set up by hand, add `JSTRM_STATIC` under
C/C++ > Preprocessor > Preprocessor Definitions. A program that uses the
DLLs needs them at run time, in its own directory or on `PATH`.

**C++.** The headers can be included from C++: they declare everything
`extern "C"`, so a C++ program links against the C libraries (the
`cxx_test` ctest checks this when a C++ compiler is available).

**Freeing memory.** Release what the libraries return with their functions:
`jdom_free` for `jdom_write_string` and the array from `jdom_parse_all`, `jstrm_free` for
`jstrm_utf8_to_json_string`, and `jdom_doc_free` for documents. Don't use
`free`: a DLL and the program using it can each have their own C runtime (a
Debug program with a Release DLL, for example), and memory allocated by one
can't be freed by the other.

**Line endings.** Input with Windows (CRLF) line endings parses the same as
LF input, including JSON Lines and error positions: only LF ends a line,
and CR is whitespace. The writer writes LF unless you ask for CRLF
(`JDOM_WRITE_CRLF`, or `jdom_dump -w crlf`). The programs read and write
bytes unchanged, so their output is the same as on Linux.

**Shells.** The examples in this README and in
[docs/jdom_dump.md](docs/jdom_dump.md) use a POSIX shell. In Command Prompt,
single quotes are passed to the program as part of the text, so put the
JSON in a file and pass its name, or redirect it with `<`. Windows PowerShell
5.1 re-encodes text it pipes into a program, which damages non-ASCII
characters, so pass a file name there too.

```bat
jdom_dump -p config.json
jdom_dump -x jsonl < records.jsonl
```

**Linux only.** UBSan, fuzzing, `make test-locale`, and the JSONTestSuite
runner need the Makefile and a POSIX shell. The decimal-comma locale tests do
run on Windows, as part of the unit tests.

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
`jdom_parser_finish` work like jstrm's functions. With `jdom_parser_match`
you name what you want with a jq path: `.` for each top-level document, or
something like `.data[]` for each element of an array inside one, delivered
as soon as it is complete. What you get is borrowed and its memory reused,
so it stays small even for an endless stream of JSON Lines, and with
`JDOM_MATCH_DETACH` even for one huge array. `jdom_clone` copies a tree (or
part of one) that you want to keep.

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
| `jstrm_cli` | test tool: parse with jstrm and echo the input (`-s minimal`), or run the `flatten` demo; JSONTestSuite runs it |
| `saxout` | example: print every jstrm callback as it happens |
| `echo_jstrm` | example: read any number of JSON values with jstrm and write each back out compactly, one per line (`-d DEPTH` raises the nesting limit) |
| `echo_jdom` | example: the same with jdom: the streaming parser hands each document to a callback, which writes it with `jdom_write` |
| `ghruns_jstrm` | example: collect each object of `gh run list --json ...` output into a struct, tracking nesting in the parser's context, and print the runs that match `FIELD=VALUE` filters |
| `ghruns_jdom` | example: the same with jdom: the match `.[]` (detached) hands over each run as a finished object as soon as it arrives, so memory stays at one run |
| `sse_jdom` | example: print a chat API's streamed answer as it arrives: strips Server-Sent Events framing and prints the strings at a jq path (`-p`, default `.choices[].delta.content` for OpenAI Chat Completions; `-e response.output_text.delta -p .delta` for the Responses API) |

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

jstrm_cli [-s minimal|flatten] [-b bufsize] [-x flag,...] [-p] [-v] [-P] FILE...|-
    -p  pretty-print            -v  print callback counts
    -P  show progress           -x  the jstrm flags above
```

See [docs/jdom_dump.md](docs/jdom_dump.md) for more about `jdom_dump`. Both exit
with 0 if the input parsed and 1 if it didn't. `jdom_dump` exits
with 2 for a usage error. Options come before file names. The examples use a
POSIX shell, with `jdom_dump` on the `PATH` (installed, or run it from
`out/make/debug/`); on Windows, see [Shells](#windows).

```sh
$ echo '{"a":[1,2.50,"x"]}' | jdom_dump -p
{
  "a": [
    1,
    2.5,
    "x"
  ]
}
$ printf '{"ok":1}\n{"bad":}\n[2]\n' | jdom_dump -x recover
{"ok":1}
[2]
1 lines skipped
```

## Testing

| Command | What it runs |
|---|---|
| `make test` | `int_vector_test` (the `vector.h` containers), `jstrm_test` and `jdom_test`, with ASan and UBSan, and runs of the examples; both also accept JSON files to check (`y_*` must parse, `n_*` must fail) |
| `make test-locale` | the same in a decimal-comma locale (de_DE, compiled locally; no root needed) |
| `make jsonts JSONTS=dir` | [JSONTestSuite](https://github.com/nst/JSONTestSuite) through jstrm and jdom, at two read sizes |
| `make fuzz` / `make fuzz-jdom` | libFuzzer (needs clang); `FUZZ_TIME`, `FUZZ_JOBS`, `FUZZ_SEEDS` |
| `make fuzz-replay` / `make fuzz-jdom-replay` | rerun the saved corpus and regression inputs with any compiler |
| `ctest --test-dir out/build/default` or `ctest --preset P` | with CMake, on any platform: `int_vector_test`, `jstrm_test`, `jdom_test`, `api_test` (the public API through the built libraries, static or shared), a `jdom_dump` check, and the examples |

GitHub Actions ([.github/workflows/ci.yml](.github/workflows/ci.yml)) runs
these on every push to `main` and every pull request:

- **Windows:** every Windows preset (MSVC and clang-cl, static and DLL,
  AddressSanitizer).
- **Linux, CMake:** gcc and clang with ASan and UBSan, and a shared-library
  build.
- **Linux, Makefile:** with gcc and clang, `make test`, `make test-locale`,
  the fuzz replays, and `make jsonts`, with the `i_` results compared against
  the expected results file.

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
| `jstrm_impl.h`, `jdom_impl.h` | the private contents of the fixed-size public structs, and `struct jdom_doc`; not installed |
| `jstrm_alloc.h`, `jdom_alloc.h` | allocation hooks (see [Memory](docs/jstrm.md#memory)) |
| `vector.h`, `*_vectors.[ch]` | type-safe growable arrays generated by macros (private, not installed) |
| `compatibility.h` | compiler portability macros (`JSTRM_UNUSED`; private, not installed) |
| `jstrm_export.h` | `JSTRM_API`/`JDOM_API`: DLL export/import and symbol visibility |
| `tools/` | the `jdom_dump` program, and `prog_util.h`: the programs' portability helpers (options, binary I/O); not installed |
| `examples/` | example programs (`saxout.c`; `echo_jstrm.c` and `echo_jdom.c`, with their sample input `echo.json` and its expected output `echo.expected`; `ghruns_jstrm.c` and `ghruns_jdom.c`, with their sample input `ghruns.json`; `sse_jdom.c`, with the sample streams `sse_chat.txt` and `sse_responses.txt` and their expected output), using only the public headers |
| `Makefile`, `CMakeLists.txt`, `cmake/`, `*.pc.in` | the builds, CMake package and pkg-config templates |
| `test/` | unit tests, the `jstrm_cli` test tool, JSONTestSuite runner, fuzz harnesses, ABI check |
| `abi/` | the recorded ABI of the shared libraries (libabigail), for `make abi-check` |
| `notes/` | design notes, test results, reference material |
| `state.dot` | the state machine diagram (`make dots` renders it with Graphviz) |

## License

MIT; see [LICENSE](LICENSE).
