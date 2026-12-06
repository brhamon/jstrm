/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JSTRM_ALLOC_H_
#define JSTRM_ALLOC_H_

/*
 * Memory allocation used by jstrm (internal). Defaults to the C library.
 * Compile jstrm.c and jstrm_vectors.c with -DJSTRM_MALLOC=name, -DJSTRM_REALLOC=name
 * and -DJSTRM_FREE=name to substitute other functions with the same signatures;
 * the test suite does this to simulate allocation failures.
 */
#include <stdlib.h>

#ifndef JSTRM_MALLOC
#define JSTRM_MALLOC malloc
#define JSTRM_REALLOC realloc
#define JSTRM_FREE free
#else
void *JSTRM_MALLOC(size_t sz);
void *JSTRM_REALLOC(void *ptr, size_t sz);
void JSTRM_FREE(void *ptr);
#endif

#endif
