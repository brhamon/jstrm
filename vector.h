/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#ifndef VECTOR_H_
#define VECTOR_H_

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "compatibility.h"

#define VECTOR_MIN_ALLOC 4*sizeof(void*)

#define VECTOR_BLANK_INIT { 0, 0, NULL }

/* C vector - generic heap-based contiguous container
 *
 * Vectors are modeled after C++ std::vector, providing a generic sequential
 * container abstraction for C programs. As with std::vector, each vector has a
 * size and a capacity. The difference between size and capactity determines how
 * many elements may be inserted without forcing a reallocation.
 *
 * Reallocations are costly because the entire contents must be copied to a new
 * location on the heap, and any iterators into the vector are invalidated.
 * It is generally recommended to reserve an adequate amount of space in a
 * vector to hold all the expected insertions. When the ultimate size is
 * unknown, adding elements one-at-a-time is optimized internally through the
 * use of a growth algorithm that doubles the vector's capacity even if only a
 * single element is inserted.
 *
 * To use vector, you first must declare it:
 *
 *     DECLARE_VECTOR(long_long_int, long long int)
 *
 * The first parameter to DECLARE_VECTOR is "Name", which is a unique legal C
 * identifier. The first letter must be [A-Za-z_], followed by zero or more
 * [A-Za-z0-9_]. DECLARE_VECTOR macro will declare the NAME_vector type, and all
 * the methods associated with this type. The second parameter to DECLARE_VECTOR
 * is a legal C type.
 *
 * DECLARE_VECTOR_API(Name, Type, Api) is the same, but puts Api in front of the
 * vector's external declarations (its non-inline functions and its static data).
 * Use it when a shared library defines the vector and its users call it, with
 * Api the library's export marker, such as __declspec(dllimport) on Windows.
 *
 * Adapting C++ templates to C involves heavy use of macros. In this
 * documentation, the declared vector type will be NAME_vector, and individual
 * methods will be referred to as NAME_vector_init, NAME_vector_fini, etc. In
 * actual practice, NAME will be replaced with the Name you passed as the first
 * parameter to DECLARE_VECTOR. So in the example above, the
 * long_long_int_vector type will be declared, and a number of methods with
 * names like long_long_int_vector_init, and long_long_int_vector_fini, will be
 * declared.
 *
 * The contained type may be a pointer, plain-old-data (POD), or an aggregate
 * (struct/union). For pointers and PODs, the methods that take an element
 * value as a parameter, or return one, should use these methods:
 *     NAME_vector_resize_fill,
 *     NAME_vector_get,
 *     NAME_vector_set,
 *     NAME_vector_fill,
 *     NAME_vector_push_back,
 *     NAME_vector_push_front,
 *     NAME_vector_pop_back,
 *     NAME_vector_pop_front,
 *     NAME_vector_front,
 *     NAME_vector_back
 *
 * For aggregates, use the *_ref methods. In these, pass a pointer to the Type
 * for the value of the element:
 *     NAME_vector_resize_fill_ref,
 *     NAME_vector_get_ref,
 *     NAME_vector_set_ref,
 *     NAME_vector_fill_ref,
 *     NAME_vector_push_back_ref,
 *     NAME_vector_push_front_ref,
 *     NAME_vector_pop_back_ref,
 *     NAME_vector_pop_front_ref,
 *     NAME_vector_front_ref,
 *     NAME_vector_back_ref
 *
 * In std::vector, the resize method will default construct new elements;
 * however, in C, we have to explicity call NAME_vector_resize_fill, passing in
 * a default value, or NAME_vector_resize_fill_ref, passing in a pointer to a
 * default element.
 *
 * The DECLARE_VECTOR macro should be used in a header file when a vector type
 * is to be referenced from multiple compilation units. Exactly one of
 * your compilation units must provide the DEFINE_VECTOR macro in order to add
 * the implementations of the non-inlined methods to your appication/library.
 *
 * The DEFINE_VECTOR macro takes four parameters. The first two must exactly
 * match what you provided to DECLARE_VECTOR. The third and fourth paramaters
 * provide the heap memory allocation and deallocation methods. These are
 * commonly "malloc" and "free", but could refer to a different heap memory
 * interface as required.
 *
 *     DEFINE_VECTOR(long_long_int, long long int, malloc, free)
 *
 * The DEFINE_VECTOR_EX macro allows you to define constructors and destructors
 * for the vector's type. These pointer-to-function values have the
 * following prototypes:
 *
 * void Ctor(TYPE *elem);
 * void Dtor(TYPE *elem);
 *
 * The Ctor is called immediately after a new element of the vector is
 * created. Ctors should initialize members that hold owned resources to their
 * initial, empty values.
 *
 * The Dtor is called immediately before an element is destroyed. Dtors should
 * release any owned resources.
 *
 * =============================================================================
 * The methods introduced by the DECLARE_VECTOR macro are as follows:
 *
 * void NAME_vector_init(NAME_vector *self)
 *     Construct the NAME_vector. This method must be called exactly once before
 *     any operations are allowed to the vector.
 *
 * void NAME_vector_fini(NAME_vector *self)
 *     Destruct the NAME_vector. This method must be called exactly once after
 *     all operations on the vector are complete.
 *
 * void NAME_vector_reserve(NAME_vector *self, size_t new_capacity)
 *     Set the capacity to be at least new_capacity. Aborts (in debug builds)
 *     if memory cannot be allocated.
 *
 * int NAME_vector_try_reserve(NAME_vector *self, size_t new_capacity)
 *     Set the capacity to be at least new_capacity. Returns TRUE on success.
 *     Returns FALSE, leaving the vector unchanged, if the size would overflow
 *     or memory cannot be allocated. Reserving first lets callers handle
 *     allocation failure before resizing or inserting.
 *
 * void NAME_vector_resize(NAME_vector *self, size_t count)
 *     If count is less than NAME_vector_size(self), then truncate the vector
 *     to have count elements. Otherwise, extend the size without initializing
 *     any new elements.
 *
 * void NAME_vector_resize_fill(NAME_vector *self, size_t count, TYPE value)
 *     If count is less than NAME_vector_size(self), then truncate the vector
 *     to have count elements. Otherwise, extend the size and initialize any
 *     new elements (when TYPE is a POD or pointer type).
 *
 * void NAME_vector_resize_fill_ref(NAME_vector *self, size_t count,
 *         const TYPE *value_ptr)
 *     If count is less than NAME_vector_size(self), then truncate the vector
 *     to have count elements. Otherwise, extend the size and initialize any
 *     new elements to be a copy of value_ptr.
 *
 * void NAME_vector_assign(NAME_vector *self, NAME_vector *from)
 *     Replace the vector's contents with an exact copy of from.
 *
 * TYPE *NAME_vector_at(NAME_vector *self, size_t pos)
 *     Return a pointer to the pos-th element of self.
 *
 * size_t NAME_vector_pos(NAME_vector *self, TYPE *iter)
 *     Return the index of a pointer (iter) which currently references some
 *     element of self. In debug builds, this method will abort if iter is less
 *     than NAME_vector_begin(self) or greater than or equal to
 *     NAME_vector_end(self). In release builds, the behavior is undefined.
 *
 * TYPE NAME_vector_get(NAME_vector *self, size_t pos)
 *     For TYPEs of POD or pointers, returns the element of vector self at index
 *     pos.
 *
 * void NAME_vector_get_ref(NAME_vector *self, size_t pos, TYPE *value_ptr)
 *     Copies the element of vector self at index pos to value_ptr.
 *
 * void NAME_vector_set(NAME_vector *self, size_t pos, TYPE value)
 *     Assign the value of the element at index pos to value. (PODs and pointer
 *     types only)
 *
 * void NAME_vector_set_ref(NAME_vector *self, size_t pos,
 *         const TYPE *value_ptr)
 *     Assign the value of the element at index pos to a copy of value_ptr.
 *
 * void NAME_vector_fill(NAME_vector *self, size_t pos, size_t n, TYPE value)
 *     Assigns the values of the elements at index pos through pos+n-1 to the
 *     value. Use only for TYPEs of POD or pointer. If the size of the vector is
 *     less than pos+n, it is resized.
 *
 * void NAME_vector_fill_ref(NAME_vector *self, size_t pos, size_t n,
 *         const TYPE *value_ptr)
 *     Assigns the values of the elements at index pos through pos+n-1 to a copy
 *     of value_ptr. If the size of the vector is less than pos+n, it is
 *     resized.
 *
 * int NAME_vector_empty(NAME_vector *self)
 *     Returns TRUE iff NAME_vector_size(self) == 0.
 *
 * size_t NAME_vector_size(NAME_vector *self)
 *     Returns the size of the vector.
 *
 * size_t NAME_vector_capacity(NAME_vector *self)
 *     Returns the capacity of the vector.
 *
 * void NAME_vector_clear(NAME_vector *self)
 *     Set the size of the vector to zero.
 *
 * void NAME_vector_insert_n(NAME_vector *self, size_t pos, size_t count)
 *     Insert count new elements into vector self at index pos. The elements at
 *     pos through size-1 are moved.
 *
 * void NAME_vector_insert(NAME_vector *self, size_t pos)
 *     Insert one new element into vector self at index pos. The elements at
 *     pos through size-1 are moved.
 *
 * void NAME_vector_insert_iter(NAME_vector *self, size_t pos, TYPE *first,
 *         TYPE *last)
 *     Insert a range of elements into vector self at index pos. The elements at
 *     pos through size-1 are moved. The new elements are copied from the
 *     range first through last-1.
 *
 * void NAME_vector_erase_n(NAME_vector *self, size_t pos, size_t count)
 *     Erase count elements from vector self at index pos. The elements at
 *     pos+count through size-1 are moved.
 *
 * void NAME_vector_erase(NAME_vector *self, size_t pos)
 *     Erase one element from vector self at index pos. The elements at
 *     pos+1 through size-1 are moved.
 *
 * void NAME_vector_erase_iter(NAME_vector *self, TYPE *first, TYPE *last)
 *     Erase a range of elements from vector self. The elements at
 *     NAME_vector_pos(last) through size-1 are moved.
 *
 * void NAME_vector_push_back(NAME_vector *self, TYPE value)
 *     Append a new element with the given value (POD and pointer types only).
 *
 * TYPE *NAME_vector_push_back_ref(NAME_vector *self, const TYPE *value_ptr)
 *     Append a new element with a copy of value_ptr.
 *
 * void NAME_vector_push_front(NAME_vector *self, TYPE value)
 *     Insert a new element at the front, assigning it the given value (POD and
 *     pointer types only).
 *
 * TYPE *NAME_vector_push_front_ref(NAME_vector *self, const TYPE *value_ptr)
 *     Insert a new element at the front, copying the new element from
 *     value_ptr.
 *
 * TYPE NAME_vector_pop_back(NAME_vector *self)
 *     Erase and return NAME_vector_back(self) (POD and pointer types only).
 *
 * void NAME_vector_pop_back_ref(NAME_vector *self, TYPE *value_ptr)
 *     Copy NAME_vector_back(self) to value_ptr, then erase it.
 *
 * TYPE NAME_vector_pop_front(NAME_vector *self)
 *     Erase and return NAME_vector_front(self) (POD and pointer types only).
 *
 * void NAME_vector_pop_front_ref(NAME_vector *self, TYPE *value_ptr)
 *     Copy NAME_vector_front(self) to value_ptr, then erase it.
 *
 * void NAME_vector_swap(NAME_vector *self, NAME_vector *other)
 *     Exchange the size, capacity and data of self with other. The actual
 *     elements of the two vectors are NOT copied.
 *
 * TYPE *NAME_vector_begin(NAME_vector *self)
 *     Return a pointer to the first element of vector self.
 *
 * TYPE *NAME_vector_end(NAME_vector *self)
 *     Return a pointer to the last element of vector self.
 *
 * TYPE NAME_vector_front(NAME_vector *self)
 *     Return the first element of vector self (POD and pointer types only).
 *
 * void NAME_vector_front_ref(NAME_vector *self, TYPE *value_ptr)
 *     Copy the first element of vector self to value_ptr.
 *
 * TYPE NAME_vector_back(NAME_vector *self)
 *     Return the last element of vector self (POD and pointer types only).
 *
 * void NAME_vector_back_ref(NAME_vector *self, TYPE *value_ptr)
 *     Copy the last element of vector self to value_ptr.
 *
 */
#define DECLARE_VECTOR_API(Name, Type, Api) \
struct Name ## _vector_; \
typedef int (*Name ## _compare_fn)(Type const *lhs, Type const *rhs); \
typedef void (*Name ## _structor)(Type *elem); \
typedef void (*Name ## _copytor)(Type *dest, Type const *src); \
struct Name ## _vector_ { \
    size_t size; \
    size_t capacity; \
    Type *data; \
}; \
typedef struct Name ## _vector_ Name ## _vector; \
struct Name ## _vector_static_ { \
    char name[32]; \
    Name ## _structor ctor; \
    Name ## _structor dtor; \
    Name ## _copytor cptor; \
}; \
Api extern struct Name ## _vector_static_ Name ## _vector_static; \
static inline void Name ## _vector_ctor_iter(Type *first, Type *last) { \
    while (first != last) { \
        Name ## _vector_static.ctor(first++); \
    } \
} \
static inline void Name ## _vector_dtor_iter(Type *first, Type *last) { \
    while (last != first) { \
        Name ## _vector_static.dtor(--last); \
    } \
} \
static inline void Name ## _vector_cptor_iter(Type *first, Type *last, Type const *from) { \
    while (first != last) { \
        Name ## _vector_static.cptor(first++, from++); \
    } \
} \
static inline void Name ## _vector_cptor_range(Type *first, Type *last, Type const *value_ptr) { \
    while (first != last) { \
        Name ## _vector_static.cptor(first++, value_ptr); \
    } \
} \
Api void Name ## _vector_init(Name ## _vector *self); \
Api void Name ## _vector_fini(Name ## _vector *self); \
Api void Name ## _vector_reserve(Name ## _vector *self, size_t new_capacity); \
Api int Name ## _vector_try_reserve(Name ## _vector *self, size_t new_capacity); \
Api void Name ## _vector_resize(Name ## _vector *self, size_t count); \
Api void Name ## _vector_resize_nostructor(Name ## _vector *self, size_t count); \
Api void Name ## _vector_resize_fill(Name ## _vector *self, size_t count, \
        Type value); \
Api void Name ## _vector_resize_fill_ref(Name ## _vector *self, size_t count, \
        Type const *value_ptr); \
Api void Name ## _vector_assign(Name ## _vector *self, Name ## _vector *from); \
Api void Name ## _vector_assign_array(Name ## _vector *self, Type const *from, size_t size); \
static inline Type *Name ## _vector_iter(Name ## _vector *self, size_t pos) { \
    assert(pos <= self->size); \
    return self->data + pos; \
} \
static inline Type *Name ## _vector_at(Name ## _vector *self, size_t pos) { \
    assert(pos < self->size); \
    return self->data + pos; \
} \
static inline size_t Name ## _vector_pos(Name ## _vector *self, Type *iter) { \
    assert(self->data <= iter && iter <= self->data + self->size); \
    return JSTRM_CAST(size_t, iter - self->data); \
} \
static inline Type Name ## _vector_get(Name ## _vector *self, size_t pos) { \
    Type r; \
    Name ## _vector_static.cptor(&r, Name ## _vector_at(self, pos)); \
    return r; \
} \
static inline void Name ## _vector_get_ref(Name ## _vector *self, size_t pos, Type *value_ptr) { \
    Name ## _vector_static.cptor(value_ptr, Name ## _vector_at(self, pos)); \
} \
static inline void Name ## _vector_set(Name ## _vector *self, size_t pos, Type value) { \
    Type *iter = Name ## _vector_at(self, pos); \
    Name ## _vector_static.dtor(iter); \
    Name ## _vector_static.cptor(iter, &value); \
} \
static inline void Name ## _vector_set_ref(Name ## _vector *self, size_t pos, Type const *value_ptr) { \
    Type *iter = Name ## _vector_at(self, pos); \
    Name ## _vector_static.dtor(iter); \
    Name ## _vector_static.cptor(iter, value_ptr); \
} \
Api void Name ## _vector_fill(Name ## _vector *self, size_t pos, size_t n, Type value); \
Api void Name ## _vector_fill_ref(Name ## _vector *self, size_t pos, size_t n, Type const *value_ptr); \
static inline int Name ## _vector_empty(Name ## _vector *self) { \
    return self->size == 0; \
} \
static inline size_t Name ## _vector_size(Name ## _vector *self) { \
    return self->size; \
} \
static inline size_t Name ## _vector_capacity(Name ## _vector *self) { \
    return self->capacity; \
} \
static inline void Name ## _vector_clear(Name ## _vector *self) { \
    Name ## _vector_resize(self, 0); \
} \
Api void Name ## _vector_insert_n(Name ## _vector *self, size_t pos, size_t count); \
static inline void Name ## _vector_insert(Name ## _vector *self, size_t pos) { \
    Name ## _vector_insert_n(self, pos, 1); \
} \
Api void Name ## _vector_insert_iter(Name ## _vector *self, size_t pos, \
        Type *first, Type *last); \
Api void Name ## _vector_erase_n(Name ## _vector *self, size_t pos, size_t count); \
static inline void Name ## _vector_erase(Name ## _vector *self, size_t pos) { \
    Name ## _vector_erase_n(self, pos, 1); \
} \
Api void Name ## _vector_erase_iter(Name ## _vector *self, Type *first, \
        Type *last); \
static inline void Name ## _vector_push_back(Name ## _vector *self, Type value) { \
    Name ## _vector_insert(self, self->size); \
    Name ## _vector_static.cptor(Name ## _vector_at(self, self->size - 1), &value); \
} \
Api Type *Name ## _vector_push_back_ref(Name ## _vector *self, Type const *value_ptr); \
static inline void Name ## _vector_push_front(Name ## _vector *self, Type value) { \
    Name ## _vector_insert(self, 0); \
    Name ## _vector_static.cptor(Name ## _vector_at(self, 0), &value); \
} \
Api Type *Name ## _vector_push_front_ref(Name ## _vector *self, Type const *value_ptr); \
static inline Type Name ## _vector_pop_back(Name ## _vector *self) { \
    assert(self->size > 0); \
    size_t sz = self->size - 1; \
    Type r; \
    Name ## _vector_static.cptor(&r, Name ## _vector_at(self, sz)); \
    Name ## _vector_erase(self, sz); \
    return r; \
} \
static inline Type Name ## _vector_pop_front(Name ## _vector *self) { \
    Type r; \
    Name ## _vector_static.cptor(&r, Name ## _vector_at(self, 0)); \
    Name ## _vector_erase(self, 0); \
    return r; \
} \
Api void Name ## _vector_pop_back_ref(Name ## _vector *self, Type *value_ptr); \
Api void Name ## _vector_pop_front_ref(Name ## _vector *self, Type *value_ptr); \
Api void Name ## _vector_swap(Name ## _vector *self, Name ## _vector *other); \
static inline Type *Name ## _vector_begin(Name ## _vector *self) { \
    return self->data; \
} \
static inline Type *Name ## _vector_end(Name ## _vector *self) { \
    return self->data + self->size; \
} \
static inline Type Name ## _vector_front(Name ## _vector *self) { \
    Type r; \
    Name ## _vector_static.cptor(&r, Name ## _vector_at(self, 0)); \
    return r; \
} \
Api void Name ## _vector_front_ref(Name ## _vector *self, Type *value_ptr); \
static inline Type Name ## _vector_back(Name ## _vector *self) { \
    Type r; \
    Name ## _vector_static.cptor(&r, Name ## _vector_at(self, self->size - 1)); \
    return r; \
} \
Api void Name ## _vector_back_ref(Name ## _vector *self, Type *value_ptr); \
Api int Name ## _vector_compare_iter(Name ## _vector *self JSTRM_UNUSED, \
        Type const *first, Type const *last, Name ## _vector *rhs, \
        Type const *rhs_first, Name ## _compare_fn cmp_fn); \
static inline int Name ## _vector_compare(Name ## _vector *self, Name ## _vector *rhs, \
        Name ## _compare_fn cmp_fn) { \
    return Name ## _vector_compare_iter(self, self->data, self->data + self->size, \
            rhs, rhs->data, cmp_fn); }

/* the same, for types whose functions need no linkage marker */
#define DECLARE_VECTOR(Name, Type) DECLARE_VECTOR_API(Name, Type, )

/*
 * ============================================================================
 * ============================================================================
 * ============================================================================
 *                                  DEFINE
 * ============================================================================
 * ============================================================================
 * ============================================================================
 */

#define DEFINE_VECTOR_EX(Name, Type, Ctor, Dtor, Cptor, Malloc, Free) \
static void Name ## _structor_noop(Type *elem JSTRM_UNUSED) JSTRM_UNUSED; \
static void Name ## _structor_noop(Type *elem JSTRM_UNUSED) { \
    (void)elem; /* for compilers without JSTRM_UNUSED (MSVC) */ \
} \
static void Name ## _copytor_bitwise(Type *dest, Type const *src) JSTRM_UNUSED; \
static void Name ## _copytor_bitwise(Type *dest, Type const *src) { \
    memmove(dest, src, sizeof(Type)); \
} \
struct Name ## _vector_static_ Name ## _vector_static = { \
    #Name, \
    Ctor, \
    Dtor, \
    Cptor, \
}; \
void Name ## _vector_init(Name ## _vector *self) { \
    memset(self, 0, sizeof(Name ## _vector)); \
} \
void Name ## _vector_fini(Name ## _vector *self) { \
    Name ## _vector_clear(self); \
    Free(self->data); \
} \
int Name ## _vector_try_reserve(Name ## _vector *self, size_t new_capacity) { \
    if (new_capacity <= self->capacity) { \
        return 1; \
    } \
    if (new_capacity > SIZE_MAX / sizeof(Type)) { \
        return 0; \
    } \
    if (new_capacity * sizeof(Type) < VECTOR_MIN_ALLOC) { \
        new_capacity = VECTOR_MIN_ALLOC / sizeof(Type); \
    } else if (new_capacity < self->capacity * 2 && \
               self->capacity <= SIZE_MAX / sizeof(Type) / 2) { \
        new_capacity = self->capacity * 2; \
    } \
    Type *new_data = (Type*)Malloc(new_capacity * sizeof(Type)); \
    if (new_data == NULL) { \
        return 0; \
    } \
    if (self->size != 0) { \
        memmove(new_data, self->data, self->size * sizeof(Type)); \
    } \
    if (self->data != NULL) { \
        Free(self->data); \
    } \
    self->data = new_data; \
    self->capacity = new_capacity; \
    return 1; \
} \
void Name ## _vector_reserve(Name ## _vector *self, size_t new_capacity) { \
    int ok = Name ## _vector_try_reserve(self, new_capacity); \
    assert(ok); \
    (void)ok; \
} \
void Name ## _vector_resize(Name ## _vector *self, size_t count) { \
    Name ## _vector_reserve(self, count); \
    /* (no pointer arithmetic when nothing changes: data may be NULL, and \
     * NULL + 0 is undefined in C) */ \
    if (self->size < count) { \
        Name ## _vector_ctor_iter(self->data + self->size, self->data + count); \
    } else if (count < self->size) { \
        Name ## _vector_dtor_iter(self->data + count, self->data + self->size); \
    } \
    self->size = count; \
} \
void Name ## _vector_resize_nostructor(Name ## _vector *self, size_t count) { \
    Name ## _vector_reserve(self, count); \
    self->size = count; \
} \
void Name ## _vector_resize_fill(Name ## _vector *self, size_t count, Type value) { \
    size_t old_size = self->size; \
    Name ## _vector_resize(self, count); \
    if (old_size < self->size) { \
        Name ## _vector_dtor_iter(self->data + old_size, self->data + self->size); \
        Name ## _vector_cptor_range(self->data + old_size, self->data + self->size, &value); \
    } \
} \
void Name ## _vector_resize_fill_ref(Name ## _vector *self, size_t count, Type const *value_ptr) { \
    size_t old_size = self->size; \
    Name ## _vector_resize(self, count); \
    if (old_size < self->size) { \
        Name ## _vector_dtor_iter(self->data + old_size, self->data + self->size); \
        Name ## _vector_cptor_range(self->data + old_size, self->data + self->size, value_ptr); \
    } \
} \
void Name ## _vector_assign(Name ## _vector *self, Name ## _vector *from) { \
    if (self == from) { \
        return; \
    } \
    Name ## _vector_clear(self); \
    Name ## _vector_resize_nostructor(self, from->size); \
    Name ## _vector_cptor_iter(self->data, self->data + self->size, from->data); \
} \
void Name ## _vector_assign_array(Name ## _vector *self, Type const *from, size_t size) { \
    Name ## _vector_clear(self); \
    Name ## _vector_resize_nostructor(self, size); \
    Name ## _vector_cptor_iter(self->data, self->data + self->size, from); \
} \
void Name ## _vector_fill(Name ## _vector *self, size_t pos, size_t n, Type value) { \
    assert(pos <= self->size); \
    if (pos < self->size) { \
        size_t cp_end = pos + n; \
        if (self->size < cp_end) { \
            cp_end = self->size; \
        } \
        Name ## _vector_dtor_iter(self->data + pos, self->data + cp_end); \
        Name ## _vector_cptor_range(self->data + pos, self->data + cp_end, &value); \
    } \
    if (self->size < pos + n) { \
        Name ## _vector_resize_fill(self, pos + n, value); \
    } \
} \
void Name ## _vector_fill_ref(Name ## _vector *self, size_t pos, size_t n, \
        Type const *value_ptr) { \
    assert(pos <= self->size); \
    if (pos < self->size) { \
        size_t cp_end = pos + n; \
        if (self->size < cp_end) { \
            cp_end = self->size; \
        } \
        Name ## _vector_dtor_iter(self->data + pos, self->data + cp_end); \
        Name ## _vector_cptor_range(self->data + pos, self->data + cp_end, value_ptr); \
    } \
    if (self->size < pos + n) { \
        Name ## _vector_resize_fill_ref(self, pos + n, value_ptr); \
    } \
} \
void Name ## _vector_insert_n(Name ## _vector *self, size_t pos, size_t count) { \
    size_t sz = self->size; \
    assert(pos <= sz); \
    Name ## _vector_resize_nostructor(self, sz + count); \
    Type *iter = self->data + pos; \
    Type *end = self->data + pos + count; \
    if (pos < sz) { \
        memmove(end, iter, (sz - pos) * sizeof(Type)); \
    } \
    Name ## _vector_ctor_iter(iter, end); \
} \
void Name ## _vector_insert_iter(Name ## _vector *self, size_t pos, \
        Type *first, Type *last) { \
    size_t sz = self->size; \
    assert(pos <= sz && first != NULL && last != NULL && first <= last); \
    if (last <= first) { \
        return; \
    } \
    size_t count = (size_t)(last - first); \
    Name ## _vector_resize_nostructor(self, sz + count); \
    Type *iter = self->data + pos; \
    Type *end = self->data + pos + count; \
    if (pos < sz) { \
        memmove(end, iter, (sz - pos) * sizeof(Type)); \
    } \
    Name ## _vector_cptor_iter(iter, end, first); \
} \
void Name ## _vector_erase_n(Name ## _vector *self, size_t pos, size_t count) { \
    size_t nbr_to_move; \
    assert(pos <= self->size); \
    if (pos == self->size) { \
        return; \
    } \
    if (pos + count > self->size) { \
        count = self->size - pos; \
    } \
    Name ## _vector_dtor_iter(self->data + pos, self->data + pos + count); \
    nbr_to_move = self->size - pos - count; \
    if (nbr_to_move != 0) { \
        memmove(self->data + pos, self->data + pos + count, nbr_to_move * sizeof(Type)); \
    } \
    self->size = pos + nbr_to_move; \
} \
void Name ## _vector_erase_iter(Name ## _vector *self, Type *first, Type *last) { \
    size_t fpos = Name ## _vector_pos(self, first); \
    size_t lpos = Name ## _vector_pos(self, last); \
    assert(fpos <= lpos); \
    if (fpos < lpos) { \
        Name ## _vector_erase_n(self, fpos, lpos - fpos); \
    } \
} \
Type *Name ## _vector_push_back_ref(Name ## _vector *self, Type const *value_ptr) { \
    size_t idx = Name ## _vector_size(self); \
    Name ## _vector_insert(self, idx); \
    Type *elem = Name ## _vector_at(self, idx); \
    Name ## _vector_static.cptor(elem, value_ptr); \
    return elem; \
} \
Type *Name ## _vector_push_front_ref(Name ## _vector *self, Type const *value_ptr) { \
    Name ## _vector_insert(self, 0); \
    Name ## _vector_static.cptor(Name ## _vector_at(self, 0), value_ptr); \
    return self->data; \
} \
void Name ## _vector_pop_back_ref(Name ## _vector *self, Type *value_ptr) { \
    size_t idx = Name ## _vector_size(self); \
    assert(idx > 0); \
    Name ## _vector_static.cptor(value_ptr, Name ## _vector_at(self, --idx)); \
    Name ## _vector_erase(self, idx); \
} \
void Name ## _vector_pop_front_ref(Name ## _vector *self, Type *value_ptr) { \
    assert(self->size > 0); \
    Name ## _vector_static.cptor(value_ptr, Name ## _vector_at(self, 0)); \
    Name ## _vector_erase(self, 0); \
} \
void Name ## _vector_front_ref(Name ## _vector *self, Type *value_ptr) { \
    assert(self->size > 0); \
    Name ## _vector_static.cptor(value_ptr, Name ## _vector_at(self, 0)); \
} \
void Name ## _vector_back_ref(Name ## _vector *self, Type *value_ptr) { \
    assert(self->size > 0); \
    Name ## _vector_static.cptor(value_ptr, Name ## _vector_at(self, self->size - 1)); \
} \
void Name ## _vector_swap(Name ## _vector *self, Name ## _vector *other) { \
    Name ## _vector tmp = *self; \
    *self = *other; \
    *other = tmp; \
} \
int Name ## _vector_compare_iter(Name ## _vector *self JSTRM_UNUSED, \
        Type const *first, Type const *last, Name ## _vector *rhs, \
        Type const *rhs_first, Name ## _compare_fn cmp_fn) { \
    (void)self; /* used only by assert */ \
    int result = 0; \
    assert(Name ## _vector_pos(self, (Type *)first) <= Name ## _vector_pos(self, (Type *)last)); \
    assert((rhs->data <= rhs_first) && ((size_t)(rhs_first - rhs->data) <= rhs->size)); \
    Type const *rhs_end = Name ## _vector_end(rhs); \
    while ((result == 0) && (rhs_first != rhs_end) && (first != last)) { \
        result = (*cmp_fn)(first++, rhs_first++); \
    } \
    if (result == 0) { \
        if ((rhs_first == rhs_end) && (first != last)) { \
            result = 1; \
        } else if ((rhs_first != rhs_end) && (first == last)) { \
            result = -1; \
        } \
    } \
    return result; \
}

#define DEFINE_VECTOR(Name, Type, Malloc, Free) \
     DEFINE_VECTOR_EX(Name, Type, Name ## _structor_noop, Name ## _structor_noop, Name ## _copytor_bitwise, Malloc, Free)

#endif
