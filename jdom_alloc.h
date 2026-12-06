/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef JDOM_ALLOC_H_
#define JDOM_ALLOC_H_

/*
 * Memory allocation used by jdom (internal). Defaults to jstrm's hooks (see
 * jstrm_alloc.h), so one set of -DJSTRM_MALLOC=... definitions covers both
 * libraries; -DJDOM_MALLOC=... etc. override jdom's separately.
 */
#include "jstrm_alloc.h"

#ifndef JDOM_MALLOC
#define JDOM_MALLOC JSTRM_MALLOC
#define JDOM_REALLOC JSTRM_REALLOC
#define JDOM_FREE JSTRM_FREE
#else
void *JDOM_MALLOC(size_t sz);
void *JDOM_REALLOC(void *ptr, size_t sz);
void JDOM_FREE(void *ptr);
#endif

#endif
