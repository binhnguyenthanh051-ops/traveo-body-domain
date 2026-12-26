/*
 * test_wflash_fake.c — host tests of the work-flash fake itself: the parts the
 * NVM's tests lean on (ADR-0028 D8). A fake that is wrong makes every test
 * above it worthless. Test harness — exempt from MISRA.
 */
#include <string.h>
#include "unity.h"
#include "wflash_fake.h"

#define A   (WF_BASE)
#define B   (WF_BASE + (2U * WF_SECTOR_SIZE))

static const uint8_t OLD[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
static const uint8_t NEW[8] = { 9U, 9U, 9U, 9U, 9U, 9U, 9U, 9U };

void setUp(void) { wflash_fake_reset(); }
void tearDown(void) {}

/* @test ADR-0028 D8 : a broken erase reports an error and keeps the old content */
void test_a_broken_erase_keeps_the_old_content(void)
{
    uint8_t got[8];
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(A, OLD, sizeof OLD));
    wflash_fake_break_erase(A, 1);
    TEST_ASSERT_TRUE(g_wflash_fake.erase_sector(A) < 0);
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(A, got, sizeof got));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(OLD, got, sizeof got);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_erase_count(A));
}

void test_a_broken_sector_does_not_affect_another_one(void)
{
    wflash_fake_break_erase(A, 1);
    wflash_fake_break_program(A, 1);
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.erase_sector(B));
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(B, NEW, sizeof NEW));
}

void test_a_broken_program_leaves_the_word_erased(void)
{
    wflash_fake_break_program(A, 1);
    TEST_ASSERT_TRUE(g_wflash_fake.write(A, NEW, sizeof NEW) < 0);
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(A, sizeof NEW));
}

void test_broken_survives_a_power_cycle_and_can_be_cleared(void)
{
    wflash_fake_break_erase(A, 1);
    wflash_fake_power_cycle();
    TEST_ASSERT_TRUE(g_wflash_fake.erase_sector(A) < 0);
    wflash_fake_break_erase(A, 0);
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.erase_sector(A));
    wflash_fake_break_erase(A, 1);
    wflash_fake_reset();
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.erase_sector(A));
}

void test_a_power_loss_during_a_broken_erase_still_tears_the_sector(void)
{
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(A, OLD, sizeof OLD));
    wflash_fake_break_erase(A, 1);
    wflash_fake_fail_after(0);
    TEST_ASSERT_TRUE(g_wflash_fake.erase_sector(A) < 0);
    wflash_fake_power_cycle();
    uint8_t got[8];
    TEST_ASSERT_TRUE(g_wflash_fake.read_checked(A, got, sizeof got) < 0);
}

void test_every_call_is_counted_on_its_sector(void)
{
    uint8_t got[4];
    (void)g_wflash_fake.erase_sector(A);
    (void)g_wflash_fake.write(A, OLD, sizeof OLD);
    (void)g_wflash_fake.blank_check(B, 4U);
    (void)g_wflash_fake.read_checked(A, got, sizeof got);
    TEST_ASSERT_EQUAL_UINT(4U, wflash_fake_calls());
    TEST_ASSERT_EQUAL_UINT(3U, wflash_fake_sector_calls(A));
    TEST_ASSERT_EQUAL_UINT(1U, wflash_fake_sector_calls(B));
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_out_of_range());
}

void test_a_call_outside_the_flash_is_counted(void)
{
    uint8_t got[4];
    (void)g_wflash_fake.read_checked(WF_BASE - 4U, got, sizeof got);
    (void)g_wflash_fake.write(WF_BASE + (WF_SECTORS * WF_SECTOR_SIZE), OLD, sizeof OLD);
    TEST_ASSERT_EQUAL_UINT(2U, wflash_fake_out_of_range());
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_broken_erase_keeps_the_old_content);
    RUN_TEST(test_a_broken_sector_does_not_affect_another_one);
    RUN_TEST(test_a_broken_program_leaves_the_word_erased);
    RUN_TEST(test_broken_survives_a_power_cycle_and_can_be_cleared);
    RUN_TEST(test_a_power_loss_during_a_broken_erase_still_tears_the_sector);
    RUN_TEST(test_every_call_is_counted_on_its_sector);
    RUN_TEST(test_a_call_outside_the_flash_is_counted);
    return UNITY_END();
}
