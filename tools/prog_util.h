/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef PROG_UTIL_H_
#define PROG_UTIL_H_

/*
 * Helpers for the command-line programs (jdom_dump, and test/jstrm_cli), so
 * they build the same way on POSIX systems and on Windows. Not part of the
 * libraries, and not installed.
 */
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------- file input */

/*
 * Unbuffered reads, as with POSIX open/read/close: prog_read returns what is
 * available (at most n bytes), 0 at end of input, or -1 with errno set, so
 * input arriving on a pipe is parsed as it comes. Files are opened in binary
 * mode: bytes are passed through, CRLF included. fd 0 is standard input.
 */
static inline int prog_open(const char *path)
{
#if defined(_WIN32)
    return _open(path, _O_RDONLY | _O_BINARY);
#else
    return open(path, O_RDONLY);
#endif
}

static inline ptrdiff_t prog_read(int fd, void *buf, size_t n)
{
#if defined(_WIN32)
    return _read(fd, buf, n > INT_MAX ? INT_MAX : (unsigned)n);
#else
    return read(fd, buf, n);
#endif
}

static inline void prog_close(int fd)
{
#if defined(_WIN32)
    _close(fd);
#else
    close(fd);
#endif
}

/*
 * Make standard input and output binary. On Windows they are text streams by
 * default, which turn CRLF into LF on input and LF into CRLF on output; the
 * programs pass bytes through unchanged on every platform. No effect on POSIX.
 */
static inline void prog_binary_stdio(void)
{
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
}

/* -------------------------------------------------------- option parsing */

/*
 * getopt, for systems without it (Windows), and without its global state.
 * POSIX behavior: options may be grouped (-pa) and an option's argument may
 * be attached (-b4096) or the next argument (-b 4096). Scanning stops at the
 * first operand, at "-" (standard input), or after "--".
 *
 * Returns the option character; -1 when the options end (st->ind is then the
 * index of the first operand); '?' for an unknown option; and for a missing
 * argument ':' if optstring starts with ':', otherwise '?'. Unless optstring
 * starts with ':', errors are also reported on stderr.
 */
struct prog_opt {
    int ind;          /* the next argument to look at (start at 1) */
    const char *arg;  /* the current option's argument */
    int opt;          /* the current option character */
    const char *next; /* the rest of a group of options (-pa) */
};
#define PROG_OPT_INIT {1, NULL, 0, NULL}

static inline int prog_getopt(int argc, char *const argv[], const char *optstring,
                              struct prog_opt *st)
{
    bool quiet = optstring[0] == ':';
    if (quiet) ++optstring;
    st->arg = NULL;
    if (st->next == NULL || *st->next == 0) {
        if (st->ind >= argc) return -1;
        const char *a = argv[st->ind];
        if (a[0] != '-' || a[1] == 0) return -1; /* an operand, or "-" */
        ++st->ind;
        if (strcmp(a, "--") == 0) return -1;
        st->next = a + 1;
    }
    int c = (unsigned char)*st->next++;
    st->opt = c;
    const char *spec = c == ':' ? NULL : strchr(optstring, c);
    if (spec == NULL) {
        if (!quiet) fprintf(stderr, "%s: unknown option -%c\n", argv[0], c);
        return '?';
    }
    if (spec[1] == ':') {
        if (*st->next != 0) {
            st->arg = st->next; /* -b4096 */
        } else if (st->ind < argc) {
            st->arg = argv[st->ind++]; /* -b 4096 */
        } else {
            if (!quiet) fprintf(stderr, "%s: option -%c needs an argument\n", argv[0], c);
            st->next = NULL;
            return quiet ? ':' : '?';
        }
        st->next = NULL;
    }
    return c;
}

#endif
