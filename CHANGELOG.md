# Changelog

All notable changes to jstrm and jdom. They share one version number;
[docs/compatibility.md](docs/compatibility.md) says what it promises.
Before 1.0, any release could break the API or the ABI; from 1.0.0 on,
only a new major version may, and each breaking change is listed here.

## 1.0.0 - 2026-12-06

The first stable release: from here on, the API and ABI follow
[docs/compatibility.md](docs/compatibility.md). The shared libraries' soname
is now `libjstrm.so.1` and `libjdom.so.1` (it was `.so.0.3`), and CMake's
`find_package(jstrm 1.0)` accepts any later 1.x. The breaking changes below
are relative to 0.3.0.

### Breaking changes

- **The jdom parser calls back through matches.** `jdom_parser_init(p, flags)`
  no longer takes a callback, and `jdom_document_cb` is gone. Add patterns
  with `jdom_parser_match` instead; the old per-document callback is the
  pattern `.`:
  `jdom_parser_init(&p, flags); jdom_parser_match(&p, ".", 0, on_doc, ctx, NULL);`.
  The callback receives a `const struct jdom_match *`: the document is
  `m->doc`, its root `m->value`. See "Added" below.
- **`jdom_parse_all` returns a plain array:**
  `bool jdom_parse_all(const char *json, size_t sz, unsigned flags, struct jdom_doc ***docs, size_t *count, struct jdom_error *err)`.
  `*docs` is set to a new array of `*count` owned documents (`NULL` when
  there are none), including on failure, when it holds the documents
  completed before the error. Free each document with `jdom_doc_free`, then
  the array with `jdom_free`. It used to append to a `jdom_doc_ptr_vector`.
- **Headers.** `vector.h`, `compatibility.h` and `jdom_vectors.h` are no
  longer installed; the installed headers are `jstrm.h`, `jstrm_export.h`
  and `jdom.h`. `jdom_doc_ptr_vector` and `JSTRM_UNUSED` are gone from the
  public API.
- **Exported symbols.** The `jdom_doc_ptr_vector_*` functions are no longer
  exported; the shared libraries export only the documented API.

### Changed

- **Programs renamed:** `main` is now `jstrm_cli`, a test tool built from
  `test/` (JSONTestSuite runs it), and `example` is now `examples/saxout`.
- `examples/saxout.c` no longer uses `JSTRM_UNUSED`, so it builds with only
  the installed headers.

### Added

- **Matches** (`jdom_parser_match`): name values with a jq path (`.data[]`,
  `.["a b"][0]`, `.choices[].delta.content`; `.` for each document) and get
  each one as soon as it is complete, without waiting for the rest of the
  document. With `JDOM_MATCH_DETACH` the values are dropped from the document
  after the callback, so a huge or slowly streamed array is processed in the
  memory of one element. Up to 64 patterns per parser. New error code
  `jdom_err_pattern` (103).
- **Examples:** `examples/ghruns_jstrm.c` and `examples/ghruns_jdom.c`
  filter the output of `gh run list --json ...`; `examples/echo_jstrm.c`
  and `examples/echo_jdom.c` read JSON and write it back out compactly.
  Each pair does the same job, once with jstrm and once with jdom;
  `ghruns_jdom` streams with the match `.[]`, in the memory of one run.
  `examples/sse_jdom.c` prints a chat API's streamed answer as it arrives
  (Server-Sent Events, as OpenAI's Chat Completions and Responses APIs send).

### Fixed

- **The public headers compile cleanly with strict warnings.** Including
  `jdom.h` failed with `-Wconversion -Werror` (gcc and clang), from a
  `ptrdiff_t` to `size_t` conversion in an inline function of `vector.h`, and
  C++ with `-Wold-style-cast` warned about a cast there. `vector.h` is no
  longer public (see above). `api_test` and `cxx_test` now build with `-Wconversion`, `-Wsign-conversion`,
  `-Wshadow`, `-Wcast-qual` and `-Wpedantic` (C++ also `-Wold-style-cast`
  and `-Wzero-as-null-pointer-constant`), so CI catches a regression.

## 0.3.0 - 2026-12-06

Toward 1.0.0: Windows support, the groundwork for a stable ABI, and an API
review. More breaking changes may come before 1.0.0.

### Breaking changes

- **Opaque structs.** `struct jstrm`, `struct jdom_parser` and
  `struct jdom_writer` are now storage of a fixed size (`JSTRM_STORAGE_SIZE`
  = 512, `JDOM_PARSER_STORAGE_SIZE` = 1024, `JDOM_WRITER_STORAGE_SIZE` = 4608
  bytes) with private contents; they can still go on the stack.
  `struct jdom_doc` is fully opaque. Code that read their members must use
  the functions (see `jstrm_flags`, below).
- **Headers.** `jstrm_vectors.h` is no longer installed, `jdom_vectors.h`
  declares only `jdom_doc_ptr_vector`, and `jstrm.h` no longer includes
  `vector.h`. `JSTRM_INLINE_STACK`, `JDOM_WRITER_INLINE_STACK`,
  `JDOM_WRITER_BUFFER` and `struct jstrm_scalar` are gone from the public
  headers.
- **`UNUSED` is renamed `JSTRM_UNUSED`** (`compatibility.h`), so it can't
  clash with a program's own macro.
- **`jstrm_utf8_to_json_string`** is now
  `char *jstrm_utf8_to_json_string(const char *input, size_t input_sz, size_t *output_sz)`.
  It returns the string, or `NULL` when out of memory, instead of
  `bool (char **output, size_t *output_sz, input, input_sz)`. Release the
  result with the new `jstrm_free`, not `free()`.
- **`jstrm_warnings` and `jdom_doc_warnings` return `size_t`,** not `int`,
  which could overflow on huge JSON Lines input.
- **Reserved flag bits are errors,** where they used to be ignored:
  - jstrm bits 8-15: the new fatal error `jstrm_err_flags` (14), at the first
    `jstrm_update` or `jstrm_finish`, even with `JSTRM_RECOVER_LINES`
  - jdom bits 19-31: `jdom_err_flags`
  - writer bits 14-31, and the unused NONFINITE value `3u << 7`: the writer
    fails
- **Exported symbols.** The shared libraries (Linux `.so` and Windows DLLs)
  export only the documented API and `jdom_doc_ptr_vector_*`. The internal
  vector functions (`char_vector_*`, `int_vector_*`, `jdom_member_vector_*`
  and so on) are no longer exported.
- **Programs.** `jdom_dump`, `main` and `example` take options only before
  file names, on every platform (glibc's `getopt` used to reorder them).

### Added

- **Windows:** builds and tests with Visual Studio 2026 (MSVC and clang-cl,
  x64), as static libraries and DLLs. `JSTRM_API`/`JDOM_API`
  (`jstrm_export.h`) mark the exported functions; static builds define
  `JSTRM_STATIC`, which CMake and the static pkg-config files pass on.
  `CMakePresets.json` names the Windows and Linux configurations.
- **C++:** the headers declare everything `extern "C"`, so C++ programs can
  link against the libraries (before, they couldn't).
- `jstrm_free`, for memory that jstrm returns: on Windows a DLL and a
  program may have different C runtimes.
- `jstrm_flags`: the flags in effect, including implied ones.
- `jstrm_err_flags` (14), and `jdom_err_flags` for reserved jdom bits.
- The `jstrm_err_*` codes and `enum jdom_type` have explicit values, which
  never change.

### Fixed

- The pkg-config files from the CMake install are relocatable: they find
  the prefix from their own location, so `cmake --install --prefix X` and
  moving the installed tree both work. (An absolute `CMAKE_INSTALL_LIBDIR`
  keeps the configured prefix.)

### Development

- CI on GitHub's hosted runners: every Windows and Linux preset, the unit
  tests (also in a decimal-comma locale), the fuzz regression inputs,
  JSONTestSuite, and an ABI check.
- ABI check: `make abi-check` compares the shared libraries with the ABI
  recorded in `abi/` (libabigail). `api_test` pins the error codes, flag
  bits and struct sizes, and an `exports` test checks the exported symbols.

## 0.2.0 - 2026-12-05

First tagged release: the jstrm streaming parser and the jdom DOM (parser,
editing, writer and streaming writer), with CMake and pkg-config support.
