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

/* A write of two words, cut during the second one: the word at A + 4 is torn. */
static void tear_second_word(wf_torn_mode_t mode)
{
    wflash_fake_set_torn_mode(mode);
    wflash_fake_fail_after(1);
    TEST_ASSERT_TRUE(g_wflash_fake.write(A, NEW, sizeof NEW) < 0);
    wflash_fake_power_cycle();
}

/* @test ADR-0028 D8 : a half-written word can look blank */
void test_a_torn_word_can_look_blank(void)
{
    uint8_t got[4];
    tear_second_word(WF_TORN_BLANK);
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(A + 4U, 4U));
    TEST_ASSERT_TRUE(g_wflash_fake.read_checked(A + 4U, got, sizeof got) < 0);
}

void test_programming_a_torn_word_that_looks_blank_fails_but_is_no_violation(void)
{
    tear_second_word(WF_TORN_BLANK);
    TEST_ASSERT_TRUE(g_wflash_fake.write(A + 4U, NEW, 4U) < 0);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());
    tear_second_word(WF_TORN_ECC);
    TEST_ASSERT_TRUE(g_wflash_fake.write(A + 4U, NEW, 4U) < 0);
    TEST_ASSERT_TRUE(wflash_fake_reprogram_violations() > 0U);
}

/* @test ADR-0028 D8 : a half-written word can look complete */
void test_a_torn_word_can_look_complete(void)
{
    uint8_t got[8];
    tear_second_word(WF_TORN_COMPLETE);
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.blank_check(A + 4U, 4U));
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(A, got, sizeof got));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(NEW, got, sizeof got);
}

void test_a_cut_erase_can_leave_the_old_content_readable(void)
{
    uint8_t got[8];
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(A, OLD, sizeof OLD));
    wflash_fake_set_torn_mode(WF_TORN_COMPLETE);
    wflash_fake_fail_after(0);
    TEST_ASSERT_TRUE(g_wflash_fake.erase_sector(A) < 0);
    wflash_fake_power_cycle();
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(A, got, sizeof got));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(OLD, got, sizeof got);
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(A + 8U, 4U));     /* was blank before */
}

/* How the torn word looks now: 0 blank, 1 complete, 2 unreadable, 3 wrong bits. */
static unsigned look(void)
{
    uint8_t got[4];
    if (g_wflash_fake.blank_check(A + 4U, 4U) == 1) { return 0U; }
    if (g_wflash_fake.read_checked(A + 4U, got, sizeof got) < 0) { return 2U; }
    return (memcmp(got, &NEW[4], sizeof got) == 0) ? 1U : 3U;
}

/* @test ADR-0028 D8 : a half-written word can change from start to start, but not within one */
void test_an_unstable_word_changes_only_at_a_start(void)
{
    unsigned seen[4] = { 0U, 0U, 0U, 0U };
    wflash_fake_set_seed(7U);
    tear_second_word(WF_TORN_UNSTABLE);
    for (unsigned boot = 0U; boot < 64U; ++boot) {
        unsigned first = look();
        TEST_ASSERT_EQUAL_UINT(first, look());
        TEST_ASSERT_EQUAL_UINT(first, look());
        seen[first]++;
        wflash_fake_power_cycle();
    }
    for (unsigned i = 0U; i < 4U; ++i) {
        TEST_ASSERT_TRUE(seen[i] > 0U);
    }
}

void test_the_same_seed_gives_the_same_looks(void)
{
    unsigned run[2][16];
    for (unsigned r = 0U; r < 2U; ++r) {
        wflash_fake_reset();
        wflash_fake_set_seed(42U);
        tear_second_word(WF_TORN_UNSTABLE);
        for (unsigned boot = 0U; boot < 16U; ++boot) {
            run[r][boot] = look();
            wflash_fake_power_cycle();
        }
    }
    TEST_ASSERT_EQUAL_UINT_ARRAY(run[0], run[1], 16U);
}

void test_an_erase_makes_a_torn_word_stable_again(void)
{
    uint8_t got[8];
    tear_second_word(WF_TORN_UNSTABLE);
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.erase_sector(A));
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(A, OLD, sizeof OLD));
    for (unsigned boot = 0U; boot < 8U; ++boot) {
        wflash_fake_power_cycle();
        TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(A, got, sizeof got));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(OLD, got, sizeof got);
    }
}

void test_there_is_room_for_two_real_banks(void)
{
    TEST_ASSERT_TRUE((WF_SECTORS * WF_SECTOR_SIZE) >= ((2U * 8192U) + WF_SECTOR_SIZE));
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
    RUN_TEST(test_a_torn_word_can_look_blank);
    RUN_TEST(test_programming_a_torn_word_that_looks_blank_fails_but_is_no_violation);
    RUN_TEST(test_a_torn_word_can_look_complete);
    RUN_TEST(test_a_cut_erase_can_leave_the_old_content_readable);
    RUN_TEST(test_an_unstable_word_changes_only_at_a_start);
    RUN_TEST(test_the_same_seed_gives_the_same_looks);
    RUN_TEST(test_an_erase_makes_a_torn_word_stable_again);
    RUN_TEST(test_there_is_room_for_two_real_banks);
    return UNITY_END();
}
