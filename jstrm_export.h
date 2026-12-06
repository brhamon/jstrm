/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JSTRM_EXPORT_H_
#define JSTRM_EXPORT_H_

/*
 * Linkage of the public API: JSTRM_API marks jstrm's functions and data,
 * JDOM_API jdom's. They are separate because jdom.dll imports jstrm's
 * functions while it exports its own.
 *
 * On Windows they expand to __declspec(dllimport) for users of the DLLs. A
 * program that links the static libraries must define JSTRM_STATIC before
 * including any jstrm header (CMake's jstrm::jstrm and jstrm::jdom targets,
 * and the static builds' pkg-config files, define it automatically).
 * JSTRM_EXPORTS and JDOM_EXPORTS are defined only while building the DLLs.
 *
 * With gcc and clang elsewhere, they mark the public API as visible, so the
 * libraries can be built with -fvisibility=hidden.
 */
#if defined(_WIN32) || defined(__CYGWIN__)
#  if defined(JSTRM_STATIC)
#    define JSTRM_API
#    define JDOM_API
#  else
#    if defined(JSTRM_EXPORTS)
#      define JSTRM_API __declspec(dllexport)
#    else
#      define JSTRM_API __declspec(dllimport)
#    endif
#    if defined(JDOM_EXPORTS)
#      define JDOM_API __declspec(dllexport)
#    else
#      define JDOM_API __declspec(dllimport)
#    endif
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define JSTRM_API __attribute__((visibility("default")))
#  define JDOM_API __attribute__((visibility("default")))
#else
#  define JSTRM_API
#  define JDOM_API
#endif

#endif
