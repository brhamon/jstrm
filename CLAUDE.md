# CLAUDE.md

Guidance for Claude Code in this repository.

## Project

- **jstrm:** a streaming (SAX-style) JSON parser in portable C11.
- **jdom:** a DOM built on jstrm, with editing, a writer, and a streaming writer.
- **License:** MIT, "Copyright (c) 2026 Brian Hamon". Every `.c` and `.h` file starts with an SPDX header.
- **Version:** 1.0.0. The only place it is defined is the `JSTRM_VERSION_*` macros in `jstrm.h`; CMake and pkg-config read it from there.

Key documents:

- `README.md`: overview, building, CMake/pkg-config use.
- `docs/jstrm.md`, `docs/jdom.md`, `docs/jdom_dump.md`: API and tool reference.
- `notes/dom-design.md`: jdom's design and the reasons behind it.
- `notes/v1.0-plan.md`: how 1.0.0 was reached, and the optional items deferred past it (section 3).
- `notes/JSONTestSuite.results.txt`: expected conformance results.

## Working rules

- **Commits:** commit only when the user asks, and never push or merge unless asked.
- **Commit messages:** end each one with this trailer:
  `Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>`
- **Private details:** keep the user's email address out of anything sent to outside services.
- **JSONTestSuite is input data only.** Never run its scripts (`run_tests.py` and so on). Run it with this project's runner: `make jsonts JSONTS=/path/to/JSONTestSuite` (`test/jsonts.sh`).
- **Containers:** the user prefers the `vector.h` macro containers (`DECLARE_VECTOR` and so on) for growable arrays. Don't propose changes to vector.h itself unless asked.
- **Compatibility:** from 1.0.0 on, semantic versioning as set out in `docs/compatibility.md`: patch releases fix bugs, minor releases only add (keeping source and binary compatibility), and a breaking change needs a new major version. List any breaking change in the commit message, `CHANGELOG.md` and the next tag's message.

## Decisions already made (don't reopen them)

- **1.0 struct ABI:** opaque fixed storage. `struct jstrm`, `struct jdom_parser`, and `struct jdom_writer` become fixed-size, aligned blobs that callers can still put on the stack; `struct jdom_doc` becomes fully opaque.
- **Nesting limit:** a runtime limit set with `jstrm_set_max_depth`, default 1024 (`JSTRM_DEFAULT_MAX_DEPTH`). Measured to have no speed cost.
- **Build:** CMake for releases and Windows; the Makefile stays for Linux development (sanitizers, fuzzing, JSONTestSuite). Everything built goes under `out/`: the Makefile's builds in `out/make/<BUILD>`, CMake's in `out/build/`.
- **Flags:** one `unsigned` for both libraries. jstrm owns bits 0-15 (`JSTRM_FLAGS_MASK`); jdom options start at bit 16. jdom writer options are their own word, in bits 0-13.
- **jdom revision 5,** recorded under "Decisions (rev 5)" in `notes/dom-design.md`:
  - The streaming writer is part of 1.0.
  - `jdom_mut` checks that the value belongs to the document.
  - Strings and keys must be valid UTF-8.
  - Shortest doubles try 15, 16, then 17 digits.
  - Object lookup stays linear (no index yet).
- **jdom revision 6,** recorded under "Decisions (rev 6)" in `notes/dom-design.md`:
  - Callbacks at paths ("matches", `jdom_parser_match`) replace the per-document callback, which becomes the pattern `.`.
  - Patterns are jq's path subset; `[]` matches object members too; quoted keys are `.["..."]` (or `."..."`).
  - At most 64 patterns per parser; a match reports only the innermost key and index.

## Code conventions

- **No recursion** in parsing, cloning, copying, or writing. Trees can be arbitrarily deep, so tree walks use an explicit stack (`struct walk` in jdom.c).
- **Allocation hooks:** allocations go through `JSTRM_MALLOC`/`JSTRM_REALLOC`/`JSTRM_FREE` (`jstrm_alloc.h`) and `JDOM_*` (`jdom_alloc.h`). Running out of memory must be reported cleanly, never crash, and leave nothing leaked. The tests inject a failure at every allocation.
- **Public headers compile cleanly** under strict warnings in C and C++ (`-Wconversion`, `-Wsign-conversion`, `-Wshadow`, `-Wcast-qual`, `-Wpedantic`; C++ also `-Wold-style-cast`, `-Wzero-as-null-pointer-constant`). `api_test` and `cxx_test`, which include only the public headers, build with these flags, so CI catches a regression. The installed headers are only `jstrm.h`, `jstrm_export.h` and `jdom.h`; `vector.h`, `compatibility.h` and the `*_vectors.h` headers are private, so no vector appears in the public API.
- **Pointer arithmetic on empty buffers:** never compute `NULL + 0` or pass a NULL pointer with length 0 to `memcpy`/`qsort`. An empty vector's data may be NULL, so guard the zero-length case. clang's UBSan catches this and gcc's doesn't; it has caused three bugs so far.
- **Locale independence:** number parsing and writing must give the same results in any `LC_NUMERIC` locale. jstrm uses `strtod_l` (or `_strtod_l` on MSVC) where available. The writer looks up the decimal point once per write.
- **Double formatting:** a verified fast path (`fast_g` in jdom.c) handles precisions up to 15 digits; anything else falls back to `snprintf`. Any change here must keep the differential test (`double_format_tests`) passing.

## Verifying changes

Run all of these before proposing a commit:

1. **Unit tests.**
   - Linux: `make test`, then `make test-locale` (decimal-comma locale).
   - Anywhere: `cmake -S . -B out/build/default -DJSTRM_SANITIZE=ON -DJSTRM_WERROR=ON && cmake --build out/build/default && ctest --test-dir out/build/default`.
   - With presets (`CMakePresets.json`, which turn on `JSTRM_WERROR`): `cmake --preset P && cmake --build --preset P && ctest --preset P`. On Windows, run these from a VS 2026 developer shell and cover `x64-debug`, `x64-release`, `x64-debug-dll`, `x64-release-dll`, `x64-asan` (MSVC AddressSanitizer), `x64-clang-debug` and `x64-clang-release`. On Linux the presets are `linux-debug` (ASan and UBSan), `linux-release` and `linux-release-shared`.
   - Current totals: jstrm_test about 302,000 checks; jdom_test about 200,000.
2. **Fuzz regressions:** `make fuzz-replay fuzz-jdom-replay fuzz-jdom-edit-replay`. These also run the inputs in `test/fuzz/regress*`.
3. **Fuzzing,** for risky changes: `make fuzz`, `make fuzz-jdom`, or `make fuzz-jdom-edit`, with `FUZZ_TIME` and `FUZZ_JOBS`. This needs clang with libFuzzer (`FUZZ_CC=clang-NN`). The corpora and any crashes are kept in `out/fuzz/` (`make clean` leaves them). Save each crash found as a regression input in `test/fuzz/regress*/`.
4. **JSONTestSuite:** `make jsonts JSONTS=...`. It must report 0 failures, with the `i_` results matching the results file (currently 31 accepted, 4 rejected).
5. **clang UBSan build** of the tests: `-fsanitize=address,undefined -fno-sanitize-recover=all`.
6. **ABI check:** `make abi-check` (needs libabigail 3.x: `abigail-tools`). It compares the shared libraries with the baseline in `abi/`; additions pass, anything else fails. An intended break (only in a new major version) means `make abi-update` in the same commit, plus updating the pinned constants in `test/api_test.c`.

CI: `.github/workflows/ci.yml` runs on GitHub's standard hosted runners (free for this public repo; never use larger runners).
- **Covered:** the Windows presets, the Linux presets with gcc and clang, steps 1, 2 and 4 above with gcc and clang, and step 6 (in a `debian:forky` container, for libabigail 3.0). JSONTestSuite is checked out at the commit named in the results file, and its `i_` results are diffed against that file.
- **Not covered:** fuzzing (step 3).
- **Keep in sync:** when the expected results change, update the results file and the pinned commit together.

Benchmarking:

- Code alignment alone moves throughput by 5-20%. Compare builds compiled with `-O3 -falign-functions=64 -falign-loops=64 -falign-jumps=16`, and confirm with callgrind instruction counts.
- Use the median of several interleaved runs.
- The benchmark tools aren't in the repo; recreate them if needed.

## Windows notes

- **Use CMake.** The Makefile assumes gcc and a POSIX shell, and `make test-locale` uses `localedef`.
- **The libraries and unit tests build and pass with MSVC** (VS 2026, x64 Debug and Release) and with clang-cl. mingw-w64 is not supported for now. Compiler-specific constructs go through `compatibility.h` (for example `JSTRM_UNUSED`).
- **The programs** (`tools/jdom_dump`, the `test/jstrm_cli` test tool, and the examples in `examples/`) build everywhere. The first two use `tools/prog_util.h` (private, not installed) for option parsing (`prog_getopt`: POSIX rules, so options must come before file names), unbuffered binary file reads, and binary stdin/stdout. The examples use only the public headers and standard C, so they can be copied. Unused callback parameters are marked with `(void)param;` in the examples and tools; only `jstrm_cli` still uses `JSTRM_UNUSED`, so only it is built on MSVC with C4100 off (MSVC can't honor `JSTRM_UNUSED` on parameters).
- **The decimal-comma locale tests** run on Windows: from Windows 10 1803 on, the C runtime accepts `de_DE.UTF-8`, and the tests fall back to `de-DE` and `German_Germany.1252`. Each test prints the locale it used, or that it skipped.
- **DLLs** export only what is marked `JSTRM_API`/`JDOM_API` (`jstrm_export.h`); every new public function needs the marker. No vector is exported (the `exports` ctest rejects `_vector_` symbols). Static builds define `JSTRM_STATIC` (CMake propagates it). `api_test` links the built libraries, so with `-DBUILD_SHARED_LIBS=ON` it catches a missing export.
- **Line endings:** `.gitattributes` keeps LF everywhere and marks the fuzz regression inputs as binary. Don't remove it.
- **CRLF in tests:** only LF ends a line for jstrm; CR is whitespace and takes one column. The `crlf:` cases in `jstrm_test.c` pin this down. For exact bytes in CMake scripts (`test/jdom_dump_test.cmake`), on Windows `file(WRITE)` turns `\n` into `\r\n` and `execute_process(OUTPUT_VARIABLE)` alters CRs. Write files with `file(CONFIGURE ... NEWLINE_STYLE)`, and capture output with `OUTPUT_FILE` plus `file(READ ... HEX)`.
