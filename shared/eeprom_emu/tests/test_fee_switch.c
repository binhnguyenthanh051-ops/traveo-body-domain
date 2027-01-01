/*
 * test_fee_switch.c — host tests for the bank switch of Fee (docs/architecture/nvm.md section 5.2;
 * ADR-0028 D5, D6, D8): a save that does not fit, or whose data place is not blank, switches to
 * the other bank; fee_allow_erase and fee_erase_due.
 *
 * Every test works on the work-flash fake, with a spy between Fee and the fake (as in
 * test_fee_write.c). In every test (assert_hygiene): no CPU read, no call outside the area, no
 * reprogrammed word, a read only where a blank check said "not blank", no call in the spare 1 KB.
 * One call of fee_main makes at most one erase or program call, or at most 8 reads and blank checks
 * of at most 32 bytes (main_call).
 *
 * A step that fails with the power on (ARC-NVM-043, 055): the spy can fail the nth program or erase call,
 * every one from the nth on, flip a bit of the nth checked read, or of every one from the nth on in bank 1
 * (the read back of the target). A failed step is tried once more in a clean bank, never a third time.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "unity.h"
#include "fee.h"
#include "fee_format.h"
#include "wflash_fake.h"

#define BSIZE       0x2000U
#define BANK0       WF_BASE
#define BANK1       (WF_BASE + BSIZE)
#define SPARE       (WF_BASE + (2U * BSIZE))     /* the 1 KB nobody may touch */
#define ENTRY0      48U
#define ENTRY_BYTES 24U
#define SECTORS     (BSIZE / WF_SECTOR_SIZE)
#define ID_A        3U
#define ID_B        4U
#define ID_C        7U
#define ID_D        9U
#define ID_E        11U

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    char     op;            /* 'B' blank check, 'R' checked read, 'W' write, 'E' erase */
    uint32_t addr;
    uint32_t len;
    uint32_t word0;         /* of a write: its first word */
} call_t;

#define LOG_MAX 40000U

typedef struct {
    unsigned blank_calls;
    unsigned read_calls;
    unsigned write_calls;
    unsigned erase_calls;
    unsigned cpu_read_calls;
    uint32_t max_len;
    unsigned unchecked_reads;
    uint32_t bk_addr;
    size_t   bk_len;
    int      bk_result;
    unsigned log_n;
    unsigned log_over;
    unsigned fail_blank_at;     /* the nth blank check returns -1; 0 = never */
    unsigned fail_write_at;     /* the nth write returns -1 and programs nothing */
    unsigned bad_read_at;       /* the nth checked read returns data with one bit flipped */
    unsigned fail_write_from;   /* the nth write and every one after it returns -1 and programs nothing */
    unsigned fail_erase_at;     /* the nth erase returns -1 and erases nothing */
    unsigned fail_erase_from;   /* the nth erase and every one after it */
    unsigned bad_read_from;     /* the nth checked read and every one after it, in bank 1, has one bit flipped */
    unsigned erase_steps_end;   /* the fake's step counter when the last erase call returned */
} spy_t;

static spy_t  g_spy;
static call_t g_log[LOG_MAX];

static void log_call(char op, uint32_t addr, size_t len, uint32_t word0)
{
    if (g_spy.log_n < LOG_MAX) {
        g_log[g_spy.log_n].op = op;
        g_log[g_spy.log_n].addr = addr;
        g_log[g_spy.log_n].len = (uint32_t)len;
        g_log[g_spy.log_n].word0 = word0;
        g_spy.log_n++;
    } else {
        g_spy.log_over++;
    }
}

static uint32_t word_of(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int spy_blank(uint32_t addr, size_t len)
{
    int r;
    g_spy.blank_calls++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    if ((g_spy.fail_blank_at != 0U) && (g_spy.blank_calls == g_spy.fail_blank_at)) {
        r = -1;
    } else {
        r = g_wflash_fake.blank_check(addr, len);
    }
    log_call('B', addr, len, 0U);
    g_spy.bk_addr = addr;
    g_spy.bk_len = len;
    g_spy.bk_result = r;
    return r;
}

static int spy_read_checked(uint32_t addr, uint8_t *dst, size_t len)
{
    int r;
    g_spy.read_calls++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    if (!((g_spy.bk_result == 0) && (addr >= g_spy.bk_addr) &&
          ((addr + len) <= (g_spy.bk_addr + g_spy.bk_len)))) {
        g_spy.unchecked_reads++;
    }
    log_call('R', addr, len, 0U);
    r = g_wflash_fake.read_checked(addr, dst, len);
    if ((g_spy.bad_read_at != 0U) && (g_spy.read_calls == g_spy.bad_read_at) && (r == 0)) {
        dst[0] ^= 1U;
    }
    if ((g_spy.bad_read_from != 0U) && (g_spy.read_calls >= g_spy.bad_read_from) && (addr >= BANK1) && (r == 0)) {
        dst[0] ^= 1U;
    }
    return r;
}

static int spy_write(uint32_t addr, const uint8_t *src, size_t len)
{
    g_spy.write_calls++;
    log_call('W', addr, len, word_of(src));
    if (((g_spy.fail_write_at != 0U) && (g_spy.write_calls == g_spy.fail_write_at)) ||
        ((g_spy.fail_write_from != 0U) && (g_spy.write_calls >= g_spy.fail_write_from))) {
        return -1;
    }
    return g_wflash_fake.write(addr, src, len);
}

static int spy_erase(uint32_t addr)
{
    g_spy.erase_calls++;
    log_call('E', addr, WF_SECTOR_SIZE, 0U);
    if (((g_spy.fail_erase_at != 0U) && (g_spy.erase_calls == g_spy.fail_erase_at)) ||
        ((g_spy.fail_erase_from != 0U) && (g_spy.erase_calls >= g_spy.fail_erase_from))) {
        return -1;
    }
    {
        int r = g_wflash_fake.erase_sector(addr);
        g_spy.erase_steps_end = wflash_fake_steps();
        return r;
    }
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

/* From here on, every call is Fee's. The injections are off. */
static void begin(void)
{
    memset(&g_spy, 0, sizeof g_spy);
}

/* ARC-NVM-002, 011, 020: what Fee did to the flash since begin(). */
static void assert_hygiene(void)
{
    unsigned s;
    unsigned i;
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_out_of_range());
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_TRUE(g_spy.max_len <= 32U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.log_over);
    for (s = 0U; s < 8U; s++) {
        TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_sector_calls(SPARE + (s * WF_SECTOR_SIZE)));
    }
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'W') || (g_log[i].op == 'E')) {
            TEST_ASSERT_TRUE((g_log[i].addr >= BANK0) && ((g_log[i].addr + g_log[i].len) <= (BANK0 + (2U * BSIZE))));
        }
    }
}

/* Check what happened so far, and count from zero again. */
static void check_and_begin(void)
{
    assert_hygiene();
    begin();
}

/* ---- flash images, written straight into the fake ---- */

static uint32_t peek(uint32_t addr)
{
    uint8_t b[4];
    uint32_t w = FEE_BLANK;
    if (g_wflash_fake.blank_check(addr, 4U) == 0) {
        TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(addr, b, 4U));
        w = word_of(b);
    }
    return w;
}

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

static void bank_with(uint32_t addr, uint32_t number, uint32_t ready, uint32_t active, uint32_t decided)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, BSIZE, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
    if ((decided == FEE_DECIDED_YES) || (decided == FEE_DECIDED_NO)) {
        put_word(addr + 44U, decided);                                /* SETTLED: the decision once more (ARC-NVM-073) */
    }
}

static uint32_t slot_of(uint32_t bank, uint32_t index)
{
    return bank + ENTRY0 + (index * ENTRY_BYTES);
}

/* A complete entry with at most 8 bytes of data. */
static void add_data_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                           uint16_t len, uint16_t place)
{
    uint32_t w[4];
    uint8_t padded[8] = { 0U };
    fee_entry_t e;
    e.block_id = id; e.version = version; e.kind = FEE_KIND_DATA; e.length = len; e.place = place;
    e.data_crc = 0U;
    TEST_ASSERT_TRUE(len <= 8U);
    memcpy(padded, data, len);
    TEST_ASSERT_TRUE(fee_entry_build(&e, data, w));
    put_words(slot_of(bank, index), w, 4U);
    put_bytes(bank + place, padded, fee_padded_length(len));
    put_word(slot_of(bank, index) + 16U, fee_valid_word(id));
    put_word(slot_of(bank, index) + 20U, FEE_DECIDED_YES);
}

static const uint8_t D8[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };

/* Bank 0 is active, and so full that no save fits: its one entry has its data right behind the entry
 * that comes next. Bank 1 is blank. A save of up to 8 bytes, or an invalidation, needs a switch. */
static void full_bank_0(uint32_t number)
{
    bank_with(BANK0, number, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry(BANK0, 0U, ID_A, 1U, D8, 8U, 112U);
}

static void fill(uint8_t *p, uint32_t n, uint8_t seed)
{
    uint32_t i;
    for (i = 0U; i < n; i++) { p[i] = (uint8_t)(seed + (7U * i) + 1U); }
}

/* ---- running Fee ---- */

static void main_call(fee_t *f)
{
    unsigned progs0 = g_spy.write_calls + g_spy.erase_calls;
    unsigned ops0 = g_spy.blank_calls + g_spy.read_calls;
    unsigned progs;
    unsigned ops;
    fee_main(f);
    progs = (g_spy.write_calls + g_spy.erase_calls) - progs0;
    ops = (g_spy.blank_calls + g_spy.read_calls) - ops0;
    TEST_ASSERT_TRUE(progs <= 1U);
    TEST_ASSERT_TRUE(ops <= 8U);
    TEST_ASSERT_TRUE((progs == 0U) || (ops == 0U));
}

static bool run_start_max(fee_t *f, unsigned max)
{
    unsigned n = 0U;
    while ((fee_state(f) == FEE_STARTING) && (n < max)) {
        main_call(f);
        n++;
    }
    return fee_state(f) != FEE_STARTING;
}

static void run_start(fee_t *f)
{
    TEST_ASSERT_TRUE(run_start_max(f, 40000U));
}

static void run_job(fee_t *f)
{
    unsigned n = 0U;
    while (((fee_state(f) == FEE_BUSY) || (fee_state(f) == FEE_BUSY_INTERNAL)) && (n < 40000U)) {
        main_call(f);
        n++;
    }
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    TEST_ASSERT_TRUE(fee_result(f) != FEE_PENDING);
}

/* Right after fee_init: erases are not allowed, and nobody has said otherwise. */
static void new_fee_default(fee_t *f, fee_mode_t mode)
{
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(f, &g_area, &g_spy_if, mode));
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(f));
}

static void new_fee(fee_t *f, fee_mode_t mode, bool allow)
{
    new_fee_default(f, mode);
    fee_allow_erase(f, allow);
}

static void start_fee(fee_t *f, fee_mode_t mode, bool allow)
{
    new_fee(f, mode, allow);
    run_start(f);
}

static fee_result_t do_save(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t len)
{
    TEST_ASSERT_TRUE(fee_write(f, id, version, src, len));
    TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(f));
    TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(f));
    run_job(f);
    return fee_result(f);
}

static void save_ok(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t len)
{
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(f, id, version, src, len));
}

static fee_result_t do_invalidate(fee_t *f, uint16_t id)
{
    TEST_ASSERT_TRUE(fee_invalidate(f, id));
    run_job(f);
    return fee_result(f);
}

static fee_result_t do_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    TEST_ASSERT_TRUE(fee_read(f, id, dst, size));
    run_job(f);
    return fee_result(f);
}

static void expect_value(fee_t *f, uint16_t id, uint8_t version, const uint8_t *data, uint16_t len)
{
    uint8_t buf[2048];
    fee_info_t info;
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(f, id, buf, (uint16_t)sizeof buf));
    info = fee_info(f);
    TEST_ASSERT_EQUAL_UINT8(version, info.version);
    TEST_ASSERT_EQUAL_UINT16(len, info.length);
    TEST_ASSERT_EQUAL_MEMORY(data, buf, len);
}

static void expect_result(fee_t *f, uint16_t id, fee_result_t want)
{
    uint8_t buf[8];
    TEST_ASSERT_EQUAL_INT(want, do_read(f, id, buf, (uint16_t)sizeof buf));
}

/* The value of an ID that a test saved: the data comes from the version and the ID alone. */
static void value_of(uint16_t id, uint8_t version, uint16_t len, uint8_t *out)
{
    fill(out, len, (uint8_t)((id * 5U) + version));
}

static void expect_saved(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t d[2048];
    value_of(id, version, len, d);
    expect_value(f, id, version, d, len);
}

static void save_saved(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t d[2048];
    value_of(id, version, len, d);
    save_ok(f, id, version, d, len);
}

static void configure_fake(unsigned cfg)
{
    wflash_fake_reset();
    if (cfg < 4U) {
        wflash_fake_set_torn_mode((wf_torn_mode_t)cfg);
    } else {
        wflash_fake_set_torn_mode(WF_TORN_UNSTABLE);
        wflash_fake_set_seed(cfg - 3U);
    }
}

#define CFG_ALL_MODES   28U     /* 4 modes, then the seeds 1 to 24 of the unstable one */

void setUp(void)
{
    wflash_fake_reset();
    begin();
}

void tearDown(void) {}

/* The bank that is not active "is ready" when READY is good and every other word is blank (ARC-NVM-016, 054). */
static bool flash_bank_is_ready(uint32_t bank)
{
    uint8_t b[4];
    bool ok = (g_wflash_fake.blank_check(bank, 32U) == 1) &&
              (g_wflash_fake.blank_check(bank + 36U, BSIZE - 36U) == 1) &&
              (g_wflash_fake.blank_check(bank + 32U, 4U) == 0) &&
              (g_wflash_fake.read_checked(bank + 32U, b, 4U) == 0);
    return ok && (word_of(b) == FEE_READY);
}

/* ======================= a switch keeps what was saved ======================= */

/* Saves IDs 100 .. 100+n-1, then ID 100 again and again until the bank switches. Returns the last version of ID 100. */
static uint8_t fill_until_switch(fee_t *f, unsigned n, unsigned *saves_out)
{
    unsigned i;
    unsigned saves = 0U;
    uint8_t ver = 1U;
    for (i = 0U; i < n; i++) {
        save_saved(f, (uint16_t)(100U + i), (uint8_t)(1U + (i % 5U)), (uint16_t)(1U + ((i * 7U) % 40U)));
    }
    save_saved(f, 100U, ver, 100U);
    while ((g_spy.erase_calls == 0U) && (saves < 300U)) {
        ver++;
        save_saved(f, 100U, ver, 100U);
        saves++;
    }
    *saves_out = saves;
    return ver;
}

/* @test ARC-NVM-050 : after a switch every ID has the same value, version and length, for 1, 10 and 64 IDs */
/* @test ARC-NVM-042 : the save that caused the switch is the newest entry, and the bank switch is what made room */
/* @test ARC-NVM-052 : the old bank is not erased, and the new bank was erased once, sector by sector */
void test_a_switch_keeps_every_value_for_1_10_and_64_ids(void)
{
    static const unsigned counts[3] = { 1U, 10U, 64U };
    unsigned k;
    for (k = 0U; k < 3U; k++) {
        fee_t f;
        unsigned n = counts[k];
        unsigned i;
        unsigned saves = 0U;
        uint8_t ver;
        wflash_fake_reset();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        ver = fill_until_switch(&f, n, &saves);
        TEST_ASSERT_TRUE(saves < 300U);
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
        for (i = 0U; i < SECTORS; i++) {
            TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_erase_count(BANK0 + (i * WF_SECTOR_SIZE)));
            TEST_ASSERT_EQUAL_UINT(1U, wflash_fake_erase_count(BANK1 + (i * WF_SECTOR_SIZE)));
        }
        /* the save that caused it is the newest entry: after one entry for each ID */
        TEST_ASSERT_EQUAL_HEX32(fee_valid_word(100U), peek(slot_of(BANK1, n) + 16U));
        TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK1, n + 1U)));
        expect_saved(&f, 100U, ver, 100U);
        for (i = 1U; i < n; i++) {
            expect_saved(&f, (uint16_t)(100U + i), (uint8_t)(1U + (i % 5U)), (uint16_t)(1U + ((i * 7U) % 40U)));
        }
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        expect_saved(&f, 100U, ver, 100U);
        for (i = 1U; i < n; i++) {
            expect_saved(&f, (uint16_t)(100U + i), (uint8_t)(1U + (i % 5U)), (uint16_t)(1U + ((i * 7U) % 40U)));
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-051 : a lost value is still FEE_LOST after the switch, copied as an entry of kind lost, with its version */
/* @test ARC-NVM-051 : an invalidated ID is still FEE_NO_DATA, and is not copied */
/* @test ARC-NVM-050 : a value whose entry is damaged, but whose VALID names it, is copied as lost too */
void test_a_lost_value_is_still_lost_and_an_invalidated_one_still_no_data(void)
{
    fee_t f;
    uint32_t place_b;
    unsigned i;
    uint8_t ver = 1U;
    unsigned saves = 0U;
    uint8_t d[100];
    wflash_fake_set_torn_mode(WF_TORN_ECC);
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_A, 1U, 5U);
    save_saved(&f, ID_B, 2U, 8U);
    save_saved(&f, ID_C, 3U, 5U);
    save_saved(&f, ID_D, 4U, 12U);
    save_saved(&f, ID_E, 5U, 8U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, ID_C));
    place_b = peek(slot_of(BANK0, 1U) + 4U) & 0xFFFFU;
    wflash_fake_decay_word(BANK0 + place_b);                          /* B: its data is damaged */
    wflash_fake_decay_word(slot_of(BANK0, 4U) + 4U);                  /* E: its entry is damaged */
    expect_result(&f, ID_B, FEE_LOST);
    expect_result(&f, ID_E, FEE_LOST);
    expect_result(&f, ID_C, FEE_NO_DATA);
    begin();
    while ((g_spy.erase_calls == 0U) && (saves < 300U)) {
        ver++;
        value_of(ID_D, ver, 100U, d);
        save_ok(&f, ID_D, ver, d, 100U);
        saves++;
    }
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_saved(&f, ID_A, 1U, 5U);
    expect_result(&f, ID_B, FEE_LOST);
    expect_result(&f, ID_C, FEE_NO_DATA);
    expect_saved(&f, ID_D, ver, 100U);
    expect_result(&f, ID_E, FEE_LOST);
    /* in the new bank: A, B (lost), D, E (lost), then the save of D; the invalidated C has no entry */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FEE_KIND_LOST, peek(slot_of(BANK1, 1U) + 4U) >> 24);
    TEST_ASSERT_EQUAL_UINT32(2U, (peek(slot_of(BANK1, 1U) + 4U) >> 16) & 0xFFU);   /* it keeps its version */
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FEE_KIND_LOST, peek(slot_of(BANK1, 3U) + 4U) >> 24);
    TEST_ASSERT_EQUAL_HEX32(fee_valid_word(ID_D), peek(slot_of(BANK1, 4U) + 16U));
    TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK1, 5U)));
    for (i = 0U; i < 5U; i++) {
        TEST_ASSERT_TRUE(peek(slot_of(BANK1, i) + 16U) != fee_valid_word(ID_C));
    }
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_saved(&f, ID_A, 1U, 5U);
    expect_result(&f, ID_B, FEE_LOST);
    expect_result(&f, ID_C, FEE_NO_DATA);
    expect_saved(&f, ID_D, ver, 100U);
    expect_result(&f, ID_E, FEE_LOST);
    assert_hygiene();
}

/* ======================= a power cut at every step of a switch ======================= */

#define BIG 400U

static unsigned g_k;                /* the version of the save that makes the switch, found once */

/* The version of ID_A at which the bank is full: ID_B, ID_C and ID_A in versions 1.. of BIG bytes. */
static unsigned find_k(void)
{
    fee_t f;
    unsigned v = 0U;
    uint8_t d[BIG];
    wflash_fake_reset();
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_B, 7U, 3U);
    save_saved(&f, ID_C, 3U, 5U);
    while ((g_spy.erase_calls == 0U) && (v < 30U)) {
        v++;
        value_of(ID_A, (uint8_t)v, BIG, d);
        save_ok(&f, ID_A, (uint8_t)v, d, BIG);
    }
    TEST_ASSERT_TRUE(v < 30U);
    return v;
}

static char     g_ctx[96];

/* One cut of the switch at step n. true if the save was not cut at all. */
static bool switch_cut_case(unsigned cfg, unsigned n)
{
    fee_t f;
    uint8_t d[BIG];
    uint8_t buf[2048];
    unsigned before;
    unsigned i;
    unsigned k = g_k;
    fee_result_t r;
    fee_info_t info;
    uint8_t first_ver;
    bool whole;
    (void)snprintf(g_ctx, sizeof g_ctx, "switch: cfg=%u cut n=%u", cfg, n);
    configure_fake(cfg);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    save_saved(&f, ID_B, 7U, 3U);
    save_saved(&f, ID_C, 3U, 5U);
    for (i = 1U; i < k; i++) {
        value_of(ID_A, (uint8_t)i, BIG, d);
        save_ok(&f, ID_A, (uint8_t)i, d, BIG);
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy.erase_calls, g_ctx);
    value_of(ID_A, (uint8_t)k, BIG, d);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    r = do_save(&f, ID_A, (uint8_t)k, d, BIG);
    whole = (wflash_fake_steps() - before) <= n;                       /* the save used up no more than n steps: not cut */
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_read(&f, ID_A, buf, (uint16_t)sizeof buf), g_ctx);
    info = fee_info(&f);
    first_ver = info.version;
    TEST_ASSERT_TRUE_MESSAGE((first_ver == (uint8_t)(k - 1U)) || (first_ver == (uint8_t)k), g_ctx);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(BIG, info.length, g_ctx);
    value_of(ID_A, first_ver, BIG, d);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(d, buf, BIG, g_ctx);              /* whole */
    if (r == FEE_OK) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE((uint8_t)k, first_ver, g_ctx);  /* the new one, whenever FEE_OK was reported */
    }
    expect_saved(&f, ID_B, 7U, 3U);
    expect_saved(&f, ID_C, 3U, 5U);
    /* later starts say the same, and the next save works */
    for (i = 0U; i < 2U; i++) {
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        expect_saved(&f, ID_A, first_ver, BIG);
        expect_saved(&f, ID_B, 7U, 3U);
        expect_saved(&f, ID_C, 3U, 5U);
    }
    check_and_begin();
    /* A cut in the first word of a record (an entry, or the header of the target) leaves that word torn. In the modes where
     * a torn word looks blank, the walk finds a blank entry, or the target looks "ready", and the program call at that place
     * does not take: a failed step with the power on. It is tried once more in a clean bank (ARC-NVM-043, 055), so this
     * save ends with FEE_OK in every mode, at every cut. */
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_B, 9U, (const uint8_t *)"xyz", 3U), g_ctx);
    value_of(ID_A, (uint8_t)(k + 1U), BIG, d);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, (uint8_t)(k + 1U), d, BIG), g_ctx);
    expect_saved(&f, ID_A, (uint8_t)(k + 1U), BIG);
    expect_value(&f, ID_B, 9U, (const uint8_t *)"xyz", 3U);
    expect_saved(&f, ID_C, 3U, 5U);
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-050 : a power cut at every step of a switch, in every mode of the fake: all IDs have their last saved value */
/* @test ARC-NVM-052 : the interrupted save gives the old value or the new one, whole, and the new one whenever FEE_OK was reported */
/* @test ARC-NVM-042 : and the next save works, also when the bank that was the target is dirty */
void test_a_power_cut_at_every_step_of_a_switch_in_every_mode(void)
{
    unsigned cfg;
    g_k = find_k();
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned n = 0U;
        while (!switch_cut_case(cfg, n)) {
            n++;
            TEST_ASSERT_TRUE(n < 2000U);
        }
        TEST_ASSERT_TRUE(n > 60U);                                    /* the erase of 64 sectors, and more, was cut in turn */
    }
}

/* ======================= two power cuts: a save that switches, then the start after it ======================= */

#define SWEEP_LEN 100U                      /* the bytes of ID_A in this sweep: fewer steps than BIG, the same rules */

static unsigned g_sweep_k;                  /* the version of ID_A whose save makes the switch */
static bool     g_sweep_whole;              /* the first cut did not reach the save */

/* The chip before the save that switches: ID_B, ID_C, then ID_A in versions 1 to k-1 of SWEEP_LEN bytes. Fee is started. */
static void sweep_chip(fee_t *f, unsigned cfg, unsigned k)
{
    uint8_t d[SWEEP_LEN];
    unsigned i;
    configure_fake(cfg);
    begin();
    start_fee(f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(f), g_ctx);
    save_saved(f, ID_B, 7U, 3U);
    save_saved(f, ID_C, 3U, 5U);
    for (i = 1U; i < k; i++) {
        value_of(ID_A, (uint8_t)i, SWEEP_LEN, d);
        save_ok(f, ID_A, (uint8_t)i, d, SWEEP_LEN);
    }
}

/* The version of ID_A at which the bank is full. */
static unsigned sweep_find_k(void)
{
    fee_t f;
    unsigned v = 0U;
    uint8_t d[SWEEP_LEN];
    configure_fake(0U);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_B, 7U, 3U);
    save_saved(&f, ID_C, 3U, 5U);
    while ((g_spy.erase_calls == 0U) && (v < 200U)) {
        v++;
        value_of(ID_A, (uint8_t)v, SWEEP_LEN, d);
        save_ok(&f, ID_A, (uint8_t)v, d, SWEEP_LEN);
    }
    TEST_ASSERT_TRUE(v < 200U);
    return v;
}

/* The fake's steps that the switching save needs up to the end of its last erase: the cuts of the sweep start after them,
 * at the first program call that follows the erase. */
static unsigned sweep_steps_to_end_of_erase(unsigned cfg, unsigned k)
{
    fee_t f;
    uint8_t d[SWEEP_LEN];
    unsigned before;
    (void)snprintf(g_ctx, sizeof g_ctx, "sweep: cfg=%u, steps of the erase", cfg);
    sweep_chip(&f, cfg, k);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy.erase_calls, g_ctx);
    value_of(ID_A, (uint8_t)k, SWEEP_LEN, d);
    before = wflash_fake_steps();
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, (uint8_t)k, d, SWEEP_LEN), g_ctx);
    TEST_ASSERT_TRUE_MESSAGE(g_spy.erase_calls >= SECTORS, g_ctx);
    return g_spy.erase_steps_end - before;
}

/* ID_A, the ID of the interrupted save, reads as the old value (version k - 1) or the new one (k), whole. The new one is required if
 * the save was reported as saved. Returns the version. The value of an interrupted save may change once more between the two, when
 * both cuts hit the last two words of its entry and both are unstable: the accepted limit of ADR-0028 D10. It is never a mix. */
static uint8_t sweep_expect_a(fee_t *f, unsigned k, bool saved)
{
    uint8_t d[SWEEP_LEN];
    uint8_t buf[2048];
    fee_info_t info;
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_read(f, ID_A, buf, (uint16_t)sizeof buf), g_ctx);
    info = fee_info(f);
    TEST_ASSERT_TRUE_MESSAGE((info.version == (uint8_t)(k - 1U)) || (info.version == (uint8_t)k), g_ctx);
    if (saved) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE((uint8_t)k, info.version, g_ctx);      /* a value that was reported as saved is never lost */
    }
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(SWEEP_LEN, info.length, g_ctx);
    value_of(ID_A, info.version, SWEEP_LEN, d);
    TEST_ASSERT_EQUAL_MEMORY_MESSAGE(d, buf, SWEEP_LEN, g_ctx);
    return info.version;
}

/* The save that switches is cut at step n; the start after it is cut at step m (0 to 3: the marks it may program);
 * then a start, a save of ID_D (which fits in the bank) with FEE_OK, and five later starts. All of them give ID_D, ID_B and ID_C
 * as saved, and ID_A as the old value or the new one, whole, the same at every start. true if the first cut did not reach the save. */
static bool two_cut_case(unsigned cfg, unsigned k, unsigned n, unsigned m)
{
    fee_t f;
    uint8_t d[SWEEP_LEN];
    fee_result_t r;
    unsigned before;
    unsigned i;
    bool whole;
    sweep_chip(&f, cfg, k);
    (void)snprintf(g_ctx, sizeof g_ctx, "two cuts: cfg=%u cut n=%u, second cut m=%u", cfg, n, m);
    value_of(ID_A, (uint8_t)k, SWEEP_LEN, d);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    r = do_save(&f, ID_A, (uint8_t)k, d, SWEEP_LEN);
    whole = (wflash_fake_steps() - before) <= n;
    wflash_fake_power_cycle();
    wflash_fake_fail_after((int)m);                                   /* the start after it is cut at its mth step */
    new_fee(&f, FEE_READ_WRITE, true);
    run_start(&f);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    (void)sweep_expect_a(&f, k, r == FEE_OK);                         /* the new one, whenever FEE_OK was reported */
    expect_saved(&f, ID_B, 7U, 3U);
    expect_saved(&f, ID_C, 3U, 5U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_D, 4U,
                                                  (const uint8_t *)"abcde", 5U), g_ctx);
    for (i = 0U; i < 5U; i++) {
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        expect_value(&f, ID_D, 4U, (const uint8_t *)"abcde", 5U);
        (void)sweep_expect_a(&f, k, r == FEE_OK);
        expect_saved(&f, ID_B, 7U, 3U);
        expect_saved(&f, ID_C, 3U, 5U);
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-071 : two cuts, the first at every step of a save that switches the bank (from the first program call after the erase), the second at each of the first 4 steps of the start after it: that start ends in IDLE */
/* @test ARC-NVM-073 : with the seeds 1 to 24: a save of another ID is FEE_OK, and five later starts give it and the last saved values of all other IDs */
/* @test ARC-NVM-060 : and the half-written marks of the new bank, ACTIVE, DECIDED and SETTLED, never make the old bank or the new one active in turn */
void test_two_power_cuts_in_a_switch_and_in_the_start_after_it(void)
{
    unsigned seed;
    unsigned runs = 0U;
    g_sweep_k = sweep_find_k();
    for (seed = 1U; seed <= 24U; seed++) {
        unsigned cfg = seed + 3U;                                     /* the unstable mode with this seed (configure_fake) */
        unsigned n = sweep_steps_to_end_of_erase(cfg, g_sweep_k);
        do {
            unsigned m;
            for (m = 0U; m < 4U; m++) {
                g_sweep_whole = two_cut_case(cfg, g_sweep_k, n, m);
                runs++;
            }
            n++;
            TEST_ASSERT_TRUE(n < 4000U);
        } while (!g_sweep_whole);                                     /* ends on a save that was not cut */
    }
    TEST_ASSERT_TRUE(runs > 1000U);
}

/* ======================= the permission ======================= */

/* @test ARC-NVM-014 : the permission is taken away between any two sectors of an erase: FEE_ERASE_NEEDED, nothing is lost */
/* @test ARC-NVM-014 : a later save with the permission works */
void test_the_permission_taken_away_between_two_sectors_ends_with_erase_needed(void)
{
    unsigned k;
    for (k = 1U; k < SECTORS; k++) {
        fee_t f;
        unsigned n = 0U;
        const uint8_t v[5] = { 9U, 8U, 7U, 6U, 5U };
        wflash_fake_reset();
        full_bank_0(1U);
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_TRUE(fee_write(&f, ID_B, 2U, v, 5U));
        while ((g_spy.erase_calls < k) && (n < 5000U)) { main_call(&f); n++; }
        TEST_ASSERT_EQUAL_UINT(k, g_spy.erase_calls);
        fee_allow_erase(&f, false);
        run_job(&f);
        TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, fee_result(&f));
        TEST_ASSERT_EQUAL_UINT(k, g_spy.erase_calls);                 /* none after the permission went */
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        TEST_ASSERT_TRUE(fee_erase_due(&f));
        expect_value(&f, ID_A, 1U, D8, 8U);                           /* nothing is lost */
        expect_result(&f, ID_B, FEE_NO_DATA);
        wflash_fake_power_cycle();                                    /* also after a reset */
        start_fee(&f, FEE_READ_WRITE, false);
        expect_value(&f, ID_A, 1U, D8, 8U);
        fee_allow_erase(&f, true);
        save_ok(&f, ID_B, 2U, v, 5U);                                 /* a later save, with the permission */
        expect_value(&f, ID_B, 2U, v, 5U);
        expect_value(&f, ID_A, 1U, D8, 8U);
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        assert_hygiene();
    }
}

/* @test ARC-NVM-014 : right after fee_init erases are not allowed: the fake counts no erase call, and a save that needs one ends with FEE_ERASE_NEEDED */
/* @test ARC-NVM-014 : all last saved values are read, right after it and after a reset; the same save ends with FEE_OK once erases are allowed */
void test_right_after_init_erases_are_not_allowed(void)
{
    fee_t f;
    const uint8_t v[5] = { 9U, 8U, 7U, 6U, 5U };
    full_bank_0(1U);
    begin();
    new_fee_default(&f, FEE_READ_WRITE);                              /* fee_allow_erase is never called */
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_save(&f, ID_B, 2U, v, 5U));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);                    /* not even a no */
    expect_value(&f, ID_A, 1U, D8, 8U);
    expect_result(&f, ID_B, FEE_NO_DATA);
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_save(&f, ID_B, 2U, v, 5U));   /* and again, with the same result */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    wflash_fake_power_cycle();
    new_fee_default(&f, FEE_READ_WRITE);                              /* after a reset: not allowed again */
    run_start(&f);
    expect_value(&f, ID_A, 1U, D8, 8U);
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_save(&f, ID_B, 2U, v, 5U));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    fee_allow_erase(&f, true);
    save_ok(&f, ID_B, 2U, v, 5U);                                     /* the same save, with the permission */
    expect_value(&f, ID_B, 2U, v, 5U);
    expect_value(&f, ID_A, 1U, D8, 8U);
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    assert_hygiene();
}

/* @test ARC-NVM-014 : a chip that is used without any permission ends in FEE_ERASE_NEEDED once the bank is full, and every last value is read */
void test_saves_without_permission_end_with_erase_needed_when_the_bank_is_full(void)
{
    fee_t f;
    unsigned saves = 0U;
    uint8_t ver = 0U;
    fee_result_t r = FEE_OK;
    new_fee_default(&f, FEE_READ_WRITE);
    run_start(&f);
    save_saved(&f, ID_B, 7U, 3U);
    while ((r == FEE_OK) && (saves < 300U)) {
        uint8_t d[200];
        value_of(ID_A, (uint8_t)(ver + 1U), 200U, d);
        r = do_save(&f, ID_A, (uint8_t)(ver + 1U), d, 200U);
        if (r == FEE_OK) { ver++; saves++; }
    }
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, r);
    TEST_ASSERT_TRUE(saves >= 30U);                                   /* 8 KB hold about 36 saves of 200 bytes */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    expect_saved(&f, ID_A, ver, 200U);
    expect_saved(&f, ID_B, 7U, 3U);
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_allow_erase(&f, true);
    ver++;
    save_saved(&f, ID_A, ver, 200U);
    expect_saved(&f, ID_A, ver, 200U);
    expect_saved(&f, ID_B, 7U, 3U);
    assert_hygiene();
}

/* ======================= fee_erase_due ======================= */

/* The flag and the flash must agree, except while a program call waits for its read back: right after the program
 * call, and after the blank check that comes first in the read back (ARC-NVM-040). The flag may say "ready" only
 * once the read back has passed, and "not ready" as soon as the first word of the target is programmed. */
static bool verify_pending(void)
{
    bool pending = false;
    if (g_spy.log_n >= 1U) {
        pending = (g_log[g_spy.log_n - 1U].op == 'W');
    }
    if ((g_spy.log_n >= 2U) && (g_log[g_spy.log_n - 2U].op == 'W') && (g_log[g_spy.log_n - 1U].op == 'B')) {
        pending = true;
    }
    return pending;
}

static void expect_due_matches_flash(const fee_t *f)
{
    if (!verify_pending()) {
        bool ready = flash_bank_is_ready((f->active_bank == 0) ? BANK1 : BANK0);
        TEST_ASSERT_EQUAL_INT(ready ? 0 : 1, fee_erase_due(f) ? 1 : 0);
    }
}

/* @test ARC-NVM-016 : fee_erase_due is true exactly while the bank that is not active has no good READY or is not blank otherwise */
/* @test ARC-NVM-016 : after every call of fee_main, through erases, header, entries, ACTIVE, and switch after switch */
void test_erase_due_follows_the_flash_of_the_other_bank_at_every_call(void)
{
    unsigned scenario;
    for (scenario = 0U; scenario < 2U; scenario++) {
        fee_t f;
        unsigned i;
        uint8_t ver = 1U;
        unsigned switches = 0U;
        int32_t last_bank;
        wflash_fake_reset();
        begin();
        if (scenario == 1U) {
            put_word(BANK1 + 32U, FEE_READY);                         /* bank 1 is ready from the start */
        }
        new_fee(&f, FEE_READ_WRITE, true);
        run_start(&f);
        TEST_ASSERT_EQUAL_INT(scenario == 1U ? 0 : 1, fee_erase_due(&f) ? 1 : 0);
        expect_due_matches_flash(&f);
        last_bank = f.active_bank;
        for (i = 0U; (i < 250U) && (switches < 3U); i++) {
            uint8_t d[200];
            ver++;
            value_of(ID_A, ver, 200U, d);
            TEST_ASSERT_TRUE(fee_write(&f, ID_A, ver, d, 200U));
            while (fee_state(&f) == FEE_BUSY) {
                main_call(&f);
                expect_due_matches_flash(&f);
            }
            TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
            expect_due_matches_flash(&f);
            if (f.active_bank != last_bank) { switches++; last_bank = f.active_bank; }
        }
        TEST_ASSERT_EQUAL_UINT(3U, switches);
        TEST_ASSERT_TRUE(fee_erase_due(&f));                          /* the old bank is not erased in advance yet */
        assert_hygiene();
    }
}

/* @test ARC-NVM-016 : after the start, true unless READY is good and every other word of the other bank is blank */
/* @test ARC-NVM-054 : the same words decide whether a bank can be the target without an erase */
void test_erase_due_after_the_start_for_images_of_the_other_bank(void)
{
    unsigned which;
    for (which = 0U; which < 14U; which++) {
        fee_t f;
        bool ready = (which == 0U);
        wflash_fake_reset();
        full_bank_0(1U);
        switch (which) {
        case 0U: put_word(BANK1 + 32U, FEE_READY); break;                                       /* ready */
        case 1U: break;                                                                         /* blank: no READY */
        case 2U: put_word(BANK1 + 32U, 0x12345678U); break;                                     /* READY is another word */
        case 3U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 0U, 0x1U); break;           /* a word in the header */
        case 4U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 28U, 0x1U); break;          /* the last word before READY */
        case 5U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 36U, FEE_ACTIVE); break;    /* the word after READY */
        case 6U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 40U, FEE_DECIDED_NO); break;
        case 7U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 44U, 0x1U); break;          /* the unused word */
        case 8U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 48U, 0x1U); break;          /* the first entry */
        case 9U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 0x1000U, 0x1U); break;      /* the middle */
        case 10U: put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + BSIZE - 4U, 0x1U); break;  /* the last word */
        case 11U: put_word(BANK1 + 32U, FEE_READY); wflash_fake_decay_word(BANK1 + 32U); break; /* READY is torn */
        case 12U:
            put_word(BANK1 + 32U, FEE_READY);
            put_word(BANK1 + 0x800U, 0x1U);
            wflash_fake_decay_word(BANK1 + 0x800U);                                             /* a torn word elsewhere */
            break;
        default: bank_with(BANK1, 5U, FEE_READY, FEE_BLANK, FEE_BLANK); break;                  /* a header of an old bank */
        }
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT(ready ? 0 : 1, fee_erase_due(&f) ? 1 : 0);
        expect_due_matches_flash(&f);
        /* a save that needs a switch erases only when it must */
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U));
        TEST_ASSERT_EQUAL_UINT(ready ? 0U : SECTORS, g_spy.erase_calls);
        expect_value(&f, ID_A, 1U, D8, 8U);
        expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-054 : a bank that is not ready is not used without an erase: without the permission the save ends with FEE_ERASE_NEEDED, and nothing is programmed */
void test_a_bank_that_is_not_ready_needs_an_erase_before_it_is_the_target(void)
{
    unsigned which;
    for (which = 0U; which < 6U; which++) {
        fee_t f;
        wflash_fake_reset();
        full_bank_0(1U);
        if (which == 0U) {
            put_word(BANK1 + 32U, FEE_READY);                         /* the one that is ready: no erase, no permission needed */
        } else if (which == 1U) {
            put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 0x1F00U, 0x1U);
        } else if (which == 2U) {
            put_word(BANK1 + 0x1F00U, 0x1U);
        } else if (which == 3U) {
            put_word(BANK1 + 32U, FEE_READY); put_word(BANK1 + 36U, FEE_ACTIVE);
        } else if (which == 4U) {
            put_word(BANK1 + 32U, 0xFFFFFFFEU);
        } else {
            /* nothing: a blank bank is no READY */
        }
        begin();
        start_fee(&f, FEE_READ_WRITE, false);
        TEST_ASSERT_EQUAL_INT(which == 0U ? FEE_OK : FEE_ERASE_NEEDED, do_save(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        if (which != 0U) {
            /* only where the header of the other bank is not valid and a header word other than READY is not blank (which 3: ACTIVE),
             * the start gives its SETTLED a no (ARC-NVM-073); a save programs nothing */
            TEST_ASSERT_EQUAL_UINT((which == 3U) ? 1U : 0U, g_spy.write_calls);
            TEST_ASSERT_TRUE(fee_erase_due(&f));
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        } else {
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        }
        expect_value(&f, ID_A, 1U, D8, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-016 : read-only never has an erase due, and never erases or programs */
void test_read_only_has_no_erase_due_and_never_switches(void)
{
    fee_t f;
    full_bank_0(1U);
    begin();
    start_fee(&f, FEE_READ_ONLY, true);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_FALSE(fee_write(&f, ID_B, 1U, (const uint8_t *)"abcde", 5U));
    TEST_ASSERT_FALSE(fee_invalidate(&f, ID_A));
    expect_value(&f, ID_A, 1U, D8, 8U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    assert_hygiene();
}

/* ======================= the order of a switch ======================= */

static int find_write(uint32_t addr)
{
    unsigned i;
    int found = -1;
    for (i = 0U; (i < g_spy.log_n) && (found < 0); i++) {
        if ((g_log[i].op == 'W') && (g_log[i].addr == addr)) { found = (int)i; }
    }
    return found;
}

/* @test ARC-NVM-052 : ACTIVE is programmed only after every copied entry was read back, and the old bank is neither erased nor programmed before that */
/* @test ARC-NVM-054 : a bank with a good READY and nothing else is the target without an erase */
void test_active_comes_after_every_copied_entry_was_read_back(void)
{
    fee_t f;
    unsigned saves = 0U;
    uint8_t ver = 1U;
    int act;
    int dec;
    unsigned i;
    unsigned valids = 0U;
    unsigned heads = 0U;
    put_word(BANK1 + 32U, FEE_READY);
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_B, 7U, 3U);
    save_saved(&f, ID_C, 3U, 5U);
    save_saved(&f, ID_A, ver, 100U);
    while ((f.active_bank == 0) && (saves < 300U)) {
        begin();                                                      /* the log holds the last save only */
        ver++;
        save_saved(&f, ID_A, ver, 100U);
        saves++;
    }
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    act = find_write(BANK1 + 36U);
    dec = find_write(BANK1 + 40U);
    TEST_ASSERT_TRUE(act > 0);
    TEST_ASSERT_TRUE(dec > act);                                      /* DECIDED yes right after ACTIVE */
    TEST_ASSERT_EQUAL_HEX32(FEE_ACTIVE, g_log[act].word0);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, g_log[dec].word0);
    /* ARC-NVM-073: SETTLED yes comes after DECIDED, and only after DECIDED was read back (a blank check, then a read) */
    {
        int set = find_write(BANK1 + 44U);
        int k;
        bool blank_seen = false;
        bool read_seen = false;
        TEST_ASSERT_TRUE(set > dec);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, g_log[set].word0);
        for (k = dec + 1; k < set; k++) {
            if ((g_log[k].op == 'B') && (g_log[k].addr == (BANK1 + 40U))) { blank_seen = true; }
            if ((g_log[k].op == 'R') && (g_log[k].addr == (BANK1 + 40U))) { read_seen = true; }
            TEST_ASSERT_TRUE(g_log[k].op != 'W');                     /* nothing is programmed between the two */
        }
        TEST_ASSERT_TRUE(blank_seen);
        TEST_ASSERT_TRUE(read_seen);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 44U));
    }
    for (i = 0U; i < (unsigned)act; i++) {
        if ((g_log[i].op == 'W') || (g_log[i].op == 'E')) {
            TEST_ASSERT_TRUE(g_log[i].addr >= BANK1);                 /* the old bank is not programmed or erased before ACTIVE */
            TEST_ASSERT_TRUE(g_log[i].op == 'W');
        }
        if ((g_log[i].op == 'W') && (g_log[i].addr >= (BANK1 + ENTRY0))) {
            uint32_t rel = g_log[i].addr - (BANK1 + ENTRY0);
            if ((rel < (3U * ENTRY_BYTES)) && ((rel % ENTRY_BYTES) == 0U)) { heads++; }
            if ((rel < (3U * ENTRY_BYTES)) && ((rel % ENTRY_BYTES) == 16U)) {
                TEST_ASSERT_EQUAL_UINT32(FEE_VALID_HIGH, g_log[i].word0 >> 16);
                valids++;
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT(3U, heads);                                /* B, C and A were copied ... */
    TEST_ASSERT_EQUAL_UINT(3U, valids);                               /* ... each up to its VALID, before ACTIVE */
    /* every program call before ACTIVE (and ACTIVE itself) is read back before the next one */
    for (i = 0U; i < (unsigned)act; i++) {
        if (g_log[i].op == 'W') {
            unsigned j = i + 1U;
            bool read_back = false;
            while ((j <= (unsigned)act) && (g_log[j].op != 'W')) {
                if (g_log[j].op == 'R') { read_back = true; }
                j++;
            }
            TEST_ASSERT_TRUE(read_back);
        }
    }
    expect_saved(&f, ID_A, ver, 100U);
    expect_saved(&f, ID_B, 7U, 3U);
    expect_saved(&f, ID_C, 3U, 5U);
    assert_hygiene();
    /* @test ARC-NVM-073 : a start after a clean switch programs nothing: every mark is settled */
    for (i = 0U; i < 3U; i++) {
        wflash_fake_power_cycle();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
        expect_saved(&f, ID_A, ver, 100U);
        expect_saved(&f, ID_B, 7U, 3U);
        assert_hygiene();
    }
}

/* ======================= a step that fails in the target bank ======================= */

typedef struct {
    unsigned writes;
    unsigned reads;
    unsigned blanks;
    unsigned erases;
} counts_t;

static unsigned g_cfg;              /* the mode of the fake (configure_fake) the images of this section are built in */
static bool     g_revoke;           /* switch_save_with_fault takes the permission to erase away before the save */
static unsigned g_vflip;           /* the version of ID_A whose save makes the first switch: found once */

/* On a new chip: ID_B, ID_C, then ID_A in versions 1, 2, ... of 100 bytes until the bank switches. */
static unsigned find_vflip(void)
{
    fee_t f;
    unsigned v = 0U;
    wflash_fake_reset();
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_B, 7U, 3U);
    save_saved(&f, ID_C, 3U, 5U);
    while ((f.active_bank == 0) && (v < 100U)) {
        v++;
        save_saved(&f, ID_A, (uint8_t)v, 100U);
    }
    TEST_ASSERT_TRUE(v < 100U);
    return v;
}

/* A chip with bank 0 holding IDs B, C and A in versions 1 .. g_vflip-1: the save of ID_A in version g_vflip needs a
 * switch. `ready`: bank 1 has a good READY, so no erase comes first. */
static void image_for_a_switch(fee_t *f, bool ready)
{
    unsigned v;
    if (g_vflip == 0U) { g_vflip = find_vflip(); }
    configure_fake(g_cfg);
    begin();
    if (ready) { put_word(BANK1 + 32U, FEE_READY); }
    start_fee(f, FEE_READ_WRITE, true);
    save_saved(f, ID_B, 7U, 3U);
    save_saved(f, ID_C, 3U, 5U);
    for (v = 1U; v < g_vflip; v++) {
        save_saved(f, ID_A, (uint8_t)v, 100U);
    }
    TEST_ASSERT_EQUAL_INT32(0, f->active_bank);
}

/* The last version of ID_A that is saved. */
static uint8_t version_of_a(fee_t *f)
{
    uint8_t buf[200];
    fee_info_t info;
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(f, ID_A, buf, (uint16_t)sizeof buf));
    info = fee_info(f);
    return info.version;
}

/* After a failed or ended switch: every ID reads, in the session and after a reset, and the next save works. */
static void expect_consistent(fee_t *f, fee_result_t res, uint8_t old_ver)
{
    uint8_t new_ver = (uint8_t)(old_ver + 1U);
    uint8_t after;
    TEST_ASSERT_TRUE((res == FEE_FAILED) || (res == FEE_ERASE_NEEDED) || (res == FEE_OK));
    if (res != FEE_OK) {
        expect_saved(f, ID_A, old_ver, 100U);                         /* the old value is still the answer */
        if (f->active_bank == 0) {
            /* the switch did not end: the old bank is active, and bank 1 can never become it */
            TEST_ASSERT_TRUE((peek(BANK1 + 36U) != FEE_ACTIVE) || (peek(BANK1 + 40U) == FEE_DECIDED_NO));
        }                                                             /* else the switch ended, and the save in bank 1 failed */
    } else {
        expect_saved(f, ID_A, new_ver, 100U);
    }
    expect_saved(f, ID_B, 7U, 3U);
    expect_saved(f, ID_C, 3U, 5U);
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    after = version_of_a(f);
    TEST_ASSERT_EQUAL_UINT8((res == FEE_OK) ? new_ver : old_ver, after);
    expect_saved(f, ID_B, 7U, 3U);
    expect_saved(f, ID_C, 3U, 5U);
    save_saved(f, ID_B, 9U, 3U);                                      /* the next save works */
    save_saved(f, ID_A, (uint8_t)(after + 1U), 100U);
    expect_saved(f, ID_B, 9U, 3U);
    expect_saved(f, ID_A, (uint8_t)(after + 1U), 100U);
    assert_hygiene();
}

/* Never a third try (ARC-NVM-055): no sector is erased more than twice in one save. */
static void assert_at_most_two_erases_per_sector(void)
{
    unsigned count[2U * SECTORS];
    unsigned i;
    memset(count, 0, sizeof count);
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'E') {
            unsigned s = (g_log[i].addr - BANK0) / WF_SECTOR_SIZE;
            TEST_ASSERT_TRUE(s < (2U * SECTORS));
            count[s]++;
            TEST_ASSERT_TRUE(count[s] <= 2U);
        }
    }
}

/* The save that makes the switch, with one injected fault. Returns its result.
 * kind: 'W' the kth program call fails, 'w' it and every one after it; 'E' the kth erase fails, 'e' it and every one
 * after it; 'R' the kth checked read is wrong, 'r' it and every one after it in bank 1; 'B' the kth blank check fails. */
static fee_result_t switch_save_with_fault(fee_t *f, unsigned *old_ver, char kind, unsigned k, bool ready, counts_t *c)
{
    uint8_t d[100];
    fee_result_t r;
    image_for_a_switch(f, ready);
    *old_ver = version_of_a(f);
    value_of(ID_A, (uint8_t)(*old_ver + 1U), 100U, d);
    if (g_revoke) { fee_allow_erase(f, false); }
    begin();
    if (kind == 'W') { g_spy.fail_write_at = k; }
    if (kind == 'w') { g_spy.fail_write_from = k; }
    if (kind == 'E') { g_spy.fail_erase_at = k; }
    if (kind == 'e') { g_spy.fail_erase_from = k; }
    if (kind == 'B') { g_spy.fail_blank_at = k; }
    if (kind == 'R') { g_spy.bad_read_at = k; }
    if (kind == 'r') { g_spy.bad_read_from = k; }
    r = do_save(f, ID_A, (uint8_t)(*old_ver + 1U), d, 100U);
    if (c != NULL) {
        c->writes = g_spy.write_calls;
        c->reads = g_spy.read_calls;
        c->blanks = g_spy.blank_calls;
        c->erases = g_spy.erase_calls;
    }
    assert_at_most_two_erases_per_sector();
    g_spy.fail_write_at = 0U;
    g_spy.fail_write_from = 0U;
    g_spy.fail_erase_at = 0U;
    g_spy.fail_erase_from = 0U;
    g_spy.fail_blank_at = 0U;
    g_spy.bad_read_at = 0U;
    g_spy.bad_read_from = 0U;
    return r;
}

/* In the log of the save that was just made without a fault: the number (counted from 1, among the program calls)
 * of the write of ACTIVE of bank 1, and the number (among the checked reads) of its read back. */
static void find_active_in_log(unsigned *write_no, unsigned *read_no)
{
    unsigned i;
    unsigned w = 0U;
    unsigned r = 0U;
    *write_no = 0U;
    *read_no = 0U;
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') {
            w++;
            if ((g_log[i].addr == (BANK1 + 36U)) && (g_log[i].word0 == FEE_ACTIVE) && (*write_no == 0U)) { *write_no = w; }
        }
        if (g_log[i].op == 'R') {
            r++;
            if ((g_log[i].addr == (BANK1 + 36U)) && (*read_no == 0U)) { *read_no = r; }
        }
    }
    TEST_ASSERT_TRUE(*write_no > 0U);
    TEST_ASSERT_TRUE(*read_no > 0U);
}

/* The numbers (among the checked reads) of the reads of bank 1 in the log of the save just made: its read backs. */
static unsigned bank1_reads_in_log(unsigned *at, unsigned max)
{
    unsigned i;
    unsigned reads = 0U;
    unsigned n = 0U;
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'R') {
            reads++;
            if ((g_log[i].addr >= BANK1) && (n < max)) { at[n++] = reads; }
        }
    }
    return n;
}

/* One fault of `kind` at step k of the save that makes the switch: whatever failed, the second try works. */
static void expect_second_try_works(char kind, unsigned k, bool ready, unsigned erases_without_fault)
{
    fee_t f;
    counts_t c;
    unsigned old_ver;
    fee_result_t r;
    (void)snprintf(g_ctx, sizeof g_ctx, "one fault: kind=%c k=%u ready=%d", kind, k, (int)ready);
    r = switch_save_with_fault(&f, &old_ver, kind, k, ready, &c);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, r, g_ctx);
    if (kind == 'E') {
        TEST_ASSERT_EQUAL_UINT_MESSAGE(k + SECTORS, c.erases, g_ctx);       /* the erase that failed, then the whole bank once more */
    } else {
        TEST_ASSERT_TRUE_MESSAGE((c.erases == erases_without_fault) || (c.erases == (erases_without_fault + SECTORS)), g_ctx);
    }
    expect_consistent(&f, r, (uint8_t)old_ver);                       /* the new value, also after a reset */
}

/* @test ARC-NVM-043 : a save whose first try failed ends with FEE_OK when the switch and the second try succeed, and the value is read after a reset */
/* @test ARC-NVM-055 : a failed step in the target bank: one erase and one more try, whatever failed: a program step, a word that reads back wrong, an erase */
/* @test ARC-NVM-052 : whatever fails, ACTIVE is programmed only after every entry was read back */
void test_a_failed_step_is_tried_once_more_after_one_erase(void)
{
    unsigned ready;
    g_cfg = 0U;
    for (ready = 0U; ready < 2U; ready++) {
        fee_t f;
        counts_t c;
        unsigned old_ver;
        unsigned k;
        unsigned n_verify;
        unsigned verify_at[400];
        unsigned e0;
        unsigned n_writes;
        fee_result_t r = switch_save_with_fault(&f, &old_ver, 'W', 0U, ready != 0U, &c);   /* no fault: the numbers */
        TEST_ASSERT_EQUAL_INT(FEE_OK, r);
        e0 = c.erases;
        n_writes = c.writes;
        TEST_ASSERT_EQUAL_UINT((ready != 0U) ? 0U : SECTORS, e0);
        TEST_ASSERT_TRUE(n_writes > 8U);
        n_verify = bank1_reads_in_log(verify_at, 400U);
        TEST_ASSERT_TRUE(n_verify > 8U);
        for (k = 1U; k <= n_writes; k++) {                            /* every program call fails once */
            expect_second_try_works('W', k, ready != 0U, e0);
        }
        for (k = 0U; k < n_verify; k++) {                             /* every read back of bank 1 is wrong once */
            expect_second_try_works('R', verify_at[k], ready != 0U, e0);
        }
        for (k = 1U; k <= e0; k++) {                                  /* every erase fails once */
            expect_second_try_works('E', k, false, e0);
        }
    }
}

/* @test ARC-NVM-055 : a blank check that fails in any step ends the save with FEE_OK or FEE_FAILED, and all last saved values are read */
void test_a_blank_check_that_fails_in_any_step_leaves_every_value_readable(void)
{
    unsigned ready;
    g_cfg = 0U;
    for (ready = 0U; ready < 2U; ready++) {
        fee_t f;
        counts_t c;
        unsigned old_ver;
        unsigned k;
        fee_result_t r = switch_save_with_fault(&f, &old_ver, 'B', 0U, ready != 0U, &c);
        TEST_ASSERT_EQUAL_INT(FEE_OK, r);
        for (k = 1U; k <= c.blanks; k++) {                            /* every blank check fails once (ARC-NVM-022) */
            r = switch_save_with_fault(&f, &old_ver, 'B', k, ready != 0U, NULL);
            expect_consistent(&f, r, (uint8_t)old_ver);
        }
    }
}

/* One fault that does not go away from step k on: the second try fails too. */
static void expect_second_try_fails_too(char kind, unsigned k, bool ready, bool old_bank_stays, fee_result_t want)
{
    fee_t f;
    unsigned old_ver;
    fee_result_t r;
    (void)snprintf(g_ctx, sizeof g_ctx, "from the step on: kind=%c k=%u ready=%d cfg=%u", kind, k, (int)ready, g_cfg);
    r = switch_save_with_fault(&f, &old_ver, kind, k, ready, NULL);
    TEST_ASSERT_EQUAL_INT_MESSAGE(want, r, g_ctx);
    if (old_bank_stays) {
        TEST_ASSERT_EQUAL_INT32_MESSAGE(0, f.active_bank, g_ctx);     /* the old bank stays active */
    }
    expect_consistent(&f, r, (uint8_t)old_ver);                       /* all last saved values, also after a reset */
}

/* @test ARC-NVM-055 : if the second try fails too, the save ends with FEE_FAILED, the old bank stays active, and all last saved values are read, also after a reset */
/* @test ARC-NVM-043 : a value whose save ended with FEE_FAILED is not read after a reset, also when programming no into its DECIDED failed too (every program call fails from step k on), in every mode of the fake */
void test_a_second_failed_try_ends_with_failed_and_the_old_bank_stays_active(void)
{
    unsigned cfg;
    unsigned ready;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        g_cfg = cfg;
        for (ready = 0U; ready < 2U; ready++) {
            fee_t f;
            counts_t c;
            unsigned old_ver;
            unsigned act_w;
            unsigned act_r;
            unsigned k;
            unsigned n_verify;
            unsigned verify_at[400];
            unsigned n_writes;
            fee_result_t r = switch_save_with_fault(&f, &old_ver, 'W', 0U, ready != 0U, &c);   /* no fault: the numbers */
            TEST_ASSERT_EQUAL_INT(FEE_OK, r);
            n_writes = c.writes;
            find_active_in_log(&act_w, &act_r);
            n_verify = bank1_reads_in_log(verify_at, 400U);
            for (k = 1U; k <= n_writes; k++) {                        /* every program call fails from step k on, the no too */
                if (k <= act_w) {
                    expect_second_try_fails_too('w', k, ready != 0U, true, FEE_FAILED);
                } else {                                              /* the target is active: the save in it fails, and so does the switch back */
                    expect_second_try_fails_too('w', k, ready != 0U, false, (k < n_writes) ? FEE_FAILED : FEE_OK);
                }
            }
            if (cfg == 0U) {
                for (k = 0U; k < n_verify; k++) {                     /* every read back of the target is wrong from step k on, until ACTIVE */
                    if (verify_at[k] <= act_r) {
                        expect_second_try_fails_too('r', verify_at[k], ready != 0U, true, FEE_FAILED);
                    }
                }
                for (k = 1U; (ready == 0U) && (k <= SECTORS); k++) { /* every erase fails from the kth on */
                    expect_second_try_fails_too('e', k, false, true, FEE_FAILED);
                }
            }
        }
    }
    g_cfg = 0U;
}

/* @test ARC-NVM-055 : a second try that needs an erase when none is allowed ends with FEE_ERASE_NEEDED, and all last saved values are read, also after a reset */
void test_a_second_try_that_needs_an_erase_without_permission_ends_with_erase_needed(void)
{
    unsigned kind_no;
    g_cfg = 0U;
    for (kind_no = 0U; kind_no < 2U; kind_no++) {
        char kind = (kind_no == 0U) ? 'W' : 'R';
        fee_t f;
        counts_t c;
        unsigned old_ver;
        unsigned k;
        unsigned n;
        unsigned at[400] = { 0U };
        unsigned needed = 0U;
        fee_result_t r = switch_save_with_fault(&f, &old_ver, 'W', 0U, true, &c);          /* the bank is ready: no erase for the first try */
        TEST_ASSERT_EQUAL_INT(FEE_OK, r);
        n = (kind == 'W') ? c.writes : bank1_reads_in_log(at, 400U);
        g_revoke = true;                                              /* from now on the permission is taken away before the save */
        for (k = 0U; k < n; k++) {
            unsigned step = (kind == 'W') ? (k + 1U) : at[k];
            (void)snprintf(g_ctx, sizeof g_ctx, "no permission: kind=%c step=%u", kind, step);
            r = switch_save_with_fault(&f, &old_ver, kind, step, true, &c);
            TEST_ASSERT_TRUE_MESSAGE((r == FEE_ERASE_NEEDED) || (r == FEE_OK), g_ctx);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, c.erases, g_ctx);      /* the fake counts no erase call */
            if (r == FEE_ERASE_NEEDED) { needed++; }
            expect_consistent(&f, r, (uint8_t)old_ver);
        }
        g_revoke = false;
        TEST_ASSERT_TRUE(needed > (n / 2U));
    }
}

/* @test ARC-NVM-055 : a sector of the target bank that can't be erased or programmed: one erase and one more try, then FEE_FAILED; the old bank stays active */
void test_a_broken_sector_in_the_target_bank_ends_the_save_with_failed_after_the_second_try(void)
{
    unsigned which;
    for (which = 0U; which < 4U; which++) {
        fee_t f;
        unsigned old_ver;
        uint8_t d[100];
        fee_result_t r;
        g_cfg = 0U;
        image_for_a_switch(&f, which >= 2U);
        old_ver = version_of_a(&f);
        value_of(ID_A, (uint8_t)(old_ver + 1U), 100U, d);
        if (which == 0U) { wflash_fake_break_erase(BANK1 + (5U * WF_SECTOR_SIZE), 1); }
        if (which == 1U) { wflash_fake_break_erase(BANK1, 1); }                       /* the header sector, erased last */
        if (which == 2U) { wflash_fake_break_program(BANK1, 1); }                     /* the header can't be programmed */
        if (which == 3U) { wflash_fake_break_program(BANK1 + BSIZE - 128U, 1); }      /* the data of the first copy */
        begin();
        r = do_save(&f, ID_A, (uint8_t)(old_ver + 1U), d, 100U);
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, r);
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        assert_at_most_two_erases_per_sector();
        if (which < 2U) {                                             /* the sector that fails is tried twice, and not a third time */
            unsigned i;
            unsigned tries = 0U;
            uint32_t bad = (which == 0U) ? (BANK1 + (5U * WF_SECTOR_SIZE)) : BANK1;
            for (i = 0U; i < g_spy.log_n; i++) {
                if ((g_log[i].op == 'E') && (g_log[i].addr == bad)) { tries++; }
            }
            TEST_ASSERT_EQUAL_UINT(2U, tries);
        }
        wflash_fake_break_erase(BANK1 + (5U * WF_SECTOR_SIZE), 0);
        wflash_fake_break_erase(BANK1, 0);
        wflash_fake_break_program(BANK1, 0);
        wflash_fake_break_program(BANK1 + BSIZE - 128U, 0);
        expect_consistent(&f, r, (uint8_t)old_ver);
    }
}

/* ======================= no switch ======================= */

/* @test ARC-NVM-053 : with data of more than 64 IDs no switch is started: the save ends with FEE_FAILED, and every ID can still be read */
void test_data_of_more_than_64_ids_starts_no_switch(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {                                       /* 0: the same session, 1: after a reset */
        fee_t f;
        unsigned i;
        unsigned saves = 0U;
        fee_result_t r = FEE_OK;
        wflash_fake_reset();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        for (i = 0U; i < 65U; i++) {
            save_saved(&f, (uint16_t)(200U + i), (uint8_t)(1U + (i % 3U)), 60U);
        }
        if (m == 1U) {
            wflash_fake_power_cycle();
            start_fee(&f, FEE_READ_WRITE, true);
        }
        while ((r == FEE_OK) && (saves < 20U)) {
            begin();
            {
                uint8_t d[1200];
                value_of(200U, (uint8_t)(10U + saves), 1200U, d);
                r = do_save(&f, 200U, (uint8_t)(10U + saves), d, 1200U);
            }
            if (r == FEE_OK) { saves++; }
        }
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, r);
        TEST_ASSERT_TRUE(saves >= 1U);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);                /* no switch was started: nothing erased */
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);                /* and nothing programmed */
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        expect_saved(&f, 200U, (uint8_t)(10U + saves - 1U), 1200U);
        for (i = 1U; i < 65U; i++) {
            expect_saved(&f, (uint16_t)(200U + i), (uint8_t)(1U + (i % 3U)), 60U);
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-063 : in bank number 0xFFFFFFFE no switch is started: the save ends with FEE_FAILED, with or without the permission; every ID can still be read */
void test_in_the_last_bank_no_switch_is_started(void)
{
    unsigned allow;
    for (allow = 0U; allow < 2U; allow++) {
        fee_t f;
        full_bank_0(0xFFFFFFFEU);
        begin();
        start_fee(&f, FEE_READ_WRITE, allow != 0U);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, f.active_number);
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_save(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U));
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_invalidate(&f, ID_A));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
        expect_value(&f, ID_A, 1U, D8, 8U);
        expect_result(&f, ID_B, FEE_NO_DATA);
        assert_hygiene();
        wflash_fake_reset();
    }
}

/* @test ARC-NVM-063 : bank number 0xFFFFFFFD switches to 0xFFFFFFFE, and then the bank is the last one */
void test_the_switch_to_the_last_bank_number_works(void)
{
    fee_t f;
    full_bank_0(0xFFFFFFFDU);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(0xFFFFFFFEU, f.active_number);
    expect_value(&f, ID_A, 1U, D8, 8U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    {
        unsigned saves = 0U;
        fee_result_t r = FEE_OK;
        unsigned erases;
        uint8_t d[200];
        while ((r == FEE_OK) && (saves < 300U)) {
            fill(d, 200U, (uint8_t)saves);
            erases = g_spy.erase_calls;
            r = do_save(&f, ID_C, 1U, d, 200U);
            if (r == FEE_OK) { saves++; TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls); }
        }
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, r);                         /* full in the last bank */
        TEST_ASSERT_TRUE(saves >= 20U);
        fill(d, 200U, (uint8_t)(saves - 1U));
        expect_value(&f, ID_C, 1U, d, 200U);
        expect_value(&f, ID_A, 1U, D8, 8U);
        expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    }
    assert_hygiene();
}

/* @test ARC-NVM-053 : a save that can't fit in an empty bank either ends with FEE_FAILED without a switch: no erase, no program */
void test_a_save_that_cannot_fit_even_after_a_switch_does_not_start_one(void)
{
    fee_t f;
    uint8_t d[2048];
    fill(d, 2048U, 4U);
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_A, 1U, d, 2048U);
    save_ok(&f, ID_B, 1U, d, 2048U);
    save_ok(&f, ID_C, 1U, d, 2048U);
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_save(&f, ID_D, 1U, d, 2048U));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    expect_value(&f, ID_A, 1U, d, 2048U);
    expect_value(&f, ID_C, 1U, d, 2048U);
    expect_result(&f, ID_D, FEE_NO_DATA);
    assert_hygiene();
}

/* ======================= saves that go on for ever ======================= */

/* @test ARC-NVM-042 : a full bank switches again and again: every save is FEE_OK, both banks are erased and used in turn */
/* @test ARC-NVM-050 : and every ID has its last value at the end, and after a reset */
/* @test ARC-NVM-063 : the bank number goes up by one with each switch */
void test_saves_go_on_across_many_switches(void)
{
    fee_t f;
    unsigned i;
    uint8_t ver[5] = { 0U, 0U, 0U, 0U, 0U };
    start_fee(&f, FEE_READ_WRITE, true);
    for (i = 0U; i < 300U; i++) {
        uint16_t id = (uint16_t)(20U + (i % 5U));
        ver[i % 5U]++;
        save_saved(&f, id, ver[i % 5U], 100U);
    }
    TEST_ASSERT_TRUE(f.active_number >= 4U);
    TEST_ASSERT_EQUAL_INT(((f.active_number % 2U) == 1U) ? 0 : 1, f.active_bank);
    TEST_ASSERT_TRUE(wflash_fake_erase_count(BANK0) >= 1U);
    TEST_ASSERT_TRUE(wflash_fake_erase_count(BANK1) >= 1U);
    for (i = 0U; i < 5U; i++) { expect_saved(&f, (uint16_t)(20U + i), ver[i], 100U); }
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    for (i = 0U; i < 5U; i++) { expect_saved(&f, (uint16_t)(20U + i), ver[i], 100U); }
    assert_hygiene();
}

/* @test ARC-NVM-044 : if the place of new data is not blank, Fee programs nothing there and switches the bank */
/* @test ARC-NVM-042 : and the save ends with FEE_OK in the new bank, with every other value kept */
void test_a_data_place_that_is_not_blank_switches_the_bank(void)
{
    unsigned where;
    for (where = 0U; where < 3U; where++) {
        fee_t f;
        const uint8_t v[40] = { 9U, 8U, 7U };
        wflash_fake_reset();
        start_fee(&f, FEE_READ_WRITE, true);
        add_data_entry(BANK0, 0U, ID_B, 1U, D8, 8U, 0x1FF8U);
        /* the place of the next data is 0x1FF8 - 40 .. 0x1FF8: put one word at its start, middle or end */
        put_word(BANK0 + 0x1FF8U - 40U + (where * 16U) + ((where == 2U) ? 4U : 0U), 0x0BADF00DU);
        start_fee(&f, FEE_READ_WRITE, true);
        begin();
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_A, 3U, v, 40U));
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_HEX32(0x0BADF00DU, peek(BANK0 + 0x1FF8U - 40U + (where * 16U) + ((where == 2U) ? 4U : 0U)));
        TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
        expect_value(&f, ID_A, 3U, v, 40U);
        expect_value(&f, ID_B, 1U, D8, 8U);
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_value(&f, ID_A, 3U, v, 40U);
        expect_value(&f, ID_B, 1U, D8, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-042 : an invalidation that does not fit switches too, and the ID gives FEE_NO_DATA in the new bank */
void test_an_invalidation_that_does_not_fit_switches_too(void)
{
    fee_t f;
    full_bank_0(1U);
    add_data_entry(BANK0, 1U, ID_B, 1U, D8, 8U, 104U);               /* a second value in the bank, so there is one to keep */
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, ID_A));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, D8, 8U);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, D8, 8U);
    assert_hygiene();
}

/* ======================= the index counts IDs with data only (review of #112) ======================= */

/* Saves ID 300 again and again until a switch is made. Returns the last version. */
static uint8_t save_until_erase(fee_t *f, uint8_t ver)
{
    unsigned saves = 0U;
    while ((g_spy.erase_calls == 0U) && (saves < 300U)) {
        ver++;
        save_saved(f, 300U, ver, 100U);
        saves++;
    }
    TEST_ASSERT_TRUE(saves < 300U);
    return ver;
}

/* @test ARC-NVM-053 : 64 IDs with data and one invalidated ID are not "more than 64 IDs": the switch is made, also after a reset */
void test_64_ids_with_data_and_an_invalidated_one_still_switch(void)
{
    unsigned order;
    for (order = 0U; order < 4U; order++) {
        /* 0, 1: ID 400 had data, was invalidated, then the 64 IDs came; 2, 3: ID 400 was never saved and is invalidated last.
         * 0, 2: the same session; 1, 3: after a reset, so the walk of the entries builds the index. */
        fee_t f;
        unsigned i;
        uint8_t ver;
        wflash_fake_reset();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        if (order < 2U) {
            save_saved(&f, 400U, 1U, 20U);
            TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, 400U));
        }
        for (i = 0U; i < 64U; i++) {
            save_saved(&f, (uint16_t)(300U + i), (uint8_t)(1U + (i % 4U)), 30U);
        }
        if (order >= 2U) {
            TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, 400U));
        }
        if ((order % 2U) == 1U) {
            wflash_fake_power_cycle();
            check_and_begin();
            start_fee(&f, FEE_READ_WRITE, true);
        }
        begin();
        ver = save_until_erase(&f, 10U);
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        expect_result(&f, 400U, FEE_NO_DATA);
        expect_saved(&f, 300U, ver, 100U);
        for (i = 1U; i < 64U; i++) {
            expect_saved(&f, (uint16_t)(300U + i), (uint8_t)(1U + (i % 4U)), 30U);
        }
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_result(&f, 400U, FEE_NO_DATA);
        expect_saved(&f, 300U, ver, 100U);
        for (i = 1U; i < 64U; i++) {
            expect_saved(&f, (uint16_t)(300U + i), (uint8_t)(1U + (i % 4U)), 30U);
        }
        assert_hygiene();
    }
}

/* ======================= faults the switch must catch (review of #112) ======================= */

/* The word 1 of the entry of `id` in `bank` (kind, version, length), or FEE_BLANK if the bank has none. */
static uint32_t head1_of(uint32_t bank, uint16_t id)
{
    uint32_t i;
    uint32_t w = FEE_BLANK;
    for (i = 0U; (i < 40U) && (w == FEE_BLANK); i++) {
        if (peek(slot_of(bank, i) + 16U) == fee_valid_word(id)) {
            w = peek(slot_of(bank, i) + 4U);
        }
    }
    return w;
}

/* A complete entry, like add_data_entry, with the data the CRC was not made for: it reads without an error, but fails its CRC. */
static void add_data_entry_bad_crc(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                                   uint16_t len, uint16_t place)
{
    uint8_t other[8];
    uint32_t w[4];
    fee_entry_t e;
    e.block_id = id; e.version = version; e.kind = FEE_KIND_DATA; e.length = len; e.place = place;
    e.data_crc = 0U;
    TEST_ASSERT_TRUE(len <= 8U);
    memset(other, 0xA5, sizeof other);
    TEST_ASSERT_TRUE(fee_entry_build(&e, data, w));
    put_words(slot_of(bank, index), w, 4U);
    put_bytes(bank + place, other, fee_padded_length(len));
    put_word(slot_of(bank, index) + 16U, fee_valid_word(id));
    put_word(slot_of(bank, index) + 20U, FEE_DECIDED_YES);
}

/* @test ARC-NVM-035 : data that reads without an error but does not match its CRC is copied as lost, with its version; the switch succeeds */
void test_data_that_fails_its_crc_is_copied_as_lost(void)
{
    fee_t f;
    bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry_bad_crc(BANK0, 0U, ID_A, 6U, D8, 8U, 112U);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_result(&f, ID_A, FEE_LOST);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_result(&f, ID_A, FEE_LOST);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FEE_KIND_LOST, head1_of(BANK1, ID_A) >> 24);
    TEST_ASSERT_EQUAL_UINT32(6U, (head1_of(BANK1, ID_A) >> 16) & 0xFFU);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_result(&f, ID_A, FEE_LOST);
    assert_hygiene();
}

/* @test ARC-NVM-051 : a value that is lost already keeps its version in every later switch, not only in the first */
void test_a_lost_value_keeps_its_version_in_the_next_switch(void)
{
    fee_t f;
    uint32_t place_b;
    uint8_t ver;
    unsigned s;
    wflash_fake_set_torn_mode(WF_TORN_ECC);
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_A, 1U, 5U);
    save_saved(&f, ID_B, 7U, 8U);
    place_b = peek(slot_of(BANK0, 1U) + 4U) & 0xFFFFU;
    wflash_fake_decay_word(BANK0 + place_b);
    expect_result(&f, ID_B, FEE_LOST);
    begin();
    ver = save_until_erase(&f, 0U);                                   /* the first switch: B is copied as lost */
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)FEE_KIND_LOST, head1_of(BANK1, ID_B) >> 24);
    for (s = 0U; s < 2U; s++) {                                       /* two more: the entry of B is of kind lost in the old bank now */
        begin();
        ver = save_until_erase(&f, ver);
        TEST_ASSERT_EQUAL_INT32((s == 0U) ? 0 : 1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32((uint32_t)FEE_KIND_LOST, head1_of((s == 0U) ? BANK0 : BANK1, ID_B) >> 24);
        TEST_ASSERT_EQUAL_UINT32(7U, (head1_of((s == 0U) ? BANK0 : BANK1, ID_B) >> 16) & 0xFFU);
        expect_result(&f, ID_B, FEE_LOST);
        expect_saved(&f, ID_A, 1U, 5U);
    }
    assert_hygiene();
}

/* @test ARC-NVM-043 : an entry with a good VALID but *no* in DECIDED is not the answer: the older value is copied by a switch */
void test_an_entry_with_no_in_decided_is_not_copied_by_a_switch(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {                                       /* 0: the same start, 1: after a reset */
        fee_t f;
        static const uint8_t NEWER[8] = { 90U, 91U, 92U, 93U, 94U, 95U, 96U, 97U };
        uint32_t w[4];
        fee_entry_t e;
        wflash_fake_reset();
        bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
        add_data_entry(BANK0, 0U, ID_A, 1U, D8, 8U, 0x1FF8U);
        e.block_id = ID_A; e.version = 2U; e.kind = FEE_KIND_DATA; e.length = 8U; e.place = 128U; e.data_crc = 0U;
        TEST_ASSERT_TRUE(fee_entry_build(&e, NEWER, w));
        put_words(slot_of(BANK0, 1U), w, 4U);
        put_bytes(BANK0 + 128U, NEWER, 8U);
        put_word(slot_of(BANK0, 1U) + 16U, fee_valid_word(ID_A));
        put_word(slot_of(BANK0, 1U) + 20U, FEE_DECIDED_NO);
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        if (m == 1U) {
            wflash_fake_power_cycle();
            start_fee(&f, FEE_READ_WRITE, true);
        }
        expect_value(&f, ID_A, 1U, D8, 8U);
        {
            uint8_t d[100];
            value_of(ID_B, 3U, 100U, d);
            TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_B, 3U, d, 100U));
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
            expect_value(&f, ID_B, 3U, d, 100U);
        }
        expect_value(&f, ID_A, 1U, D8, 8U);
        TEST_ASSERT_EQUAL_UINT32(1U, (head1_of(BANK1, ID_A) >> 16) & 0xFFU);
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_value(&f, ID_A, 1U, D8, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-050 : values made only of 0xFF (blank to a blank check) are saved, read and copied by a switch correctly */
void test_values_of_only_ff_survive_a_switch(void)
{
    fee_t f;
    uint8_t ff[13];
    uint8_t ver;
    memset(ff, 0xFF, sizeof ff);
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_A, 1U, ff, 13U);
    save_ok(&f, ID_B, 2U, ff, 8U);
    expect_value(&f, ID_A, 1U, ff, 13U);
    begin();
    ver = save_until_erase(&f, 0U);
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_value(&f, ID_A, 1U, ff, 13U);
    expect_value(&f, ID_B, 2U, ff, 8U);
    expect_saved(&f, 300U, ver, 100U);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_value(&f, ID_A, 1U, ff, 13U);
    expect_value(&f, ID_B, 2U, ff, 8U);
    assert_hygiene();
}

/* ======================= what a failed save leaves behind (Inspector, rework of PR 113) ======================= */

#define WORN_IDS 3U

static const uint16_t g_worn_id[WORN_IDS] = { ID_B, ID_C, ID_D };

/* The state of the IDs of one case: the last version that a save ended with FEE_OK for (0: none). */
typedef struct {
    uint8_t ver[WORN_IDS];
} worn_state_t;

static unsigned worn_index(uint16_t id)
{
    unsigned i;
    unsigned at = 0U;
    for (i = 0U; i < WORN_IDS; i++) {
        if (g_worn_id[i] == id) { at = i; }
    }
    return at;
}

/* Every value a save ended with FEE_OK for is read, an ID with no such save has no data. */
static void worn_expect_all(fee_t *f, const worn_state_t *s)
{
    unsigned i;
    for (i = 0U; i < WORN_IDS; i++) {
        if (s->ver[i] == 0U) {
            expect_result(f, g_worn_id[i], FEE_NO_DATA);
        } else {
            expect_saved(f, g_worn_id[i], s->ver[i], 4U);
        }
    }
}

/* A save of 4 bytes of the ID, one after the other. A save that ends with FEE_OK is read at once. */
static fee_result_t worn_save(fee_t *f, worn_state_t *s, uint16_t id, uint8_t version)
{
    uint8_t d[4];
    fee_result_t r;
    value_of(id, version, 4U, d);
    r = do_save(f, id, version, d, 4U);
    if (r == FEE_OK) {
        s->ver[worn_index(id)] = version;
    }
    worn_expect_all(f, s);
    return r;
}

/* On a new chip: `pre` saves, then the sector of bank 0 that the next entry starts in is worn (it can't be programmed). */
static unsigned worn_chip(fee_t *f, worn_state_t *s, unsigned pre)
{
    unsigned i;
    unsigned sector = (ENTRY0 + (ENTRY_BYTES * pre)) / WF_SECTOR_SIZE;
    memset(s, 0, sizeof *s);
    configure_fake(0U);
    begin();
    start_fee(f, FEE_READ_WRITE, true);
    for (i = 0U; i < pre; i++) {
        (void)worn_save(f, s, g_worn_id[i % WORN_IDS], (uint8_t)(i + 1U));
    }
    wflash_fake_break_program(BANK0 + (sector * WF_SECTOR_SIZE), 1);
    return sector;
}

static void worn_unwear(void)
{
    unsigned s;
    for (s = 0U; s < 8U; s++) {
        wflash_fake_break_program(BANK0 + (s * WF_SECTOR_SIZE), 0);
        wflash_fake_break_erase(BANK1 + (s * WF_SECTOR_SIZE), 0);
    }
}

/* @test ARC-NVM-043 : an entry place that is still blank after a failed save is not used up, because a search ends there: every save that ended with FEE_OK is read at once and after a reset */
/* @test ARC-NVM-011 : the blank check of the entry is a step of its own: main_call checks one flash call a step */
void test_an_entry_place_that_is_still_blank_after_a_failed_save_is_not_used_up(void)
{
    unsigned mode;
    unsigned pre;
    for (mode = 0U; mode < 2U; mode++) {           /* 0: no permission to erase, 1: the other bank can't be erased */
        for (pre = 0U; pre < 15U; pre++) {
            fee_t f;
            worn_state_t s;
            unsigned j;
            unsigned failed = 0U;
            (void)worn_chip(&f, &s, pre);
            if (mode == 0U) {
                fee_allow_erase(&f, false);
            } else {
                wflash_fake_break_erase(BANK1, 1);
            }
            for (j = 0U; j < 6U; j++) {
                unsigned n0 = f.entry_count;
                bool blank_before = g_wflash_fake.blank_check(BANK0 + ENTRY0 + (ENTRY_BYTES * n0), ENTRY_BYTES) == 1;
                fee_result_t r;
                (void)snprintf(g_ctx, sizeof g_ctx, "mode=%u pre=%u save=%u", mode, pre, j);
                r = worn_save(&f, &s, g_worn_id[j % WORN_IDS], (uint8_t)(100U + j));
                if (r != FEE_OK) {
                    failed++;
                    TEST_ASSERT_EQUAL_INT_MESSAGE((mode == 0U) ? FEE_ERASE_NEEDED : FEE_FAILED, r, g_ctx);
                    if (blank_before && (f.active_bank == 0) &&
                        (g_wflash_fake.blank_check(BANK0 + ENTRY0 + (ENTRY_BYTES * n0), ENTRY_BYTES) == 1)) {
                        TEST_ASSERT_EQUAL_UINT_MESSAGE(n0, f.entry_count, g_ctx);      /* a blank place is not used up */
                    }
                }
            }
            TEST_ASSERT_TRUE_MESSAGE(failed > 0U, g_ctx);
            wflash_fake_power_cycle();
            check_and_begin();
            start_fee(&f, FEE_READ_WRITE, true);
            worn_expect_all(&f, &s);                                   /* every save with FEE_OK is read after a reset */
            assert_hygiene();
            worn_unwear();
        }
    }
}

/* One failed save in a worn sector with no permission to erase; the check of its entry place fails when `fail_nth` is
 * not 0 (the nth blank check of the save). Then the permission is given, and the next save is made. Returns the number of
 * blank checks of the failed save, and the number of the last one is the entry. */
static unsigned entry_check_case(unsigned pre, unsigned fail_nth, bool *switched)
{
    fee_t f;
    worn_state_t s;
    unsigned blanks;
    uint8_t d[4];
    fee_result_t r;
    (void)worn_chip(&f, &s, pre);
    fee_allow_erase(&f, false);
    value_of(ID_D, 50U, 4U, d);
    begin();
    g_spy.fail_blank_at = fail_nth;
    r = do_save(&f, ID_D, 50U, d, 4U);
    g_spy.fail_blank_at = 0U;
    blanks = g_spy.blank_calls;
    (void)snprintf(g_ctx, sizeof g_ctx, "pre=%u fail_nth=%u", pre, fail_nth);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_ERASE_NEEDED, r, g_ctx);
    TEST_ASSERT_TRUE_MESSAGE(blanks > 0U, g_ctx);
    TEST_ASSERT_EQUAL_CHAR_MESSAGE('B', g_log[g_spy.log_n - 1U].op, g_ctx);                 /* the last call is the check of the entry */
    TEST_ASSERT_EQUAL_UINT32_MESSAGE(ENTRY_BYTES, g_log[g_spy.log_n - 1U].len, g_ctx);
    if (fail_nth != 0U) {
        fee_allow_erase(&f, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, worn_save(&f, &s, ID_D, 51U), g_ctx);
        *switched = (f.active_bank == 1);
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        worn_expect_all(&f, &s);
        assert_hygiene();
    }
    worn_unwear();
    return blanks;
}

/* @test ARC-NVM-022 : if the blank check of the entry place fails, the place is not known to be blank: the next save switches the bank first */
void test_a_blank_check_of_the_entry_that_fails_makes_the_next_save_switch_first(void)
{
    unsigned pre;
    for (pre = 0U; pre < 15U; pre++) {
        bool switched = false;
        unsigned blanks = entry_check_case(pre, 0U, &switched);        /* no fault: the number of the check of the entry */
        (void)entry_check_case(pre, blanks, &switched);                /* it fails */
        TEST_ASSERT_TRUE_MESSAGE(switched, g_ctx);
    }
}

/* A save of ID_A whose try fails in a sector of the entry area of both banks that can't be programmed:
 * the head of the entry goes to slot 3 of the bank it is tried in. */
static unsigned heads_at_slot_3(void)
{
    unsigned i;
    unsigned n = 0U;
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'W') && (g_log[i].len == 16U) &&
            ((g_log[i].addr == (BANK0 + ENTRY0 + (3U * ENTRY_BYTES))) || (g_log[i].addr == (BANK1 + ENTRY0 + (3U * ENTRY_BYTES))))) {
            n++;
        }
    }
    return n;
}

/* @test ARC-NVM-043 : a save is tried twice, never a third time: with the entry area of both banks worn there are two heads, and the save ends with FEE_FAILED */
void test_an_entry_is_tried_twice_and_never_a_third_time(void)
{
    unsigned ready;
    for (ready = 0U; ready < 2U; ready++) {
        fee_t f;
        unsigned old_ver;
        uint8_t d[100];
        fee_result_t r;
        g_cfg = 0U;
        image_for_a_switch(&f, ready != 0U);
        old_ver = version_of_a(&f);
        value_of(ID_A, (uint8_t)(old_ver + 1U), 100U, d);
        wflash_fake_break_program(BANK1 + WF_SECTOR_SIZE, 1);          /* slot 3 (120 to 143) runs into sector 1 */
        wflash_fake_break_program(BANK0 + WF_SECTOR_SIZE, 1);
        begin();
        r = do_save(&f, ID_A, (uint8_t)(old_ver + 1U), d, 100U);
        (void)snprintf(g_ctx, sizeof g_ctx, "ready=%u", ready);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_FAILED, r, g_ctx);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, heads_at_slot_3(), g_ctx);
        assert_at_most_two_erases_per_sector();
        wflash_fake_break_program(BANK1 + WF_SECTOR_SIZE, 0);
        wflash_fake_break_program(BANK0 + WF_SECTOR_SIZE, 0);
        expect_saved(&f, ID_A, (uint8_t)old_ver, 100U);
        expect_saved(&f, ID_B, 7U, 3U);
        expect_saved(&f, ID_C, 3U, 5U);
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_saved(&f, ID_A, (uint8_t)old_ver, 100U);
        expect_saved(&f, ID_B, 7U, 3U);
        expect_saved(&f, ID_C, 3U, 5U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-043 : every save gets its own second try, not only the first failed one */
void test_every_save_gets_a_second_try(void)
{
    unsigned ready;
    for (ready = 0U; ready < 2U; ready++) {
        fee_t f;
        unsigned old_ver;
        uint8_t d[100];
        fee_result_t r;
        g_cfg = 0U;
        image_for_a_switch(&f, ready != 0U);
        old_ver = version_of_a(&f);
        value_of(ID_A, (uint8_t)(old_ver + 1U), 100U, d);
        wflash_fake_break_program(BANK1 + WF_SECTOR_SIZE, 1);          /* the first try, in bank 1, fails; the second one, in bank 0, works */
        begin();
        r = do_save(&f, ID_A, (uint8_t)(old_ver + 1U), d, 100U);
        (void)snprintf(g_ctx, sizeof g_ctx, "ready=%u first save", ready);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, r, g_ctx);
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        wflash_fake_break_program(BANK1 + WF_SECTOR_SIZE, 0);
        value_of(ID_A, (uint8_t)(old_ver + 2U), 100U, d);
        begin();
        g_spy.fail_write_at = 1U;                                      /* the head of the next save fails once */
        r = do_save(&f, ID_A, (uint8_t)(old_ver + 2U), d, 100U);
        g_spy.fail_write_at = 0U;
        (void)snprintf(g_ctx, sizeof g_ctx, "ready=%u second save", ready);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, r, g_ctx);              /* it has its own second try */
        expect_saved(&f, ID_A, (uint8_t)(old_ver + 2U), 100U);
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_saved(&f, ID_A, (uint8_t)(old_ver + 2U), 100U);
        expect_saved(&f, ID_B, 7U, 3U);
        expect_saved(&f, ID_C, 3U, 5U);
        assert_hygiene();
    }
}

/* The save that makes the switch, with a wrong checked read number `bad_read` and a failing program call number `fail_write`. */
static fee_result_t conv_case(fee_t *f, unsigned bad_read, unsigned fail_write, unsigned *old_ver)
{
    uint8_t d[100];
    fee_result_t r;
    g_cfg = 0U;
    image_for_a_switch(f, true);
    *old_ver = version_of_a(f);
    value_of(ID_A, (uint8_t)(*old_ver + 1U), 100U, d);
    begin();
    g_spy.bad_read_at = bad_read;
    g_spy.fail_write_at = fail_write;
    r = do_save(f, ID_A, (uint8_t)(*old_ver + 1U), d, 100U);
    g_spy.bad_read_at = 0U;
    g_spy.fail_write_at = 0U;
    return r;
}

/* The number (among the program calls) of the write of ACTIVE of bank 1 in the log of the save just made, 0 if none. */
static unsigned active_write_no(void)
{
    unsigned i;
    unsigned w = 0U;
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') {
            w++;
            if ((g_log[i].addr == (BANK1 + 36U)) && (g_log[i].word0 == FEE_ACTIVE)) { return w; }
        }
    }
    return 0U;
}

/* @test ARC-NVM-055 : a value taken as lost in the first try only (one bad read) is copied again in the second one: the flag of the first try is not kept */
void test_a_value_taken_as_lost_in_the_first_try_only_is_not_lost_after_the_second(void)
{
    fee_t f;
    unsigned old_ver;
    unsigned k;
    unsigned n_reads;
    unsigned at[400];
    unsigned conversions = 0U;
    fee_result_t r = conv_case(&f, 0U, 0U, &old_ver);
    TEST_ASSERT_EQUAL_INT(FEE_OK, r);
    {
        unsigned i;
        unsigned reads = 0U;
        n_reads = 0U;
        for (i = 0U; i < g_spy.log_n; i++) {
            if (g_log[i].op == 'R') {
                reads++;
                if ((g_log[i].addr < BANK1) && (n_reads < 400U)) { at[n_reads++] = reads; }
            }
        }
    }
    TEST_ASSERT_TRUE(n_reads > 4U);
    for (k = 0U; k < n_reads; k++) {                                  /* every read of the old bank is wrong once */
        unsigned act;
        bool lost;
        uint8_t buf[8];
        r = conv_case(&f, at[k], 0U, &old_ver);                       /* one bad read: maybe a value is copied as lost */
        act = active_write_no();
        if ((r != FEE_OK) || (act == 0U)) { continue; }
        lost = (do_read(&f, ID_B, buf, (uint16_t)sizeof buf) == FEE_LOST) || (do_read(&f, ID_C, buf, (uint16_t)sizeof buf) == FEE_LOST);
        if (!lost) { continue; }
        conversions++;
        (void)snprintf(g_ctx, sizeof g_ctx, "bad read %u, ACTIVE fails (program call %u)", at[k], act);
        r = conv_case(&f, at[k], act, &old_ver);                      /* and a later step fails: the switch runs once more */
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, r, g_ctx);
        expect_saved(&f, ID_B, 7U, 3U);                               /* B and C are not lost, and the new value of A is there */
        expect_saved(&f, ID_C, 3U, 5U);
        expect_saved(&f, ID_A, (uint8_t)(old_ver + 1U), 100U);
        {
            /* The flag only shows in the next switch, which copies by the index: save ID_A until the bank switches once more.
             * (No save of B or C: a new save of an ID would give its index entry back the right kind.) */
            int      bank0 = f.active_bank;
            unsigned n = 0U;
            uint8_t  v = (uint8_t)(old_ver + 10U);
            while ((f.active_bank == bank0) && (n < 120U)) {
                v++;
                save_saved(&f, ID_A, v, 100U);
                n++;
            }
            TEST_ASSERT_TRUE_MESSAGE(f.active_bank != bank0, g_ctx);
            expect_saved(&f, ID_B, 7U, 3U);                           /* the value is still there after the second try and one more switch */
            expect_saved(&f, ID_C, 3U, 5U);
            wflash_fake_power_cycle();
            check_and_begin();
            start_fee(&f, FEE_READ_WRITE, true);
            expect_saved(&f, ID_B, 7U, 3U);
            expect_saved(&f, ID_C, 3U, 5U);
            expect_saved(&f, ID_A, v, 100U);
            assert_hygiene();
        }
    }
    TEST_ASSERT_TRUE(conversions > 0U);
}

/* ======================= the old bank is erased in advance (ARC-NVM-056, 057) ======================= */

/* Bank 0 is full, erases are allowed, Fee is started; a save of ID_B switches to bank 1. The counts start from zero after it. */
static void after_a_switch(fee_t *f, unsigned cfg)
{
    configure_fake(cfg);
    full_bank_0(1U);
    begin();
    start_fee(f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    save_ok(f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    TEST_ASSERT_EQUAL_INT32(1, f->active_bank);
    check_and_begin();
}

static void expect_both_values(fee_t *f)
{
    expect_value(f, ID_A, 1U, D8, 8U);
    expect_value(f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
}

/* Calls fee_main until the state is no longer BUSY_INTERNAL. Returns the number of calls. */
static unsigned run_advance(fee_t *f)
{
    unsigned n = 0U;
    do {
        main_call(f);
        n++;
    } while ((fee_state(f) == FEE_BUSY_INTERNAL) && (n < 1000U));
    return n;
}

/* @test ARC-NVM-056 : after a switch, with erases allowed and no job, fee_main erases the old bank, one sector per call, the one with the header last */
/* @test ARC-NVM-056 : then it programs READY, and the state is BUSY_INTERNAL meanwhile */
/* @test ARC-NVM-016 : fee_erase_due is true from the switch until READY was programmed and read back good, and false after it */
void test_after_a_switch_the_old_bank_is_erased_one_sector_per_call_then_ready(void)
{
    fee_t f;
    unsigned i;
    unsigned n;
    after_a_switch(&f, 0U);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));                              /* from the switch on */
    for (i = 1U; i <= SECTORS; i++) {
        main_call(&f);
        TEST_ASSERT_EQUAL_UINT(i, g_spy.erase_calls);                 /* one sector per call */
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
        TEST_ASSERT_EQUAL_INT(FEE_BUSY_INTERNAL, fee_state(&f));
        TEST_ASSERT_TRUE(fee_erase_due(&f));
    }
    TEST_ASSERT_EQUAL_HEX32(BANK0, g_log[g_spy.log_n - 1U].addr);     /* the sector with the header last */
    TEST_ASSERT_EQUAL_CHAR('E', g_log[g_spy.log_n - 1U].op);
    n = run_advance(&f);                                              /* READY, and its read back */
    TEST_ASSERT_TRUE(n >= 2U);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(1U, g_spy.write_calls);
    TEST_ASSERT_TRUE(flash_bank_is_ready(BANK0));
    TEST_ASSERT_EQUAL_HEX32(FEE_READY, peek(BANK0 + 32U));
    for (i = 0U; i < SECTORS; i++) {
        TEST_ASSERT_EQUAL_UINT(1U, wflash_fake_erase_count(BANK0 + (i * WF_SECTOR_SIZE)));     /* once each */
        TEST_ASSERT_EQUAL_UINT(1U, wflash_fake_erase_count(BANK1 + (i * WF_SECTOR_SIZE)));     /* the target of the switch: untouched since */
    }
    for (i = 0U; i < 20U; i++) { main_call(&f); }                     /* nothing more to do */
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(1U, g_spy.write_calls);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    expect_both_values(&f);
    assert_hygiene();
}

/* @test ARC-NVM-056 : without the permission the old bank is not erased, and the state stays IDLE; with it, the erase begins */
/* @test ARC-NVM-014 : the permission taken away between two sectors stops the erase there */
void test_the_advance_erase_waits_for_the_permission(void)
{
    fee_t f;
    unsigned i;
    after_a_switch(&f, 0U);
    fee_allow_erase(&f, false);
    for (i = 0U; i < 20U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls + g_spy.write_calls);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_allow_erase(&f, true);
    for (i = 0U; i < 5U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(5U, g_spy.erase_calls);
    fee_allow_erase(&f, false);
    for (i = 0U; i < 20U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(5U, g_spy.erase_calls);                    /* none after the permission went */
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_allow_erase(&f, true);
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    TEST_ASSERT_TRUE(flash_bank_is_ready(BANK0));
    expect_both_values(&f);
    assert_hygiene();
}

/* @test ARC-NVM-056 : a request between two sectors, or between the last sector and READY, or before the read back of READY, is accepted and done before the next step */
void test_a_request_between_two_steps_of_the_advance_erase_is_done_first(void)
{
    unsigned k;
    for (k = 1U; k <= (SECTORS + 1U); k++) {                          /* k steps of the erase, then a request */
        fee_t f;
        unsigned i;
        unsigned erases;
        unsigned writes;
        uint8_t buf[8];
        after_a_switch(&f, 0U);
        for (i = 0U; i < k; i++) { main_call(&f); }
        TEST_ASSERT_EQUAL_INT(FEE_BUSY_INTERNAL, fee_state(&f));
        erases = g_spy.erase_calls;
        writes = g_spy.write_calls;
        if ((k % 2U) == 0U) {
            TEST_ASSERT_TRUE(fee_write(&f, ID_C, 3U, (const uint8_t *)"xyz", 3U));
            TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
            run_job(&f);
            TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
            TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);        /* done before the next sector */
            TEST_ASSERT_EQUAL_UINT(writes + 4U, g_spy.write_calls);   /* its entry: four program calls */
        } else {
            TEST_ASSERT_TRUE(fee_read(&f, ID_B, buf, (uint16_t)sizeof buf));
            TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
            run_job(&f);
            TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
            TEST_ASSERT_EQUAL_MEMORY("abcde", buf, 5U);
            TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);
            TEST_ASSERT_EQUAL_UINT(writes, g_spy.write_calls);
        }
        run_advance(&f);                                              /* the erase goes on after the job, and ends */
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_FALSE(fee_erase_due(&f));
        TEST_ASSERT_TRUE(flash_bank_is_ready(BANK0));
        TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
        expect_both_values(&f);
        if ((k % 2U) == 0U) {
            expect_value(&f, ID_C, 3U, (const uint8_t *)"xyz", 3U);
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-056 : a save that needs a switch while the old bank is half erased erases that bank from its start for the switch, and all values stay */
void test_a_switch_in_the_middle_of_the_advance_erase_restarts_the_erase(void)
{
    fee_t f;
    unsigned i;
    unsigned ver = 1U;
    after_a_switch(&f, 0U);
    for (i = 0U; i < 10U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(10U, g_spy.erase_calls);
    while ((f.active_bank == 1) && (ver < 300U)) {                    /* saves, with a main call between them */
        ver++;
        save_saved(&f, ID_A, (uint8_t)ver, 200U);
        main_call(&f);
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    expect_saved(&f, ID_A, (uint8_t)ver, 200U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_saved(&f, ID_A, (uint8_t)ver, 200U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* @test ARC-NVM-056 : when the bank was erased in advance, a later switch makes no erase call */
/* @test ARC-NVM-054 : and that bank is used as it is: READY is good and all else is blank */
void test_a_later_switch_after_the_advance_erase_makes_no_erase_call(void)
{
    fee_t f;
    unsigned ver = 1U;
    after_a_switch(&f, 0U);
    run_advance(&f);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    check_and_begin();
    while ((f.active_bank == 1) && (ver < 300U)) {
        ver++;
        save_saved(&f, ID_A, (uint8_t)ver, 200U);
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* it switched back */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_TRUE(fee_erase_due(&f));                              /* and the bank it left is the next to erase */
    expect_saved(&f, ID_A, (uint8_t)ver, 200U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    run_advance(&f);                                                  /* the same again, the other way round */
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_TRUE(flash_bank_is_ready(BANK1));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    assert_hygiene();
}

/* The saves after a cut, until the bank switches again: the bank that was cut is erased again before it is used (a program call
 * on a word that is not erased would be a violation of the fake). Returns the last version of ID_A. */
static uint8_t saves_until_switch_back(fee_t *f, uint8_t ver)
{
    unsigned n = 0U;
    int32_t bank = f->active_bank;
    while ((f->active_bank == bank) && (n < 300U)) {
        ver++;
        save_saved(f, ID_A, ver, 200U);
        n++;
    }
    TEST_ASSERT_TRUE(f->active_bank != bank);
    return ver;
}

/* One cut at step n of the advance erase. true if the erase was not cut at all. */
static bool advance_cut_case(unsigned cfg, unsigned n)
{
    fee_t f;
    unsigned before;
    bool whole;
    uint8_t ver = 1U;
    (void)snprintf(g_ctx, sizeof g_ctx, "advance: cfg=%u cut n=%u", cfg, n);
    after_a_switch(&f, cfg);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    (void)run_advance(&f);                                            /* ends in IDLE, whole or cut */
    whole = (wflash_fake_steps() - before) <= n;
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    expect_value(&f, ID_A, 1U, D8, 8U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    /* the next switch finds the bank erased, or erases it first: a save that makes it, and one more switch after it */
    ver = saves_until_switch_back(&f, ver);
    expect_saved(&f, ID_A, ver, 200U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_saved(&f, ID_A, ver, 200U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-056 : a power cut at every step of the advance erase, in every mode of the fake: after the reset all values are correct */
/* @test ARC-NVM-054 : and the bank is erased again before it is used, unless it is ready: no word is programmed twice */
void test_a_power_cut_at_every_step_of_the_advance_erase_in_every_mode(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned n = 0U;
        while (!advance_cut_case(cfg, n)) {
            n++;
            TEST_ASSERT_TRUE(n < 500U);
        }
        TEST_ASSERT_TRUE(n > SECTORS);                                /* every sector, and READY, was cut in turn */
    }
}

/* @test ARC-NVM-057 : if the advance erase reports an error, saves go on with FEE_OK until the active bank is full */
/* @test ARC-NVM-057 : the next switch tries the erase again, and it works this time: that save ends with FEE_OK */
void test_a_failed_advance_erase_is_tried_again_by_the_next_switch(void)
{
    fee_t f;
    unsigned ver = 1U;
    unsigned i;
    unsigned erases;
    after_a_switch(&f, 0U);
    g_spy.fail_erase_at = 1U;                                         /* only the first erase call of the advance fails */
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));                              /* still not ready */
    erases = g_spy.erase_calls;
    TEST_ASSERT_EQUAL_UINT(1U, erases);
    for (i = 0U; i < 20U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);                /* not tried again by itself */
    while ((f.active_bank == 1) && (ver < 300U)) {
        ver++;
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_A, (uint8_t)ver,
                                              (const uint8_t *)"0123456789012345678901234567890123456789", 40U));
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* the switch tried the erase, and it worked */
    TEST_ASSERT_EQUAL_UINT(erases + SECTORS, g_spy.erase_calls);
    expect_value(&f, ID_A, (uint8_t)ver, (const uint8_t *)"0123456789012345678901234567890123456789", 40U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* @test ARC-NVM-057 : the erase fails again at the next switch: the save ends with FEE_FAILED, and everything can be read */
void test_a_second_failed_erase_ends_the_save_with_failed_and_everything_is_readable(void)
{
    fee_t f;
    unsigned ver = 1U;
    fee_result_t r = FEE_OK;
    unsigned erases;
    after_a_switch(&f, 0U);
    g_spy.fail_erase_from = 1U;                                       /* every erase call fails */
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    erases = g_spy.erase_calls;
    TEST_ASSERT_TRUE(erases >= 1U);
    while ((r == FEE_OK) && (ver < 300U)) {
        ver++;
        r = do_save(&f, ID_A, (uint8_t)ver, (const uint8_t *)"0123456789012345678901234567890123456789", 40U);
        if (r == FEE_OK) {
            TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);        /* no erase while the active bank has room */
        }
    }
    TEST_ASSERT_TRUE(ver > 20U);                                      /* it went on with FEE_OK first */
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, r);
    TEST_ASSERT_TRUE(g_spy.erase_calls > erases);                     /* the switch tried the erase again */
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_value(&f, ID_A, (uint8_t)(ver - 1U), (const uint8_t *)"0123456789012345678901234567890123456789", 40U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    wflash_fake_power_cycle();
    g_spy.fail_erase_from = 0U;
    start_fee(&f, FEE_READ_WRITE, true);
    expect_value(&f, ID_A, (uint8_t)(ver - 1U), (const uint8_t *)"0123456789012345678901234567890123456789", 40U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* @test ARC-NVM-057 : the same when the program call of READY reports an error: no READY, the due flag stays, saves go on, the next switch erases */
void test_a_failed_ready_after_the_advance_erase_is_the_same_as_a_failed_erase(void)
{
    fee_t f;
    unsigned ver = 1U;
    after_a_switch(&f, 0U);
    g_spy.fail_write_at = 1U;                                         /* the first program call: READY */
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    while ((f.active_bank == 1) && (ver < 300U)) {
        ver++;
        save_saved(&f, ID_A, (uint8_t)ver, 100U);
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(2U * SECTORS, g_spy.erase_calls);          /* erased again by the switch */
    expect_saved(&f, ID_A, (uint8_t)ver, 100U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* @test ARC-NVM-056 : a read back of READY that does not read READY is not a good READY: the bank stays due, and the next switch erases it */
void test_a_ready_that_does_not_read_back_good_is_not_taken_as_good(void)
{
    fee_t f;
    unsigned ver = 1U;
    after_a_switch(&f, 0U);
    g_spy.bad_read_at = 1U;                                           /* the first checked read is the read back of READY */
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(1U, g_spy.write_calls);                    /* READY was programmed */
    TEST_ASSERT_TRUE(fee_erase_due(&f));                              /* but it did not read back good */
    while ((f.active_bank == 1) && (ver < 300U)) {
        ver++;
        save_saved(&f, ID_A, (uint8_t)ver, 100U);
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(2U * SECTORS, g_spy.erase_calls);          /* the switch erased the bank again */
    expect_saved(&f, ID_A, (uint8_t)ver, 100U);
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* @test ARC-NVM-057 : a switch that starts while the erase in advance is half done ends the erase in advance: if the switch fails twice, no erase follows */
void test_no_advance_erase_follows_a_switch_that_started_during_it_and_failed(void)
{
    fee_t f;
    unsigned ver = 1U;
    unsigned i;
    unsigned erases;
    fee_result_t r = FEE_OK;
    after_a_switch(&f, 0U);
    for (i = 0U; i < 3U; i++) { main_call(&f); }                      /* the erase in advance is pending, half done */
    g_spy.fail_erase_from = g_spy.erase_calls + 1U;                   /* from here every erase fails */
    while ((r == FEE_OK) && (ver < 300U)) {                           /* no main call between the saves */
        ver++;
        r = do_save(&f, ID_A, (uint8_t)ver, (const uint8_t *)"0123456789012345678901234567890123456789", 40U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, r);                             /* the switch failed twice (ARC-NVM-055) */
    erases = g_spy.erase_calls;
    for (i = 0U; i < 30U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);                /* no erase in advance goes on after it */
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    expect_value(&f, ID_B, 2U, (const uint8_t *)"abcde", 5U);
    assert_hygiene();
}

/* ======================= the erase in advance after a start (ARC-NVM-056) ======================= */

/* @test ARC-NVM-056 : a new chip: the start formats bank 0, and the other bank gets READY in advance, as soon as erases are allowed */
/* @test ARC-NVM-016 : fee_erase_due is true after the start, and false when READY was read back */
void test_a_new_chip_gets_ready_in_bank_1(void)
{
    fee_t f;
    unsigned i;
    configure_fake(0U);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    check_and_begin();
    run_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    TEST_ASSERT_TRUE(flash_bank_is_ready(BANK1));
    for (i = 0U; i < 20U; i++) { main_call(&f); }                     /* nothing more to do */
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    save_ok(&f, ID_A, 1U, D8, 8U);
    expect_value(&f, ID_A, 1U, D8, 8U);
    assert_hygiene();
}

/* @test ARC-NVM-056 : without the permission, the start ends in IDLE and the other bank waits; read-only never erases it */
void test_the_advance_erase_after_a_start_waits_for_the_permission(void)
{
    fee_t f;
    unsigned i;
    configure_fake(0U);
    full_bank_0(1U);
    begin();
    start_fee(&f, FEE_READ_WRITE, false);
    for (i = 0U; i < 20U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls + g_spy.write_calls);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_allow_erase(&f, true);
    run_advance(&f);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_TRUE(flash_bank_is_ready(BANK1));
    expect_value(&f, ID_A, 1U, D8, 8U);
    assert_hygiene();
}

/* One reset at step n of the erase in advance after a start, then the next start finishes it. true if the erase was not cut at all. */
static bool start_cut_case(unsigned cfg, unsigned n)
{
    fee_t f;
    unsigned before;
    bool whole;
    (void)snprintf(g_ctx, sizeof g_ctx, "advance after start: cfg=%u cut n=%u", cfg, n);
    configure_fake(cfg);
    full_bank_0(1U);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    check_and_begin();
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    (void)run_advance(&f);
    whole = (wflash_fake_steps() - before) <= n;
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_value(&f, ID_A, 1U, D8, 8U);
    run_advance(&f);                                                  /* the start left the rest of the work */
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    TEST_ASSERT_FALSE_MESSAGE(fee_erase_due(&f), g_ctx);
    /* the bank that is not active: a cut that leaves a header word unsettled makes the start copy into a clean bank 1 (ARC-NVM-071) */
    TEST_ASSERT_TRUE_MESSAGE(flash_bank_is_ready((f.active_bank == 0) ? BANK1 : BANK0), g_ctx);
    expect_value(&f, ID_A, 1U, D8, 8U);
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-056 : a reset at every step of the erase in advance after a start: the next start finishes it, and all values are correct */
void test_a_reset_at_every_step_of_the_advance_erase_after_a_start_is_finished_by_the_next_start(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned n = 0U;
        while (!start_cut_case(cfg, n)) {
            n++;
            TEST_ASSERT_TRUE(n < 500U);
        }
        TEST_ASSERT_TRUE(n > SECTORS);
    }
}

/* @test ARC-NVM-056 : 12 power cycles, erases allowed only between the start and the first save: every save ends with FEE_OK over several switches */
void test_twelve_power_cycles_with_erases_only_after_the_start_never_end_a_save_with_erase_needed(void)
{
    fee_t f;
    unsigned cycle;
    unsigned s;
    unsigned ver = 0U;
    unsigned switches = 0U;
    configure_fake(0U);
    begin();
    for (cycle = 0U; cycle < 12U; cycle++) {
        int32_t bank;
        unsigned n = 0U;
        wflash_fake_power_cycle();
        new_fee_default(&f, FEE_READ_WRITE);                          /* erases are not allowed in the start */
        run_start(&f);
        fee_allow_erase(&f, true);
        while (fee_erase_due(&f) && (n < 1000U)) {                    /* the erase in advance, between the start and the first save */
            main_call(&f);
            n++;
        }
        TEST_ASSERT_FALSE(fee_erase_due(&f));
        fee_allow_erase(&f, false);
        bank = f.active_bank;
        for (s = 0U; s < 30U; s++) {
            ver++;
            TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_A, (uint8_t)ver, (const uint8_t *)"0123456789012345678901234567890123456789"
                                                  "0123456789012345678901234567890123456789"
                                                  "0123456789012345678901234567890123456789"
                                                  "0123456789012345678901234567890123456789"
                                                  "0123456789012345678901234567890123456789", 200U));
            if (f.active_bank != bank) {
                switches++;
                bank = f.active_bank;
            }
        }
        expect_value(&f, ID_A, (uint8_t)ver, (const uint8_t *)"0123456789012345678901234567890123456789"
                     "0123456789012345678901234567890123456789"
                     "0123456789012345678901234567890123456789"
                     "0123456789012345678901234567890123456789"
                     "0123456789012345678901234567890123456789", 200U);
    }
    TEST_ASSERT_TRUE(switches >= 3U);
    assert_hygiene();
}

/* @test ARC-NVM-013 : read-only never erases in advance (nothing is switched, nothing is due) */
void test_read_only_never_erases_in_advance(void)
{
    fee_t f;
    unsigned i;
    full_bank_0(1U);
    begin();
    start_fee(&f, FEE_READ_ONLY, true);
    for (i = 0U; i < 50U; i++) { main_call(&f); }
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    assert_hygiene();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_after_a_switch_the_old_bank_is_erased_one_sector_per_call_then_ready);
    RUN_TEST(test_the_advance_erase_waits_for_the_permission);
    RUN_TEST(test_a_request_between_two_steps_of_the_advance_erase_is_done_first);
    RUN_TEST(test_a_switch_in_the_middle_of_the_advance_erase_restarts_the_erase);
    RUN_TEST(test_a_later_switch_after_the_advance_erase_makes_no_erase_call);
    RUN_TEST(test_a_power_cut_at_every_step_of_the_advance_erase_in_every_mode);
    RUN_TEST(test_a_failed_advance_erase_is_tried_again_by_the_next_switch);
    RUN_TEST(test_a_second_failed_erase_ends_the_save_with_failed_and_everything_is_readable);
    RUN_TEST(test_a_failed_ready_after_the_advance_erase_is_the_same_as_a_failed_erase);
    RUN_TEST(test_read_only_never_erases_in_advance);
    RUN_TEST(test_a_ready_that_does_not_read_back_good_is_not_taken_as_good);
    RUN_TEST(test_no_advance_erase_follows_a_switch_that_started_during_it_and_failed);
    RUN_TEST(test_a_new_chip_gets_ready_in_bank_1);
    RUN_TEST(test_the_advance_erase_after_a_start_waits_for_the_permission);
    RUN_TEST(test_a_reset_at_every_step_of_the_advance_erase_after_a_start_is_finished_by_the_next_start);
    RUN_TEST(test_twelve_power_cycles_with_erases_only_after_the_start_never_end_a_save_with_erase_needed);
    RUN_TEST(test_an_entry_place_that_is_still_blank_after_a_failed_save_is_not_used_up);
    RUN_TEST(test_a_blank_check_of_the_entry_that_fails_makes_the_next_save_switch_first);
    RUN_TEST(test_an_entry_is_tried_twice_and_never_a_third_time);
    RUN_TEST(test_every_save_gets_a_second_try);
    RUN_TEST(test_a_value_taken_as_lost_in_the_first_try_only_is_not_lost_after_the_second);
    RUN_TEST(test_64_ids_with_data_and_an_invalidated_one_still_switch);
    RUN_TEST(test_data_that_fails_its_crc_is_copied_as_lost);
    RUN_TEST(test_a_lost_value_keeps_its_version_in_the_next_switch);
    RUN_TEST(test_an_entry_with_no_in_decided_is_not_copied_by_a_switch);
    RUN_TEST(test_values_of_only_ff_survive_a_switch);
    RUN_TEST(test_a_switch_keeps_every_value_for_1_10_and_64_ids);
    RUN_TEST(test_a_lost_value_is_still_lost_and_an_invalidated_one_still_no_data);
    RUN_TEST(test_a_power_cut_at_every_step_of_a_switch_in_every_mode);
    RUN_TEST(test_two_power_cuts_in_a_switch_and_in_the_start_after_it);
    RUN_TEST(test_the_permission_taken_away_between_two_sectors_ends_with_erase_needed);
    RUN_TEST(test_right_after_init_erases_are_not_allowed);
    RUN_TEST(test_saves_without_permission_end_with_erase_needed_when_the_bank_is_full);
    RUN_TEST(test_erase_due_follows_the_flash_of_the_other_bank_at_every_call);
    RUN_TEST(test_erase_due_after_the_start_for_images_of_the_other_bank);
    RUN_TEST(test_a_bank_that_is_not_ready_needs_an_erase_before_it_is_the_target);
    RUN_TEST(test_read_only_has_no_erase_due_and_never_switches);
    RUN_TEST(test_active_comes_after_every_copied_entry_was_read_back);
    RUN_TEST(test_a_failed_step_is_tried_once_more_after_one_erase);
    RUN_TEST(test_a_blank_check_that_fails_in_any_step_leaves_every_value_readable);
    RUN_TEST(test_a_second_failed_try_ends_with_failed_and_the_old_bank_stays_active);
    RUN_TEST(test_a_second_try_that_needs_an_erase_without_permission_ends_with_erase_needed);
    RUN_TEST(test_a_broken_sector_in_the_target_bank_ends_the_save_with_failed_after_the_second_try);
    RUN_TEST(test_data_of_more_than_64_ids_starts_no_switch);
    RUN_TEST(test_in_the_last_bank_no_switch_is_started);
    RUN_TEST(test_the_switch_to_the_last_bank_number_works);
    RUN_TEST(test_a_save_that_cannot_fit_even_after_a_switch_does_not_start_one);
    RUN_TEST(test_saves_go_on_across_many_switches);
    RUN_TEST(test_a_data_place_that_is_not_blank_switches_the_bank);
    RUN_TEST(test_an_invalidation_that_does_not_fit_switches_too);
    return UNITY_END();
}
