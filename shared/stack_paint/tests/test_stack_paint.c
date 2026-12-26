/*
 * test_stack_paint.c -- painting a stack and reading its high-water back (REQ-LOG-017).
 *
 * Test harness -- MISRA does not apply (docs/coding-standard.md).
 */
#include "unity.h"
#include "stack_paint.h"

#include <stdlib.h>

#define WORDS 64U

static uint32_t s_stack[WORDS + 2U];      /* [0] and [WORDS + 1] are guards */
static uint32_t *const lo = &s_stack[1];
static uint32_t *const hi = &s_stack[1U + WORDS];

void setUp(void)
{
    for (uint32_t i = 0U; i < WORDS + 2U; i++) { s_stack[i] = 0x11111111UL; }
}

void tearDown(void) {}

/* @test REQ-LOG-017 : the paint covers exactly [lo, hi) */
static void test_fill_paints_the_region_and_nothing_else(void)
{
    stack_paint_fill(lo, hi);
    TEST_ASSERT_EQUAL_HEX32(0x11111111UL, s_stack[0]);
    TEST_ASSERT_EQUAL_HEX32(0x11111111UL, s_stack[WORDS + 1U]);
    for (uint32_t i = 0U; i < WORDS; i++) { TEST_ASSERT_EQUAL_HEX32(STACK_PAINT_PATTERN, lo[i]); }
}

/* @test REQ-LOG-017 : an untouched paint is all free */
static void test_an_untouched_stack_is_all_free(void)
{
    stack_paint_fill(lo, hi);
    TEST_ASSERT_EQUAL_UINT16(WORDS, stack_paint_free_words(lo, hi));
}

/* @test REQ-LOG-017 : a full-descending stack used down to word k leaves k words free */
static void test_use_from_the_top_down_leaves_the_bottom_free(void)
{
    stack_paint_fill(lo, hi);
    for (uint32_t i = 40U; i < WORDS; i++) { lo[i] = 0xDEADBEEFUL; }    /* deepest push at lo[40] */
    TEST_ASSERT_EQUAL_UINT16(40U, stack_paint_free_words(lo, hi));
}

/* @test REQ-LOG-017 : the deepest touch counts, even if words above it look painted again */
static void test_the_deepest_touched_word_sets_the_mark(void)
{
    stack_paint_fill(lo, hi);
    lo[10] = 0x00000000UL;                     /* a deep interrupt wrote here once ... */
    TEST_ASSERT_EQUAL_UINT16(10U, stack_paint_free_words(lo, hi));
}

/* @test REQ-LOG-017 : a stack used to its last word has none free */
static void test_a_full_stack_has_none_free(void)
{
    stack_paint_fill(lo, hi);
    lo[0] = 0x12345678UL;
    TEST_ASSERT_EQUAL_UINT16(0U, stack_paint_free_words(lo, hi));
}

/* @test REQ-LOG-017 : an empty or inverted region paints nothing and reads 0 */
static void test_an_empty_region_is_left_alone(void)
{
    stack_paint_fill(hi, lo);
    stack_paint_fill(lo, lo);
    TEST_ASSERT_EQUAL_HEX32(0x11111111UL, lo[0]);
    TEST_ASSERT_EQUAL_UINT16(0U, stack_paint_free_words(lo, lo));
    TEST_ASSERT_EQUAL_UINT16(0U, stack_paint_free_words(hi, lo));
}

/* @test REQ-LOG-017 : more than 0xFFFF free words saturate, never wrap */
static void test_free_words_saturate_at_16_bits(void)
{
    const uint32_t n = 70000U;
    uint32_t *big = calloc(n, sizeof *big);
    TEST_ASSERT_NOT_NULL(big);
    stack_paint_fill(big, big + n);
    TEST_ASSERT_EQUAL_UINT16(0xFFFFU, stack_paint_free_words(big, big + n));
    free(big);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_fill_paints_the_region_and_nothing_else);
    RUN_TEST(test_an_untouched_stack_is_all_free);
    RUN_TEST(test_use_from_the_top_down_leaves_the_bottom_free);
    RUN_TEST(test_the_deepest_touched_word_sets_the_mark);
    RUN_TEST(test_a_full_stack_has_none_free);
    RUN_TEST(test_an_empty_region_is_left_alone);
    RUN_TEST(test_free_words_saturate_at_16_bits);
    return UNITY_END();
}
