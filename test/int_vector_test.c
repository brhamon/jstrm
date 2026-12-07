/* SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Brian Hamon
 */
#include <stdlib.h>
#include <assert.h>
#include <stdio.h>
#include "../jstrm_vectors.h"

#define NELTS(x) (sizeof(x)/sizeof(x[0]))

static int int_compare(const int *lhs, const int *rhs) {
    return *lhs - *rhs;
}

static int tests_executed = 0;
static int tests_passed = 0;
static int tests_failed = 0;

#define CU_ASSERT_EQUAL(expression, expected_value) \
    do { \
        ++tests_executed; \
        if ((expression) == (expected_value)) { \
            ++tests_passed; \
        } else { \
            ++tests_failed; \
            printf("FAIL: %s (%s:%d)\n", #expression, __FILE__, __LINE__); \
        } \
    } while(0);

#define CU_ASSERT_TRUE(expression) \
    do { \
        ++tests_executed; \
        if (expression) { \
            ++tests_passed; \
        } else { \
            ++tests_failed; \
            printf("FAIL: %s (%s:%d)\n", #expression, __FILE__, __LINE__); \
        } \
    } while(0);

#define CU_ASSERT_FALSE(expression) \
    do { \
        ++tests_executed; \
        if (!(expression)) { \
            ++tests_passed; \
        } else { \
            ++tests_failed; \
            printf("FAIL: %s (%s:%d)\n", #expression, __FILE__, __LINE__); \
        } \
    } while(0);

void test_int_vector(void)
{
    int_vector a;
    int_vector b;
    static int foo[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    static int *foo_end = foo + NELTS(foo);
    static int new_exch[] = {2, 7, 2};
    static int exp_jenny[] = {2, 0, 6, 2, 7, 2, 5, 3, 0, 9};

    int_vector_init(&a);
    int_vector_init(&b);
    CU_ASSERT_EQUAL(int_vector_size(&a), 0);
    CU_ASSERT_TRUE(int_vector_empty(&a));
    int_vector_push_back(&a, 42);
    CU_ASSERT_FALSE(int_vector_empty(&a));
    CU_ASSERT_EQUAL(int_vector_size(&a), 1);
    CU_ASSERT_EQUAL(int_vector_front(&a), 42);
    CU_ASSERT_EQUAL(int_vector_back(&a), 42);
    CU_ASSERT_EQUAL(int_vector_pop_front(&a), 42);
    CU_ASSERT_TRUE(int_vector_empty(&a));

    int_vector_push_back(&a, 8);
    int_vector_push_back(&a, 9);
    CU_ASSERT_EQUAL(int_vector_at(&a, 0) + 1, int_vector_at(&a, 1));
    int_vector_insert(&a, 1);
    CU_ASSERT_EQUAL(int_vector_size(&a), 3);
    CU_ASSERT_EQUAL(int_vector_get(&a, 0), 8);
    CU_ASSERT_EQUAL(int_vector_get(&a, 2), 9);
    int_vector_set(&a, 1, 6);
    CU_ASSERT_EQUAL(int_vector_get(&a, 1), 6);
    int_vector_insert_n(&a, 2, 3);
    int_vector_set(&a, 4, 3);
    int_vector_set(&a, 3, 5);
    int_vector_set(&a, 2, 7);
    CU_ASSERT_EQUAL(int_vector_pop_back(&a), 9);
    CU_ASSERT_EQUAL(int_vector_size(&a), 5);
    int_vector_insert_iter(&a, int_vector_size(&a), foo, foo_end);
    CU_ASSERT_EQUAL(int_vector_size(&a), 5 + NELTS(foo));
    int_vector_erase_n(&a, 6, 8);
    CU_ASSERT_EQUAL(int_vector_size(&a), 7);
    CU_ASSERT_EQUAL(int_vector_get(&a, 0), 8);
    CU_ASSERT_EQUAL(int_vector_get(&a, 1), 6);
    CU_ASSERT_EQUAL(int_vector_get(&a, 2), 7);
    CU_ASSERT_EQUAL(int_vector_get(&a, 3), 5);
    CU_ASSERT_EQUAL(int_vector_get(&a, 4), 3);
    CU_ASSERT_EQUAL(int_vector_get(&a, 5), 0);
    CU_ASSERT_EQUAL(int_vector_get(&a, 6), 9);
    int_vector_insert_n(&a, 0, 2);
    int_vector_set(&a, 0, 0);
    int_vector_set(&a, 1, 6);
    int_vector_push_front(&a, 2);
    CU_ASSERT_EQUAL(int_vector_size(&a), 10);
    CU_ASSERT_EQUAL(int_vector_get(&a, 0), 2);
    CU_ASSERT_EQUAL(int_vector_get(&a, 1), 0);
    CU_ASSERT_EQUAL(int_vector_get(&a, 2), 6);
    CU_ASSERT_EQUAL(int_vector_get(&a, 3), 8);
    CU_ASSERT_EQUAL(int_vector_get(&a, 4), 6);
    CU_ASSERT_EQUAL(int_vector_get(&a, 5), 7);
    CU_ASSERT_EQUAL(int_vector_get(&a, 6), 5);
    CU_ASSERT_EQUAL(int_vector_get(&a, 7), 3);
    CU_ASSERT_EQUAL(int_vector_get(&a, 8), 0);
    CU_ASSERT_EQUAL(int_vector_get(&a, 9), 9);
    int_vector_erase_n(&a, 3, 3);
    int_vector_insert_iter(&a, 3, new_exch, new_exch + 3);
    int_vector_assign_array(&b, exp_jenny, NELTS(exp_jenny));
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) == 0);

    int_vector_clear(&a);
    int_vector_clear(&b);
    CU_ASSERT_TRUE(int_vector_empty(&a));

    int_vector_resize_fill(&a, 1000000, -2);
    CU_ASSERT_TRUE(int_vector_capacity(&a) >= 1000000);
    CU_ASSERT_EQUAL(int_vector_size(&a), 1000000);
    CU_ASSERT_EQUAL(int_vector_front(&a), -2);
    CU_ASSERT_EQUAL(int_vector_back(&a), -2);
    int *iter;
    size_t count;
    int err = 0;
    for (count = 0, iter = int_vector_begin(&a); iter != int_vector_end(&a); ++count, ++iter) {
        if (*iter != -2) {
            ++err;
        }
    }
    CU_ASSERT_EQUAL(err, 0);
    CU_ASSERT_EQUAL(count, 1000000);
    int_vector_set(&a, 100000, 1);
    int_vector_set(&a, 399999, 2);
    int_vector_set(&a, 500000, 3);
    int_vector_set(&a, 899999, 4);
    int_vector_erase_n(&a, 0, 100000);
    CU_ASSERT_EQUAL(int_vector_size(&a), 900000);
    int_vector_erase_n(&a, 800000, 100000);
    CU_ASSERT_EQUAL(int_vector_size(&a), 800000);
    int_vector_erase_n(&a, 300000, 100000);
    CU_ASSERT_EQUAL(int_vector_size(&a), 700000);
    CU_ASSERT_EQUAL(int_vector_get(&a,      0), 1);
    CU_ASSERT_EQUAL(int_vector_get(&a, 299999), 2);
    CU_ASSERT_EQUAL(int_vector_get(&a, 300000), 3);
    CU_ASSERT_EQUAL(int_vector_get(&a, 699999), 4);
    CU_ASSERT_EQUAL(int_vector_front(&a), 1);
    CU_ASSERT_EQUAL(int_vector_back(&a), 4);
    int_vector_resize_fill(&a, 701000, 1234);      /* extend by 1k elems */
    CU_ASSERT_EQUAL(int_vector_size(&a), 701000);
    CU_ASSERT_EQUAL(int_vector_get(&a, 699999), 4);
    CU_ASSERT_EQUAL(int_vector_get(&a, 700000), 1234);
    CU_ASSERT_EQUAL(int_vector_back(&a), 1234);
    int_vector_resize_fill(&b, 75, 21);
    int_vector_assign(&b, &b);   /* does nothing */
    CU_ASSERT_TRUE(int_vector_compare(&b, &b, int_compare) == 0);
    int_vector_assign(&a, &b);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) == 0);
    int_vector_pop_back(&b);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) > 0);
    int_vector_pop_back(&a);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) == 0);
    int_vector_pop_back(&a);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) < 0);
    CU_ASSERT_EQUAL(int_vector_size(&a), 73);
    CU_ASSERT_EQUAL(int_vector_size(&b), 74);
    int_vector_fill(&a, 65, 5, 37);
    CU_ASSERT_EQUAL(int_vector_size(&a), 73);
    int_vector_fill(&a, 71, 5, 88);
    CU_ASSERT_EQUAL(int_vector_size(&a), 76);
    int_vector_fill(&a, 76, 5, 101);
    CU_ASSERT_EQUAL(int_vector_size(&a), 81);
    int_vector_erase_n(&a, 0, 60);
    /*                           60  61  62  63  64  65  66  67  68  69  70  71  72  73  74  75  76   77   78   79   80 */
    static const int a_exp[] = { 21, 21, 21, 21, 21, 37, 37, 37, 37, 37, 21, 88, 88, 88, 88, 88, 101, 101, 101, 101, 101 };
    int_vector_assign_array(&b, a_exp, NELTS(a_exp));
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) == 0);
    int_vector_erase_n(&a, 21, 100);
    int_vector_erase_n(&a, 18, 5);
    CU_ASSERT_EQUAL(int_vector_size(&a), 18);
    int_vector_erase_iter(&a, int_vector_at(&a, 12), int_vector_end(&a));
    CU_ASSERT_EQUAL(int_vector_size(&a), 12);
    CU_ASSERT_TRUE(int_vector_compare_iter(&b, int_vector_begin(&b), int_vector_at(&b, 12), &a, int_vector_begin(&a), int_compare) == 0);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) < 0);
    int_vector_swap(&a, &b);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) > 0);

    int_vector_assign_array(&a, a_exp, 12);
    CU_ASSERT_TRUE(int_vector_compare(&a, &b, int_compare) == 0);

    int_vector_fini(&b);
    int_vector_fini(&a);
}

int main(void) {
    test_int_vector();
    printf("Tests: passed %d, failed %d, skipped %d\n", tests_passed, tests_failed,
            tests_executed - tests_passed - tests_failed);
    return tests_failed == 0 ? 0 : 1;
}