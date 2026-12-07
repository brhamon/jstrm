# Compatibility and versioning

jstrm and jdom are released together, with one version number
(`JSTRM_VERSION`, `jstrm_version()`), and follow
[semantic versioning](https://semver.org/) from 1.0.0 on. This page says what
the version number promises.

## Before 1.0

Versions 0.x made no promises: any 0.x release could change the API or the
ABI, and [CHANGELOG.md](../CHANGELOG.md) lists the breaking changes. Their
shared libraries' soname carried the minor version (`libjstrm.so.0.3`). From
1.0.0 on, the soname carries only the major version (`libjstrm.so.1`), and
CMake's `find_package` accepts any release with the same major version that
is at least as new as the one asked for.

## From 1.0 on

| Release | Allowed changes |
|---|---|
| patch (1.0.x) | bug fixes; no new functions, flags or codes |
| minor (1.x.0) | additions that keep source and binary compatibility (below) |
| major (x.0.0) | anything, listed in the changelog |

A program built against 1.a.b runs with any 1.c.d library where c ≥ a,
without recompiling, and compiles against any later 1.x headers without
changes.

Within a major version:

- **The shared libraries keep their names:** `libjstrm.so.1` and
  `libjdom.so.1` (the soname carries only the major version). On Windows the
  DLLs are `jstrm.dll` and `jdom.dll`. CMake's `find_package(jstrm 1.2)`
  accepts any 1.x at least 1.2.
- **Exported functions** are never removed, and their signatures never
  change. A function that is to go away in the next major version is marked
  deprecated in the docs first.
- **Struct sizes and layouts stay the same:**
  - `struct jstrm`, `struct jdom_parser` and `struct jdom_writer` are storage
    of a fixed size (`JSTRM_STORAGE_SIZE`, `JDOM_PARSER_STORAGE_SIZE`,
    `JDOM_WRITER_STORAGE_SIZE`) and alignment. Their contents are private and
    can change in any release.
  - `struct jstrm_sax` keeps its layout: no callback is added to it. A new
    kind of event would come with a new function.
  - `struct jdom_value` (16 bytes), `struct jdom_member` and
    `struct jdom_error` keep their layouts.
  - `struct jdom_match` keeps the offsets of its fields, but may gain new
    fields at the end in a minor release. jdom creates it and passes a
    pointer to your callback: read it through that pointer, and don't
    declare, copy, or allocate one. The value of the `tag`
    field of `struct jdom_value` is private.
  - `struct jdom_doc` is opaque.
- **Values compiled into programs never change:** the `jstrm_err_*` and
  `jdom_err_*` codes, the values of `enum jdom_type`, the flag bits
  (`JSTRM_*`, `JDOM_DUP_*`), `JDOM_CLONE_ALL`, `JDOM_MATCH_DETACH`, and the
  writer options (`JDOM_WRITE_*`).
- **New flags and codes:**
  - New flags and writer options may be added in minor releases, in the bits
    reserved for them. Older libraries reject reserved bits (`jstrm_err_flags`,
    `jdom_err_flags`, or a failing writer), so a program that uses a newer
    option fails cleanly with an older library instead of being misread.
  - New error codes may be added in minor releases. Treat an unknown code as
    a failure, and use `jstrm_strerror`/`jdom_strerror` to describe it.
  - `enum jdom_type` gains no values within a major version, since a program
    would then be handed a kind of value it doesn't know.
- **Behavior:**
  - What each set of flags accepts and rejects stays the same, apart from
    bug fixes.
  - A match pattern that is accepted keeps its meaning. A minor release may
    accept syntax that is rejected now (`jdom_err_pattern`), such as more of
    jq's.
  - The writer's output for a given value and options stays the same, byte
    for byte, apart from bug fixes.
  - The default limits (`JSTRM_DEFAULT_MAX_DEPTH`, `JSTRM_DEFAULT_MAX_STRING`)
    stay the same.

## What isn't covered

These can change in any release:

- the text returned by `jstrm_strerror`, `jdom_strerror` and
  `jstrm_state_name`, and the text of error messages (such as
  `jdom_error.message`). Compare codes, not strings.
- the contents of the opaque storage, and the private headers
  (`jstrm_impl.h`, `jdom_impl.h`, `jstrm_alloc.h`, `jdom_alloc.h`,
  `vector.h`, `compatibility.h`, the `*_vectors.h` headers), which aren't
  installed
- the programs (`jdom_dump`, `jstrm_cli`, and the examples): their names,
  options and output
- performance, memory use, and the number and size of allocations
- the build: CMake options, Makefile targets, and the supported compilers

## How it's checked

- **`test/abi_check.sh`** (`make abi-check`, and a CI job) compares the
  Linux shared libraries with the ABI recorded in `abi/`, using libabigail.
  Added functions pass. Removed functions, changed signatures, and changed
  public structs fail.
- **`test/api_test.c`** pins every error code, `enum jdom_type` value, flag
  bit and writer option, and the sizes of the storage structs and of
  `struct jdom_value`, with static assertions, on every platform. abidiff
  can't see most of these, since the codes are passed as `int` and the flags
  are macros, and it runs only on Linux.
- **The `exports` test** checks that the Linux shared libraries export the
  documented API and nothing else. On Windows only functions marked
  `JSTRM_API`/`JDOM_API` are exported, and `api_test`, linked against the
  DLLs, fails if one is missing.

The ABI recorded in `abi/` is replaced, rather than added to, only with a new
major version.
