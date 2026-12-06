/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include "jdom_impl.h"
#include "jdom_alloc.h"

DEFINE_VECTOR(jdom_member, struct jdom_member, JDOM_MALLOC, JDOM_FREE)
DEFINE_VECTOR(jdom_frame, struct jdom_frame, JDOM_MALLOC, JDOM_FREE)
DEFINE_VECTOR(jdom_slot, uint32_t, JDOM_MALLOC, JDOM_FREE)
DEFINE_VECTOR(jdom_doc_ptr, jdom_doc_ptr, JDOM_MALLOC, JDOM_FREE)
