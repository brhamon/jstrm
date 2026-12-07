/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JSTRM_COMPATIBILITY_H_
#define JSTRM_COMPATIBILITY_H_

/*
 * Compiler portability macros.
 *
 * JSTRM_UNUSED marks a parameter, variable or function that may go unused, to
 * silence warnings about it. gcc and clang (including clang-cl) support it;
 * other compilers, such as MSVC, get nothing.
 *
 *     static bool on_null(void *ctx JSTRM_UNUSED) { return true; }
 */
#if defined(__GNUC__) || defined(__clang__)
#define JSTRM_UNUSED __attribute__((unused))
#else
#define JSTRM_UNUSED
#endif

/*
 * JSTRM_CAST(type, expr) converts expr to type: static_cast in C++, so the
 * public headers stay clean with -Wold-style-cast, and a plain cast in C.
 */
#ifdef __cplusplus
#define JSTRM_CAST(type, expr) static_cast<type>(expr)
#else
#define JSTRM_CAST(type, expr) ((type)(expr))
#endif

#endif
