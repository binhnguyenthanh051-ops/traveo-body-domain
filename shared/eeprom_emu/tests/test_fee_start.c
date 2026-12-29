/*
 * test_fee_start.c — host tests for fee.h and the start in FEE_READ_ONLY mode
 * (docs/architecture/nvm.md sections 2.2 and 5.3; ADR-0028 D2, D3, D6, D11).
 *
 * Every test builds a flash image on the work-flash fake with fee_format, then starts Fee on a
 * spy that sits between Fee and the fake. The spy counts what Fee asks for; the fake counts what
 * reaches the flash. In every test (assert_clean): no erase, no program, no CPU read, no call
 * outside the area, a read only where a blank check said "not blank", and at most 8 reads and
 * blank checks of at most 32 bytes in one call of fee_main.
 */
#include <stdint.h>
#include <string.h>

#include "unity.h"
#include "fee.h"
#include "fee_format.h"
#include "wflash_fake.h"

#define BSIZE   0x2000U
#define BANK0   WF_BASE
#define BANK1   (WF_BASE + BSIZE)
#define SPARE   (WF_BASE + (2U * BSIZE))     /* the 1 KB nobody may touch */
#define ENTRY0  48U                          /* the first entry, after the 12-word header */
#define ENTRY_BYTES 24U

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    unsigned blank_calls;
    unsigned read_calls;
    unsigned write_calls;
    unsigned erase_calls;
    unsigned cpu_read_calls;
    unsigned main_ops;          /* reads and blank checks since begin_call() */
    uint32_t max_len;           /* longest read or blank check, over the test */
    unsigned unchecked_reads;   /* a read not covered by the last blank check that said "not blank" */
    uint32_t bk_addr;
    size_t   bk_len;
    int      bk_result;
    uint32_t read_addrs[4096];
    unsigned read_count;
    uint32_t max_read_end;      /* highest address+length of any read */
} spy_t;

static spy_t    g_spy;
static unsigned g_base_steps;
static unsigned g_base_calls;

static int spy_blank(uint32_t addr, size_t len)
{
    int r = g_wflash_fake.blank_check(addr, len);
    g_spy.blank_calls++;
    g_spy.main_ops++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    g_spy.bk_addr = addr;
    g_spy.bk_len = len;
    g_spy.bk_result = r;
    return r;
}

static int spy_read_checked(uint32_t addr, uint8_t *dst, size_t len)
{
    g_spy.read_calls++;
    g_spy.main_ops++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    if (!((g_spy.bk_result == 0) && (addr >= g_spy.bk_addr) &&
          ((addr + len) <= (g_spy.bk_addr + g_spy.bk_len)))) {
        g_spy.unchecked_reads++;
    }
    if (g_spy.read_count < 4096U) { g_spy.read_addrs[g_spy.read_count++] = addr; }
    if ((addr + len) > g_spy.max_read_end) { g_spy.max_read_end = (uint32_t)(addr + len); }
    return g_wflash_fake.read_checked(addr, dst, len);
}

static int spy_write(uint32_t addr, const uint8_t *src, size_t len)
{
    g_spy.write_calls++;
    return g_wflash_fake.write(addr, src, len);
}

static int spy_erase(uint32_t addr)
{
    g_spy.erase_calls++;
    return g_wflash_fake.erase_sector(addr);
}

static int spy_cpu_read(uint32_t addr, uint8_t *dst, size_t len)
{
    g_spy.cpu_read_calls++;
    return g_wflash_fake.read(addr, dst, len);
}

static const hal_flash_if_t g_spy_if = {
    .read = spy_cpu_read,
    .write = spy_write,
    .erase_sector = spy_erase,
    .erase_range = NULL,
    .sector_size = WF_SECTOR_SIZE,
    .program_row_size = 4U,
    .blank_check = spy_blank,
    .read_checked = spy_read_checked,
};

static const fee_area_t g_area = { { BANK0, BANK1 }, BSIZE };

/* After the image is built: from here on, every call is Fee's. */
static void begin(void)
{
    memset(&g_spy, 0, sizeof g_spy);
    g_base_steps = wflash_fake_steps();
    g_base_calls = wflash_fake_calls();
}

static bool spy_read_at(uint32_t addr)
{
    unsigned i;
    for (i = 0U; i < g_spy.read_count; i++) {
        if (g_spy.read_addrs[i] == addr) { return true; }
    }
    return false;
}

/* ARC-NVM-003, 011, 013, 020: what Fee did to the flash in this test. */
static void assert_clean(void)
{
    unsigned s;
    TEST_ASSERT_EQUAL_UINT(g_base_steps, wflash_fake_steps());        /* no erase, no program */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_out_of_range());
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_TRUE(g_spy.max_len <= 32U);
    TEST_ASSERT_EQUAL_UINT(g_base_calls + g_spy.blank_calls + g_spy.read_calls, wflash_fake_calls());
    for (s = 0U; s < WF_SECTORS; s++) {
        TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_erase_count(WF_BASE + (s * WF_SECTOR_SIZE)));
    }
    for (s = 0U; s < 8U; s++) {                                       /* the spare 1 KB */
        TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_sector_calls(SPARE + (s * WF_SECTOR_SIZE)));
    }
}

/* ---- building flash images (with fee_format, straight into the fake) ---- */

static void put_bytes(uint32_t addr, const uint8_t *bytes, uint32_t len)
{
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.write(addr, bytes, len));
}

static void put_word(uint32_t addr, uint32_t w)
{
    uint8_t b[4];
    b[0] = (uint8_t)w;
    b[1] = (uint8_t)(w >> 8);
    b[2] = (uint8_t)(w >> 16);
    b[3] = (uint8_t)(w >> 24);
    put_bytes(addr, b, 4U);
}

static void put_words(uint32_t addr, const uint32_t *w, uint32_t n)
{
    uint32_t i;
    for (i = 0U; i < n; i++) { put_word(addr + (4U * i), w[i]); }
}

/* Both copies of the header, then the marks that are not BLANK. */
static void bank_with(uint32_t addr, uint32_t number, uint32_t size, uint32_t ready, uint32_t active,
                      uint32_t decided)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, size, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
}

/* A bank that is active in the full sense: ACTIVE and DECIDED yes. */
static void active_bank(uint32_t addr, uint32_t number)
{
    bank_with(addr, number, BSIZE, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
}

/* A complete entry of kind DATA: words 0 to 3, the data (padded), VALID, DECIDED. */
static void add_data_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                           uint16_t len, uint16_t place)
{
    uint32_t w[4];
    uint8_t padded[8] = { 0U };
    fee_entry_t e;
    uint32_t slot = bank + ENTRY0 + (index * ENTRY_BYTES);
    e.block_id = id; e.version = version; e.kind = FEE_KIND_DATA; e.length = len; e.place = place;
    e.data_crc = 0U;
    TEST_ASSERT_TRUE(len <= 8U);
    memcpy(padded, data, len);
    TEST_ASSERT_TRUE(fee_entry_build(&e, data, w));
    put_words(slot, w, 4U);
    put_bytes(bank + place, padded, fee_padded_length(len));
    put_word(slot + 16U, fee_valid_word(id));
    put_word(slot + 20U, FEE_DECIDED_YES);
}

static void add_lost_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version)
{
    uint32_t w[4];
    fee_entry_t e;
    uint32_t slot = bank + ENTRY0 + (index * ENTRY_BYTES);
    e.block_id = id; e.version = version; e.kind = FEE_KIND_LOST; e.length = 0U; e.place = 0U;
    e.data_crc = 0U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, NULL, w));
    put_words(slot, w, 4U);
    put_word(slot + 16U, fee_valid_word(id));
    put_word(slot + 20U, FEE_DECIDED_YES);
}

/* A header with a good CRC and another format word, both copies. */
static void other_format_header(uint32_t addr)
{
    uint32_t w[8];
    uint8_t b[12];
    uint32_t i;
    TEST_ASSERT_TRUE(fee_header_build(1U, BSIZE, w));
    w[0] = 0x46454532U;                             /* "FEE2": a newer format */
    for (i = 0U; i < 3U; i++) {
        b[(4U * i)]      = (uint8_t)w[i];
        b[(4U * i) + 1U] = (uint8_t)(w[i] >> 8);
        b[(4U * i) + 2U] = (uint8_t)(w[i] >> 16);
        b[(4U * i) + 3U] = (uint8_t)(w[i] >> 24);
    }
    w[3] = fee_crc32(b, 12U);
    for (i = 0U; i < 4U; i++) { w[4U + i] = w[i]; }
    put_words(addr, w, 8U);
}

/* ---- running the start ---- */

static void run_start(fee_t *f)
{
    unsigned n = 0U;
    while (fee_state(f) == FEE_STARTING) {
        g_spy.main_ops = 0U;
        fee_main(f);
        TEST_ASSERT_TRUE(g_spy.main_ops <= 8U);                       /* ARC-NVM-011 */
        n++;
        TEST_ASSERT_TRUE(n < 20000U);
    }
}

static void start_with(fee_t *f, fee_mode_t mode)
{
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(f, &g_area, &g_spy_if, mode));
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(f));
    run_start(f);
}

static void expect_all_refused(fee_t *f)
{
    uint8_t buf[8];
    const uint8_t src[4] = { 1U, 2U, 3U, 4U };
    fee_state_t s = fee_state(f);
    unsigned calls = wflash_fake_calls();
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_FALSE(fee_read(f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_FALSE(fee_write(f, 3U, 1U, src, 4U));
    TEST_ASSERT_FALSE(fee_invalidate(f, 3U));
    TEST_ASSERT_FALSE(fee_clear(f));
    TEST_ASSERT_EQUAL_INT(s, fee_state(f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(f));
    TEST_ASSERT_EQUAL_UINT(calls, wflash_fake_calls());
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[7]);
}

void setUp(void)
{
    wflash_fake_reset();
    begin();
}

void tearDown(void) {}

/* ================= fee_init refuses a configuration that can't work (ARC-NVM-003) ================= */

static void expect_init_refused(const fee_area_t *area, const hal_flash_if_t *flash, fee_init_t why)
{
    fee_t f;
    TEST_ASSERT_EQUAL_INT(why, fee_init(&f, area, flash, FEE_READ_ONLY));
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_calls());                  /* before any flash access */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.blank_calls + g_spy.read_calls + g_spy.write_calls + g_spy.erase_calls);
}

/* @test ARC-NVM-003 : no area */
void test_init_refuses_no_area(void)
{
    expect_init_refused(NULL, &g_spy_if, FEE_INIT_NO_AREA);
}

/* @test ARC-NVM-003 : no flash interface */
void test_init_refuses_no_flash_interface(void)
{
    expect_init_refused(&g_area, NULL, FEE_INIT_NO_FLASH);
}

/* @test ARC-NVM-003 : the flash interface has no erase_sector */
void test_init_refuses_missing_erase_sector(void)
{
    hal_flash_if_t fl = g_spy_if;
    fl.erase_sector = NULL;
    expect_init_refused(&g_area, &fl, FEE_INIT_FLASH_INCOMPLETE);
}

/* @test ARC-NVM-003 : the flash interface has no write */
void test_init_refuses_missing_write(void)
{
    hal_flash_if_t fl = g_spy_if;
    fl.write = NULL;
    expect_init_refused(&g_area, &fl, FEE_INIT_FLASH_INCOMPLETE);
}

/* @test ARC-NVM-003 : the flash interface has no blank_check */
void test_init_refuses_missing_blank_check(void)
{
    hal_flash_if_t fl = g_spy_if;
    fl.blank_check = NULL;
    expect_init_refused(&g_area, &fl, FEE_INIT_FLASH_INCOMPLETE);
}

/* @test ARC-NVM-003 : the flash interface has no read_checked */
void test_init_refuses_missing_read_checked(void)
{
    hal_flash_if_t fl = g_spy_if;
    fl.read_checked = NULL;
    expect_init_refused(&g_area, &fl, FEE_INIT_FLASH_INCOMPLETE);
}

/* @test ARC-NVM-003 : banks that overlap (one starts inside the other) */
void test_init_refuses_overlapping_banks(void)
{
    const fee_area_t area = { { BANK0, BANK0 + 0x1000U }, BSIZE };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_OVERLAP);
}

/* @test ARC-NVM-003 : both banks at the same address overlap */
void test_init_refuses_banks_at_the_same_address(void)
{
    const fee_area_t area = { { BANK0, BANK0 }, BSIZE };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_OVERLAP);
}

/* @test ARC-NVM-003 : the order of the banks does not hide an overlap */
void test_init_refuses_overlap_whichever_bank_is_first(void)
{
    const fee_area_t area = { { BANK0 + 0x1000U, BANK0 }, BSIZE };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_OVERLAP);
}

/* @test ARC-NVM-003 : a bank that does not start on a sector */
void test_init_refuses_unaligned_bank(void)
{
    const fee_area_t area = { { BANK0, BANK1 + 64U }, BSIZE };       /* 64 is half a sector */
    expect_init_refused(&area, &g_spy_if, FEE_INIT_UNALIGNED);
}

/* @test ARC-NVM-003 : the first bank is the one that is not aligned */
void test_init_refuses_unaligned_first_bank(void)
{
    const fee_area_t area = { { BANK0 + 4U, BANK1 }, BSIZE };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_UNALIGNED);
}

/* @test ARC-NVM-003 : a bank size that is not a multiple of the sector size */
void test_init_refuses_size_not_a_sector_multiple(void)
{
    const fee_area_t area = { { BANK0, BANK1 }, BSIZE + 64U };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_BAD_SIZE);
}

/* @test ARC-NVM-003 : a bank size of 0 */
void test_init_refuses_size_zero(void)
{
    const fee_area_t area = { { BANK0, BANK1 }, 0U };
    expect_init_refused(&area, &g_spy_if, FEE_INIT_BAD_SIZE);
}

/* @test ARC-NVM-003 : a bank size above 64 KB, because the place of the data has 16 bits */
void test_init_refuses_size_above_64k(void)
{
    const fee_area_t area = { { BANK0, BANK0 + 0x20000U }, 0x10080U };   /* a sector multiple, 64 KB + 128 */
    expect_init_refused(&area, &g_spy_if, FEE_INIT_BAD_SIZE);
}

/* @test ARC-NVM-003 : exactly 64 KB is allowed, and init itself touches no flash */
void test_init_accepts_64k_and_touches_no_flash(void)
{
    fee_t f;
    const fee_area_t area = { { BANK0, BANK0 + 0x10000U }, 0x10000U };
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &area, &g_spy_if, FEE_READ_ONLY));
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_calls());
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
}

/* @test ARC-NVM-003 : the same good configuration is accepted, and in the first call nothing else is */
void test_init_accepts_the_good_area(void)
{
    fee_t f;
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_ONLY));
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_calls());
    assert_clean();
}

/* ================= which bank is active (ARC-NVM-060) ================= */

/* @test ARC-NVM-060 : the active bank with the higher number is used: bank 1 */
void test_higher_number_in_bank1_wins(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    active_bank(BANK1, 9U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(9U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-060 : the active bank with the higher number is used: bank 0 */
void test_higher_number_in_bank0_wins(void)
{
    fee_t f;
    active_bank(BANK0, 9U);
    active_bank(BANK1, 5U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(9U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-060 : a bank with the higher number that is not active (no ACTIVE, no yes) loses */
void test_higher_number_that_is_not_active_loses(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    bank_with(BANK1, 9U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);    /* ready for a switch, not active */
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(5U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-060 : an ACTIVE that can't be read does not make the bank active */
void test_unreadable_active_mark_is_not_active(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    active_bank(BANK1, 9U);
    wflash_fake_decay_word(BANK1 + 36U);                              /* ACTIVE goes bad */
    wflash_fake_decay_word(BANK1 + 40U);                              /* and the yes in DECIDED too */
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-060 : a yes in DECIDED is enough, without ACTIVE */
void test_decided_yes_without_active_is_active(void)
{
    fee_t f;
    bank_with(BANK0, 4U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_YES);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(4U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-060 : ACTIVE is enough, without DECIDED */
void test_active_without_decided_is_active(void)
{
    fee_t f;
    bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-060 : a no in DECIDED means not active, also with ACTIVE good */
void test_decided_no_is_not_active(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    bank_with(BANK1, 9U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_DECIDED_NO);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-060 : one copy of the header is enough */
void test_one_good_header_copy_is_enough(void)
{
    fee_t f;
    active_bank(BANK1, 6U);
    wflash_fake_decay_word(BANK1 + 4U);                               /* a word of the first copy */
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(6U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-060 : a header that names another bank size is no header of this area */
void test_header_with_another_bank_size_is_not_valid(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    bank_with(BANK1, 9U, 0x1000U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-060 : two active banks with the same number can't be told apart: BROKEN */
void test_equal_numbers_are_broken(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    active_bank(BANK1, 5U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    assert_clean();
}

/* ================= bank numbers (ARC-NVM-063) ================= */

/* @test ARC-NVM-063 : bank number 1 is the first one */
void test_bank_number_1_is_used(void)
{
    fee_t f;
    active_bank(BANK0, 1U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-063 : bank number 0xFFFFFFFE is the last one */
void test_bank_number_fffffffe_is_used(void)
{
    fee_t f;
    active_bank(BANK1, 0xFFFFFFFEU);
    active_bank(BANK0, 0xFFFFFFFDU);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-063 : bank number 0 makes the header invalid, so the other bank is used */
void test_bank_number_0_is_invalid(void)
{
    fee_t f;
    active_bank(BANK0, 0U);
    active_bank(BANK1, 2U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-063 : bank number 0xFFFFFFFF makes the header invalid, though it is the highest */
void test_bank_number_ffffffff_is_invalid(void)
{
    fee_t f;
    active_bank(BANK0, 1U);
    active_bank(BANK1, 0xFFFFFFFFU);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    assert_clean();
}

/* @test ARC-NVM-063 : with bank number 0 as the only header, no bank is active, and with no entry there is no data */
/* @test ARC-NVM-061 : the marks alone (ARC-NVM-061, changed 2026-12-28) are no trace of data any more */
void test_only_header_with_number_0_is_no_data(void)
{
    fee_t f;
    active_bank(BANK0, 0U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-063 : with bank number 0 and a good entry there may be data: BROKEN */
/* @test ARC-NVM-061 : an entry is the trace of data */
void test_header_with_number_0_and_an_entry_is_broken(void)
{
    fee_t f;
    const uint8_t d[5] = { 1U, 2U, 3U, 4U, 5U };
    active_bank(BANK0, 0U);
    add_data_entry(BANK0, 0U, 3U, 2U, d, 5U, 0x1FF8U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    assert_clean();
}

/* ================= another format: BROKEN (ARC-NVM-062) ================= */

/* @test ARC-NVM-062 : a good CRC and another format in bank 0, bank 1 empty */
void test_other_format_in_bank0_is_broken(void)
{
    fee_t f;
    other_format_header(BANK0);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    assert_clean();
}

/* @test ARC-NVM-062 : a good CRC and another format in bank 1, bank 0 empty */
void test_other_format_in_bank1_is_broken(void)
{
    fee_t f;
    other_format_header(BANK1);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    assert_clean();
}

/* @test ARC-NVM-062 : also when the other bank is active, and has the higher number */
void test_other_format_is_broken_when_the_other_bank_is_active(void)
{
    fee_t f;
    active_bank(BANK0, 50U);
    other_format_header(BANK1);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    assert_clean();
}

/* @test ARC-NVM-062 : the same with the banks the other way round */
void test_other_format_in_bank0_is_broken_when_bank1_is_active(void)
{
    fee_t f;
    other_format_header(BANK0);
    active_bank(BANK1, 50U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    assert_clean();
}

/* @test ARC-NVM-062 : a header with a bad CRC is not "another format": it is just damaged */
void test_damaged_header_is_not_another_format(void)
{
    fee_t f;
    active_bank(BANK0, 5U);
    bank_with(BANK1, 9U, BSIZE, FEE_BLANK, FEE_BLANK, FEE_BLANK);
    wflash_fake_decay_word(BANK1 + 8U);                               /* a word of the first copy */
    wflash_fake_decay_word(BANK1 + 24U);                              /* and one of the second */
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    assert_clean();
}

/* ================= no active bank (ARC-NVM-061) ================= */

/* @test ARC-NVM-061 : a new chip: nothing in either bank, the state is IDLE, and nothing is formatted */
void test_new_chip_is_idle_without_data(void)
{
    fee_t f;
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-061 : headers that are READY but have no ACTIVE and no yes are not a trace */
void test_ready_banks_without_marks_are_a_new_chip(void)
{
    fee_t f;
    bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
    bank_with(BANK1, 2U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-061 : two banks with marks but none active and no entry: no data, whatever the marks hold */
void test_two_banks_with_marks_and_none_active_have_no_data(void)
{
    fee_t f;
    bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
    bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_YES);
    wflash_fake_decay_word(BANK0 + 12U);                              /* both copies of bank 0 ... */
    wflash_fake_decay_word(BANK0 + 28U);                              /* ... have a bad word */
    wflash_fake_decay_word(BANK1 + 12U);
    wflash_fake_decay_word(BANK1 + 28U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-061 : an ACTIVE that is written but can't be read is no trace of data without an entry */
void test_unreadable_active_mark_is_no_trace(void)
{
    fee_t f;
    bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
    wflash_fake_decay_word(BANK0 + 36U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-061 : a yes in DECIDED with no header at all is no trace without an entry */
void test_yes_without_header_is_no_trace(void)
{
    fee_t f;
    put_word(BANK1 + 40U, FEE_DECIDED_YES);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-061 : two banks with entries but no active bank: BROKEN, nothing erased */
void test_two_banks_with_entries_and_none_active_are_broken(void)
{
    fee_t f;
    const uint8_t d[5] = { 1U, 2U, 3U, 4U, 5U };
    bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
    bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
    add_data_entry(BANK0, 0U, 3U, 2U, d, 5U, 0x1FF8U);
    add_data_entry(BANK1, 0U, 4U, 1U, d, 5U, 0x1FF8U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    assert_clean();
}

/* ================= the state, and requests (ARC-NVM-060, 062) ================= */

/* @test ARC-NVM-060 : STARTING until the entries are read, then IDLE */
void test_starting_until_the_entries_are_read(void)
{
    fee_t f;
    const uint8_t d3[5] = { 1U, 2U, 3U, 4U, 5U };
    const uint8_t d9[8] = { 9U, 9U, 9U, 9U, 9U, 9U, 9U, 9U };
    active_bank(BANK0, 3U);
    add_data_entry(BANK0, 0U, 3U, 2U, d3, 5U, 0x1FF8U);
    add_lost_entry(BANK0, 1U, 4U, 1U);
    add_data_entry(BANK0, 2U, 60000U, 1U, d9, 8U, 0x1FF0U);          /* an ID nobody knows */
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_ONLY));
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
    g_spy.main_ops = 0U;
    fee_main(&f);
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));               /* one call is not enough */
    TEST_ASSERT_FALSE(spy_read_at(BANK0 + ENTRY0 + (2U * ENTRY_BYTES)));
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(spy_read_at(BANK0 + ENTRY0));                    /* every entry was read ... */
    TEST_ASSERT_TRUE(spy_read_at(BANK0 + ENTRY0 + ENTRY_BYTES));
    TEST_ASSERT_TRUE(spy_read_at(BANK0 + ENTRY0 + (2U * ENTRY_BYTES)));
    TEST_ASSERT_TRUE(g_spy.max_read_end <= (BANK0 + ENTRY0 + (3U * ENTRY_BYTES)));   /* ... and only them */
    assert_clean();
}

/* @test ARC-NVM-060 : an entry that can't be read does not hide those after it */
void test_a_damaged_entry_does_not_hide_the_next(void)
{
    fee_t f;
    const uint8_t d3[5] = { 1U, 2U, 3U, 4U, 5U };
    active_bank(BANK0, 3U);
    add_data_entry(BANK0, 0U, 3U, 2U, d3, 5U, 0x1FF8U);
    add_lost_entry(BANK0, 1U, 4U, 1U);
    wflash_fake_decay_word(BANK0 + ENTRY0 + 4U);                      /* word 1 of the first entry */
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(spy_read_at(BANK0 + ENTRY0 + ENTRY_BYTES));
    assert_clean();
}

/* @test ARC-NVM-060 : an active bank in the other place is walked as well */
void test_entries_of_bank1_are_walked(void)
{
    fee_t f;
    active_bank(BANK0, 2U);
    active_bank(BANK1, 3U);
    add_lost_entry(BANK1, 0U, 4U, 1U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(spy_read_at(BANK1 + ENTRY0));
    TEST_ASSERT_FALSE(spy_read_at(BANK0 + ENTRY0));                   /* the other bank is not walked */
    assert_clean();
}

/* @test ARC-NVM-060 : a request while the start is running is refused and changes nothing */
void test_requests_are_refused_while_starting(void)
{
    fee_t f;
    active_bank(BANK0, 3U);
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_ONLY));
    expect_all_refused(&f);                                           /* right after fee_init */
    g_spy.main_ops = 0U;
    fee_main(&f);
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
    expect_all_refused(&f);                                           /* in the middle of it */
    run_start(&f);
    assert_clean();
}

/* @test ARC-NVM-013 : in IDLE a save, an invalidation and a clear are refused: nothing can program
 * (the read is accepted from this step on: test_fee_read.c) */
void test_requests_are_refused_in_idle(void)
{
    fee_t f;
    const uint8_t src[4] = { 1U, 2U, 3U, 4U };
    active_bank(BANK0, 3U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_FALSE(fee_write(&f, 3U, 1U, src, 4U));
    TEST_ASSERT_FALSE(fee_invalidate(&f, 3U));
    TEST_ASSERT_FALSE(fee_clear(&f));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    assert_clean();
}

/* @test ARC-NVM-062 : in BROKEN every request is refused, and fee_main touches nothing */
void test_requests_are_refused_in_broken_and_main_is_quiet(void)
{
    fee_t f;
    unsigned calls;
    other_format_header(BANK0);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    expect_all_refused(&f);
    calls = wflash_fake_calls();
    fee_main(&f);
    fee_main(&f);
    TEST_ASSERT_EQUAL_UINT(calls, wflash_fake_calls());
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    assert_clean();
}

/* @test ARC-NVM-011 : once the start is over, fee_main makes no more flash calls */
void test_main_is_quiet_after_the_start(void)
{
    fee_t f;
    unsigned calls;
    active_bank(BANK0, 3U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    calls = wflash_fake_calls();
    fee_main(&f);
    fee_main(&f);
    TEST_ASSERT_EQUAL_UINT(calls, wflash_fake_calls());
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    assert_clean();
}

/* @test ARC-NVM-011 : every call of fee_main ends within 8 reads and blank checks of 32 bytes at most
 * (the longest thing the start asks for is a copy of the header, and the walk of a full bank) */
void test_each_main_call_is_small_with_a_full_bank(void)
{
    fee_t f;
    const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    uint32_t i;
    active_bank(BANK0, 3U);
    for (i = 0U; i < 40U; i++) {
        add_data_entry(BANK0, i, (uint16_t)(i + 1U), 1U, d, 8U, (uint16_t)(0x2000U - (8U * (i + 1U))));
    }
    begin();
    start_with(&f, FEE_READ_ONLY);                                    /* run_start checks every call */
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(spy_read_at(BANK0 + ENTRY0 + (39U * ENTRY_BYTES)));
    assert_clean();
}

/* ================= read-only never changes the flash (ARC-NVM-013, 072) ================= */

/* @test ARC-NVM-072 : nothing is decided or programmed: a blank DECIDED stays blank */
void test_read_only_start_decides_nothing(void)
{
    fee_t f;
    const uint8_t d3[5] = { 1U, 2U, 3U, 4U, 5U };
    uint8_t w[4];
    bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);   /* ACTIVE, but DECIDED not yet written */
    add_data_entry(BANK0, 0U, 3U, 2U, d3, 5U, 0x1FF8U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* the marks as they read now */
    assert_clean();
    /* the look from outside, after the counters were checked: DECIDED is still blank */
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(BANK0 + 40U, 4U));
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(BANK0 + 36U, w, 4U));
    TEST_ASSERT_EQUAL_HEX8(0x71U, w[0]);
}

/* @test ARC-NVM-072 : the marks count as they read at this start: ACTIVE torn, DECIDED yes still decides */
void test_marks_count_as_they_read_now(void)
{
    fee_t f;
    active_bank(BANK0, 3U);
    wflash_fake_decay_word(BANK0 + 36U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    assert_clean();
}

/* @test ARC-NVM-013 : whatever it finds, read-only erases and programs nothing, also in unstable flash */
void test_read_only_never_changes_flash_whatever_it_finds(void)
{
    fee_t f;
    uint32_t seed;
    for (seed = 1U; seed <= 5U; seed++) {
        const uint8_t d3[5] = { 1U, 2U, 3U, 4U, 5U };
        wflash_fake_reset();
        wflash_fake_set_torn_mode(WF_TORN_UNSTABLE);
        wflash_fake_set_seed(seed);
        active_bank(BANK0, 3U);
        add_data_entry(BANK0, 0U, 3U, 2U, d3, 5U, 0x1FF8U);
        add_lost_entry(BANK0, 1U, 4U, 1U);
        bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
        wflash_fake_decay_word(BANK0 + 36U);
        wflash_fake_decay_word(BANK0 + ENTRY0 + 8U);
        wflash_fake_decay_word(BANK1 + 4U);
        wflash_fake_decay_word(BANK1 + 40U);
        wflash_fake_power_cycle();
        begin();
        start_with(&f, FEE_READ_ONLY);
        TEST_ASSERT_TRUE((fee_state(&f) == FEE_IDLE) || (fee_state(&f) == FEE_BROKEN));
        assert_clean();
    }
}

/* ================= reads only with read_checked, only where not blank (ARC-NVM-020) ================= */

/* @test ARC-NVM-020 : Fee reads only through read_checked, and only after a blank check said "not blank" */
void test_reads_only_where_not_blank(void)
{
    fee_t f;
    const uint8_t d3[5] = { 1U, 2U, 3U, 4U, 5U };
    active_bank(BANK0, 3U);
    add_data_entry(BANK0, 0U, 3U, 2U, d3, 5U, 0x1FF8U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_TRUE(g_spy.blank_calls > 0U);
    TEST_ASSERT_TRUE(g_spy.read_calls > 0U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);                 /* the plain read is never used */
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
    assert_clean();
}

/* @test ARC-NVM-020 : a new chip is read by blank checks alone: no read of erased flash */
void test_blank_flash_is_never_read(void)
{
    fee_t f;
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.read_calls);
    assert_clean();
}

/* ================= the layers (ARC-NVM-001, 002) ================= */

/* @test ARC-NVM-001 : Fee walks blocks of IDs it has never heard of, and means nothing by them */
/* @test ARC-NVM-002 : and it reached the flash only through hal_flash_if_t (the spy is that interface) */
void test_fee_reaches_flash_only_through_the_interface(void)
{
    fee_t f;
    const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    active_bank(BANK1, 8U);
    add_data_entry(BANK1, 0U, 0xFFFEU, 7U, d, 8U, 0x1FF8U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(g_spy.blank_calls + g_spy.read_calls, wflash_fake_calls() - g_base_calls);
    assert_clean();
}

/* ================= the small accessors ================= */

/* @test ARC-NVM-013 : result and info say nothing before a job, and the erase calls are harmless */
void test_result_info_and_erase_permission_before_any_job(void)
{
    fee_t f;
    fee_info_t info;
    active_bank(BANK0, 3U);
    begin();
    start_with(&f, FEE_READ_ONLY);
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    info = fee_info(&f);
    TEST_ASSERT_EQUAL_UINT8(0U, info.version);
    TEST_ASSERT_EQUAL_UINT16(0U, info.length);
    fee_allow_erase(&f, true);
    TEST_ASSERT_FALSE(fee_erase_due(&f));                             /* read-only never switches */
    fee_main(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    assert_clean();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_init_refuses_no_area);
    RUN_TEST(test_init_refuses_no_flash_interface);
    RUN_TEST(test_init_refuses_missing_erase_sector);
    RUN_TEST(test_init_refuses_missing_write);
    RUN_TEST(test_init_refuses_missing_blank_check);
    RUN_TEST(test_init_refuses_missing_read_checked);
    RUN_TEST(test_init_refuses_overlapping_banks);
    RUN_TEST(test_init_refuses_banks_at_the_same_address);
    RUN_TEST(test_init_refuses_overlap_whichever_bank_is_first);
    RUN_TEST(test_init_refuses_unaligned_bank);
    RUN_TEST(test_init_refuses_unaligned_first_bank);
    RUN_TEST(test_init_refuses_size_not_a_sector_multiple);
    RUN_TEST(test_init_refuses_size_zero);
    RUN_TEST(test_init_refuses_size_above_64k);
    RUN_TEST(test_init_accepts_64k_and_touches_no_flash);
    RUN_TEST(test_init_accepts_the_good_area);
    RUN_TEST(test_higher_number_in_bank1_wins);
    RUN_TEST(test_higher_number_in_bank0_wins);
    RUN_TEST(test_higher_number_that_is_not_active_loses);
    RUN_TEST(test_unreadable_active_mark_is_not_active);
    RUN_TEST(test_decided_yes_without_active_is_active);
    RUN_TEST(test_active_without_decided_is_active);
    RUN_TEST(test_decided_no_is_not_active);
    RUN_TEST(test_one_good_header_copy_is_enough);
    RUN_TEST(test_header_with_another_bank_size_is_not_valid);
    RUN_TEST(test_equal_numbers_are_broken);
    RUN_TEST(test_bank_number_1_is_used);
    RUN_TEST(test_bank_number_fffffffe_is_used);
    RUN_TEST(test_bank_number_0_is_invalid);
    RUN_TEST(test_bank_number_ffffffff_is_invalid);
    RUN_TEST(test_only_header_with_number_0_is_no_data);
    RUN_TEST(test_header_with_number_0_and_an_entry_is_broken);
    RUN_TEST(test_other_format_in_bank0_is_broken);
    RUN_TEST(test_other_format_in_bank1_is_broken);
    RUN_TEST(test_other_format_is_broken_when_the_other_bank_is_active);
    RUN_TEST(test_other_format_in_bank0_is_broken_when_bank1_is_active);
    RUN_TEST(test_damaged_header_is_not_another_format);
    RUN_TEST(test_new_chip_is_idle_without_data);
    RUN_TEST(test_ready_banks_without_marks_are_a_new_chip);
    RUN_TEST(test_two_banks_with_marks_and_none_active_have_no_data);
    RUN_TEST(test_unreadable_active_mark_is_no_trace);
    RUN_TEST(test_yes_without_header_is_no_trace);
    RUN_TEST(test_two_banks_with_entries_and_none_active_are_broken);
    RUN_TEST(test_starting_until_the_entries_are_read);
    RUN_TEST(test_a_damaged_entry_does_not_hide_the_next);
    RUN_TEST(test_entries_of_bank1_are_walked);
    RUN_TEST(test_requests_are_refused_while_starting);
    RUN_TEST(test_requests_are_refused_in_idle);
    RUN_TEST(test_requests_are_refused_in_broken_and_main_is_quiet);
    RUN_TEST(test_main_is_quiet_after_the_start);
    RUN_TEST(test_each_main_call_is_small_with_a_full_bank);
    RUN_TEST(test_read_only_start_decides_nothing);
    RUN_TEST(test_marks_count_as_they_read_now);
    RUN_TEST(test_read_only_never_changes_flash_whatever_it_finds);
    RUN_TEST(test_reads_only_where_not_blank);
    RUN_TEST(test_blank_flash_is_never_read);
    RUN_TEST(test_fee_reaches_flash_only_through_the_interface);
    RUN_TEST(test_result_info_and_erase_permission_before_any_job);
    return UNITY_END();
}
