/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include "jstrm_alloc.h"
#include "jstrm_vectors.h"

DEFINE_VECTOR(int, int, JSTRM_MALLOC, JSTRM_FREE)
DEFINE_VECTOR(char, char, JSTRM_MALLOC, JSTRM_FREE)
