/*
 * test_fee_clear.c — host tests for fee_clear, the only way out of BROKEN (docs/architecture/nvm.md
 * section 5.3; ADR-0028 D15; ARC-NVM-064, ARC-NVM-065; REQ-NVM-019, REQ-NVM-017).
 *
 * Every test works on the work-flash fake, with a spy between Fee and the fake. In every test
 * (assert_hygiene): no CPU read, no call outside the area, no reprogrammed word, a read only where a
 * blank check said "not blank", no call in the spare 1 KB. One call of fee_main makes at most one
 * erase or program call, or at most 8 reads and blank checks of at most 32 bytes (main_call).
 *
 * What fee_clear does when it ends (the contract these tests hold it to):
 *   FEE_OK            the area is formatted like a new chip: state FEE_IDLE, every ID gives FEE_NO_DATA.
 *   FEE_ERASE_NEEDED  erases are not allowed. At the start of the job nothing is changed and the state is
 *                     the one from before. If the permission is taken away between two sectors, the area
 *                     is half erased: the state is FEE_BROKEN, and fee_clear may be called again.
 *   FEE_FAILED        an erase or a program call reported an error: the state is FEE_BROKEN, and
 *                     fee_clear may be called again.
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
#define SECTORS     (BSIZE / WF_SECTOR_SIZE)
#define ID_A        3U
#define ID_B        4U
#define ID_C        7U

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    unsigned blank_calls;
    unsigned read_calls;
    unsigned write_calls;
    unsigned erase_calls;
    unsigned cpu_read_calls;
    unsigned outside_calls;     /* a program or erase outside the two banks */
    uint32_t max_len;
    unsigned unchecked_reads;
    uint32_t bk_addr;
    size_t   bk_len;
    int      bk_result;
    unsigned fail_erase_at;     /* the nth erase returns -1 and erases nothing; 0 = never */
    unsigned corrupt_write_at;  /* the nth program call returns 0 but programs the bytes with the first one changed; 0 = never */
    unsigned lose_write_at;     /* the nth program call returns 0 and programs nothing; 0 = never */
} spy_t;

static spy_t g_spy;

static int spy_blank(uint32_t addr, size_t len)
{
    int r;
    g_spy.blank_calls++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    r = g_wflash_fake.blank_check(addr, len);
    g_spy.bk_addr = addr;
    g_spy.bk_len = len;
    g_spy.bk_result = r;
    return r;
}

static int spy_read_checked(uint32_t addr, uint8_t *dst, size_t len)
{
    g_spy.read_calls++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    if (!((g_spy.bk_result == 0) && (addr >= g_spy.bk_addr) &&
          ((addr + len) <= (g_spy.bk_addr + g_spy.bk_len)))) {
        g_spy.unchecked_reads++;
    }
    return g_wflash_fake.read_checked(addr, dst, len);
}

static bool in_area(uint32_t addr, size_t len)
{
    return (addr >= BANK0) && ((addr + len) <= (BANK0 + (2U * BSIZE)));
}

static int spy_write(uint32_t addr, const uint8_t *src, size_t len)
{
    g_spy.write_calls++;
    if (!in_area(addr, len)) { g_spy.outside_calls++; }
    if ((g_spy.lose_write_at != 0U) && (g_spy.write_calls == g_spy.lose_write_at)) {
        return 0;
    }
    if ((g_spy.corrupt_write_at != 0U) && (g_spy.write_calls == g_spy.corrupt_write_at)) {
        uint8_t bad[64];
        TEST_ASSERT_TRUE(len <= sizeof bad);
        memcpy(bad, src, len);
        bad[0] = (uint8_t)(bad[0] ^ 0x5AU);
        return g_wflash_fake.write(addr, bad, len);
    }
    return g_wflash_fake.write(addr, src, len);
}

static int spy_erase(uint32_t addr)
{
    g_spy.erase_calls++;
    if (!in_area(addr, WF_SECTOR_SIZE)) { g_spy.outside_calls++; }
    if ((g_spy.fail_erase_at != 0U) && (g_spy.erase_calls == g_spy.fail_erase_at)) {
        return -1;
    }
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

/* From here on, every call is Fee's. The injections are off. */
static void begin(void)
{
    memset(&g_spy, 0, sizeof g_spy);
}

static unsigned all_calls(void)
{
    return g_spy.blank_calls + g_spy.read_calls + g_spy.write_calls + g_spy.erase_calls;
}

/* ARC-NVM-002, 011, 020: what Fee did to the flash since begin(). */
static void assert_hygiene(void)
{
    unsigned s;
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_out_of_range());
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.outside_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_TRUE(g_spy.max_len <= 32U);
    for (s = 0U; s < 8U; s++) {
        TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_sector_calls(SPARE + (s * WF_SECTOR_SIZE)));
    }
}

static void check_and_begin(void)
{
    assert_hygiene();
    begin();
}

/* ---- flash images, written straight into the fake ---- */

static uint32_t word_of(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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

/* A bank with a header (number, size BSIZE) and only the marks that are not FEE_BLANK. */
static void bank_with(uint32_t addr, uint32_t number, uint32_t ready, uint32_t active, uint32_t decided)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, BSIZE, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
    if ((decided == FEE_DECIDED_YES) || (decided == FEE_DECIDED_NO)) {
        put_word(addr + 44U, decided);
    }
}

/* A complete entry of at most 8 bytes of data at entry index `index`, data at `place`. */
static void add_data_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                           uint16_t len, uint16_t place)
{
    uint32_t w[4];
    uint8_t padded[8] = { 0U };
    fee_entry_t e;
    uint32_t slot = bank + 48U + (index * 24U);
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

/* A header with a good CRC and another format ("FEE2"). */
static void other_format_header(uint32_t addr)
{
    uint32_t w[8];
    uint8_t b[12];
    uint32_t i;
    TEST_ASSERT_TRUE(fee_header_build(1U, BSIZE, w));
    w[0] = 0x46454532U;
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

static const uint8_t D5[5] = { 1U, 2U, 3U, 4U, 5U };

/* The images a clear has to get out of. */
typedef enum {
    IMG_NORMAL = 0,         /* a started area with three values */
    IMG_NO_ACTIVE,          /* both banks have entries, and no bank is active: BROKEN (ARC-NVM-061) */
    IMG_OTHER_BANK0,        /* a newer format in bank 0 */
    IMG_OTHER_BANK1,        /* a newer format in bank 1 */
    IMG_OTHER_BOTH,         /* a newer format in both */
    IMG_COUNT
} image_t;

static bool image_is_broken(image_t img)
{
    return img != IMG_NORMAL;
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

static void run_start(fee_t *f)
{
    unsigned n = 0U;
    while ((fee_state(f) == FEE_STARTING) && (n < 40000U)) {
        main_call(f);
        n++;
    }
    TEST_ASSERT_TRUE(fee_state(f) != FEE_STARTING);
}

/* A job of read or save: it ends in IDLE. */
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

/* fee_clear is accepted, and runs until the job is over. Returns its result. */
static fee_result_t do_clear(fee_t *f)
{
    unsigned n = 0U;
    TEST_ASSERT_TRUE(fee_clear(f));
    TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(f));
    TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(f));
    while ((fee_state(f) == FEE_BUSY) && (n < 40000U)) {
        main_call(f);
        n++;
    }
    TEST_ASSERT_TRUE(fee_state(f) != FEE_BUSY);
    TEST_ASSERT_TRUE(fee_result(f) != FEE_PENDING);
    return fee_result(f);
}

static void new_fee(fee_t *f, fee_mode_t mode, bool allow)
{
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(f, &g_area, &g_spy_if, mode));
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(f));
    fee_allow_erase(f, allow);
}

static void start_fee(fee_t *f, fee_mode_t mode, bool allow)
{
    new_fee(f, mode, allow);
    run_start(f);
}

static void fill(uint8_t *p, uint32_t n, uint8_t seed)
{
    uint32_t i;
    for (i = 0U; i < n; i++) { p[i] = (uint8_t)(seed + (7U * i) + 1U); }
}

/* The value of an ID that a test saved: the data comes from the version and the ID alone. */
static void value_of(uint16_t id, uint8_t version, uint16_t len, uint8_t *out)
{
    fill(out, len, (uint8_t)((id * 5U) + version));
}

static fee_result_t do_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    TEST_ASSERT_TRUE(fee_read(f, id, dst, size));
    run_job(f);
    return fee_result(f);
}

static void expect_result(fee_t *f, uint16_t id, fee_result_t want)
{
    uint8_t buf[64];
    TEST_ASSERT_EQUAL_INT(want, do_read(f, id, buf, (uint16_t)sizeof buf));
}

static void expect_saved(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t d[64];
    uint8_t buf[64];
    fee_info_t info;
    value_of(id, version, len, d);
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(f, id, buf, (uint16_t)sizeof buf));
    info = fee_info(f);
    TEST_ASSERT_EQUAL_UINT8(version, info.version);
    TEST_ASSERT_EQUAL_UINT16(len, info.length);
    TEST_ASSERT_EQUAL_MEMORY(d, buf, len);
}

static fee_result_t do_save(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t d[64];
    value_of(id, version, len, d);
    TEST_ASSERT_TRUE(fee_write(f, id, version, d, len));
    run_job(f);
    return fee_result(f);
}

static void save_saved(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(f, id, version, len));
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

/* Builds the image, and starts Fee in writing mode with erases allowed (the fake is reset first). */
static void image_and_start(fee_t *f, image_t img)
{
    wflash_fake_reset();
    if (img == IMG_NORMAL) {
        begin();
        start_fee(f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
        save_saved(f, ID_A, 1U, 20U);
        save_saved(f, ID_B, 2U, 9U);
        save_saved(f, ID_C, 3U, 33U);
        save_saved(f, ID_A, 4U, 21U);
    } else {
        if (img == IMG_NO_ACTIVE) {
            bank_with(BANK0, 3U, FEE_READY, FEE_BLANK, FEE_BLANK);
            bank_with(BANK1, 4U, FEE_READY, FEE_BLANK, FEE_BLANK);
            add_data_entry(BANK0, 0U, ID_A, 2U, D5, 5U, 0x1FF8U);
            add_data_entry(BANK1, 0U, ID_B, 1U, D5, 5U, 0x1FF8U);
        } else if (img == IMG_OTHER_BANK0) {
            other_format_header(BANK0);
        } else if (img == IMG_OTHER_BANK1) {
            other_format_header(BANK1);
        } else {
            other_format_header(BANK0);
            other_format_header(BANK1);
        }
        begin();
        start_fee(f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(f));
    }
}

/* After a clear that ended with FEE_OK: a new chip, and a save and a read work, also after a reset. */
static void expect_cleared_and_works(fee_t *f)
{
    fee_t g;
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(f));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    expect_result(f, ID_A, FEE_NO_DATA);
    expect_result(f, ID_B, FEE_NO_DATA);
    expect_result(f, ID_C, FEE_NO_DATA);
    expect_result(f, 1000U, FEE_NO_DATA);
    save_saved(f, ID_B, 9U, 17U);
    expect_saved(f, ID_B, 9U, 17U);
    expect_result(f, ID_A, FEE_NO_DATA);
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&g, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&g));
    expect_saved(&g, ID_B, 9U, 17U);
    expect_result(&g, ID_A, FEE_NO_DATA);
    expect_result(&g, ID_C, FEE_NO_DATA);
    save_saved(&g, ID_C, 1U, 5U);
    expect_saved(&g, ID_C, 1U, 5U);
    assert_hygiene();
}

/* ======================= the ways out of each state ======================= */

/* @test ARC-NVM-064 : from a normal area with data, fee_clear ends with FEE_OK, every ID gives FEE_NO_DATA, a save and a read work */
/* @test ARC-NVM-064 : and it erases both banks, every sector once, and formats bank 0 with number 1 */
void test_clear_of_a_normal_area_with_data(void)
{
    fee_t f;
    unsigned s;
    unsigned before[2U * SECTORS];
    image_and_start(&f, IMG_NORMAL);
    for (s = 0U; s < (2U * SECTORS); s++) { before[s] = wflash_fake_erase_count(BANK0 + (s * WF_SECTOR_SIZE)); }
    check_and_begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    for (s = 0U; s < (2U * SECTORS); s++) {
        TEST_ASSERT_EQUAL_UINT(before[s] + 1U, wflash_fake_erase_count(BANK0 + (s * WF_SECTOR_SIZE)));
    }
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    expect_cleared_and_works(&f);
}

/* @test ARC-NVM-064 : from each state a clear ends with FEE_OK: no active bank with entries, a newer format in one bank or in both */
void test_clear_of_every_broken_area(void)
{
    unsigned img;
    for (img = (unsigned)IMG_NO_ACTIVE; img < (unsigned)IMG_COUNT; img++) {
        fee_t f;
        image_and_start(&f, (image_t)img);
        check_and_begin();
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_clear(&f), "clear of a broken image");
        expect_cleared_and_works(&f);
    }
}

/* @test ARC-NVM-064 : a clear may follow a clear, and a clear from a started new chip (erase in advance still to do) works */
void test_clear_twice_and_from_a_new_chip(void)
{
    fee_t f;
    begin();
    start_fee(&f, FEE_READ_WRITE, true);                              /* a new chip, formatted */
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    expect_cleared_and_works(&f);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_saved(&f, ID_A, 2U, 8U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    expect_cleared_and_works(&f);
}

/* @test ARC-NVM-064 : after a clear the bank that is not active is made ready in advance, like after a switch */
void test_clear_leaves_the_other_bank_ready(void)
{
    fee_t f;
    unsigned n = 0U;
    image_and_start(&f, IMG_OTHER_BOTH);
    check_and_begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    while (fee_erase_due(&f) && (n < 1000U)) { main_call(&f); n++; }
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    {
        uint8_t b[4];
        TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(BANK1 + 32U, b, 4U));
        TEST_ASSERT_EQUAL_HEX32(FEE_READY, word_of(b));
    }
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(BANK1 + 36U, BSIZE - 36U));
    assert_hygiene();
}

/* ======================= refused requests ======================= */

/* @test ARC-NVM-064 : in read-only mode fee_clear is refused, also in BROKEN, and changes nothing */
void test_clear_is_refused_in_read_only_mode(void)
{
    unsigned img;
    for (img = 0U; img < (unsigned)IMG_COUNT; img++) {
        fee_t f;
        fee_t w;
        unsigned steps;
        image_and_start(&w, (image_t)img);                            /* the image, through a writer */
        begin();
        start_fee(&f, FEE_READ_ONLY, true);
        steps = wflash_fake_steps();
        TEST_ASSERT_EQUAL_INT(image_is_broken((image_t)img) ? FEE_BROKEN : FEE_IDLE, fee_state(&f));
        {
            fee_state_t st = fee_state(&f);
            fee_result_t rs = fee_result(&f);
            unsigned calls = all_calls();
            TEST_ASSERT_FALSE(fee_clear(&f));
            TEST_ASSERT_EQUAL_INT(st, fee_state(&f));
            TEST_ASSERT_EQUAL_INT(rs, fee_result(&f));
            fee_main(&f);
            TEST_ASSERT_EQUAL_UINT(calls, all_calls());
        }
        TEST_ASSERT_EQUAL_UINT(steps, wflash_fake_steps());
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
        assert_hygiene();
    }
}

/* @test ARC-NVM-064 : while the start is running fee_clear is refused, and changes nothing */
void test_clear_is_refused_while_starting(void)
{
    fee_t f;
    unsigned i;
    image_and_start(&f, IMG_NORMAL);
    begin();
    new_fee(&f, FEE_READ_WRITE, true);
    for (i = 0U; (i < 30U) && (fee_state(&f) == FEE_STARTING); i++) {
        unsigned calls = all_calls();
        TEST_ASSERT_FALSE(fee_clear(&f));
        TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
        TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
        TEST_ASSERT_EQUAL_UINT(calls, all_calls());
        main_call(&f);
    }
    TEST_ASSERT_TRUE(i >= 10U);                                       /* it was refused in the middle of the start */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    run_start(&f);
    expect_saved(&f, ID_A, 4U, 21U);                                  /* nothing was cleared */
    assert_hygiene();
}

/* @test ARC-NVM-064 : during a job (a read, a save) fee_clear is refused, and changes nothing; the job ends as it would */
void test_clear_is_refused_during_a_job(void)
{
    fee_t f;
    uint8_t buf[64];
    uint8_t d[64];
    unsigned i;
    image_and_start(&f, IMG_NORMAL);
    check_and_begin();
    /* a read */
    TEST_ASSERT_TRUE(fee_read(&f, ID_A, buf, (uint16_t)sizeof buf));
    for (i = 0U; i < 4U; i++) {
        unsigned calls = all_calls();
        TEST_ASSERT_FALSE(fee_clear(&f));
        TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
        TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(&f));
        TEST_ASSERT_EQUAL_UINT(calls, all_calls());
        main_call(&f);
    }
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    /* a save */
    value_of(ID_C, 7U, 12U, d);
    TEST_ASSERT_TRUE(fee_write(&f, ID_C, 7U, d, 12U));
    for (i = 0U; i < 4U; i++) {
        unsigned calls = all_calls();
        TEST_ASSERT_FALSE(fee_clear(&f));
        TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
        TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(&f));
        TEST_ASSERT_EQUAL_UINT(calls, all_calls());
        main_call(&f);
    }
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    expect_saved(&f, ID_C, 7U, 12U);
    expect_saved(&f, ID_A, 4U, 21U);                                  /* nothing was cleared */
    /* and during a clear, a second one is refused too */
    TEST_ASSERT_TRUE(fee_clear(&f));
    main_call(&f);
    {
        unsigned calls = all_calls();
        TEST_ASSERT_FALSE(fee_clear(&f));
        TEST_ASSERT_EQUAL_UINT(calls, all_calls());
        TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
    }
    assert_hygiene();
}

/* ======================= no permission to erase (ARC-NVM-064, REQ-NVM-017) ======================= */

/* @test ARC-NVM-064 : while erases are not allowed a clear ends with FEE_ERASE_NEEDED, the fake counts no erase and no program call,
 * and nothing is changed: the state is the one from before, the values are still there */
/* @test ARC-NVM-014 : and with the permission the same request works */
void test_clear_without_permission_ends_with_erase_needed_and_changes_nothing(void)
{
    unsigned img;
    for (img = 0U; img < (unsigned)IMG_COUNT; img++) {
        fee_t f;
        fee_state_t before;
        unsigned steps;
        image_and_start(&f, (image_t)img);
        before = fee_state(&f);
        fee_allow_erase(&f, false);
        check_and_begin();
        steps = wflash_fake_steps();
        TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_clear(&f));
        TEST_ASSERT_EQUAL_INT(before, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
        TEST_ASSERT_EQUAL_UINT(steps, wflash_fake_steps());
        if (img == (unsigned)IMG_NORMAL) {
            expect_saved(&f, ID_A, 4U, 21U);
            expect_saved(&f, ID_B, 2U, 9U);
            expect_saved(&f, ID_C, 3U, 33U);
        }
        fee_main(&f);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
        check_and_begin();
        fee_allow_erase(&f, true);
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
        expect_cleared_and_works(&f);
    }
}

/* @test ARC-NVM-064 : right after fee_init erases are not allowed: a clear after the start of such a Fee ends with FEE_ERASE_NEEDED */
void test_clear_right_after_init_has_no_permission(void)
{
    fee_t f;
    image_and_start(&f, IMG_NORMAL);
    begin();
    new_fee(&f, FEE_READ_WRITE, false);                               /* the start needs no erase here */
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_clear(&f));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
    expect_saved(&f, ID_A, 4U, 21U);
    assert_hygiene();
}

/* @test ARC-NVM-064 : the permission taken away between two sectors ends with FEE_ERASE_NEEDED, no more erase follows, the area is BROKEN
 * until a clear is called again with the permission */
void test_permission_taken_away_in_the_middle_of_a_clear(void)
{
    fee_t f;
    unsigned n = 0U;
    unsigned erases;
    image_and_start(&f, IMG_NORMAL);
    check_and_begin();
    TEST_ASSERT_TRUE(fee_clear(&f));
    while ((g_spy.erase_calls < 70U) && (n < 5000U)) { main_call(&f); n++; }
    TEST_ASSERT_EQUAL_UINT(70U, g_spy.erase_calls);
    fee_allow_erase(&f, false);
    n = 0U;
    while ((fee_state(&f) == FEE_BUSY) && (n < 500U)) { main_call(&f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, fee_result(&f));
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    erases = g_spy.erase_calls;
    TEST_ASSERT_EQUAL_UINT(70U, erases);
    fee_main(&f);
    TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);
    fee_allow_erase(&f, true);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    expect_cleared_and_works(&f);
}

/* ======================= errors ======================= */

/* @test ARC-NVM-064 : an erase that reports an error ends the clear with FEE_FAILED, the state is BROKEN, and a later clear works */
void test_an_erase_error_ends_the_clear_with_failed(void)
{
    static const unsigned at[] = { 1U, 2U, 63U, 64U, 65U, 100U, 2U * SECTORS };
    unsigned i;
    for (i = 0U; i < (sizeof at / sizeof at[0]); i++) {
        fee_t f;
        image_and_start(&f, IMG_NORMAL);
        check_and_begin();
        g_spy.fail_erase_at = at[i];
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_FAILED, do_clear(&f), "the nth erase fails");
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(at[i], g_spy.erase_calls);             /* it stopped at the error */
        {
            unsigned erases = g_spy.erase_calls;
            fee_main(&f);
            TEST_ASSERT_EQUAL_UINT(erases, g_spy.erase_calls);
        }
        check_and_begin();
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
        expect_cleared_and_works(&f);
    }
}

/* @test ARC-NVM-064 : a sector that can't be erased, in either bank, ends the clear with FEE_FAILED, and after the repair a clear works */
void test_a_broken_sector_ends_the_clear_with_failed(void)
{
    static const uint32_t secs[] = { BANK0, BANK0 + (7U * WF_SECTOR_SIZE), BANK1, BANK1 + (9U * WF_SECTOR_SIZE) };
    unsigned i;
    for (i = 0U; i < (sizeof secs / sizeof secs[0]); i++) {
        fee_t f;
        image_and_start(&f, IMG_NORMAL);
        check_and_begin();
        wflash_fake_break_erase(secs[i], 1);
        TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_clear(&f));
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        wflash_fake_break_erase(secs[i], 0);
        check_and_begin();
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
        expect_cleared_and_works(&f);
    }
}

/* ======================= power cut ======================= */

/* One cut of a clear at step n. true if the clear was not cut at all. */
static bool clear_cut_case(unsigned cfg, unsigned n, char *ctx)
{
    fee_t f;
    unsigned before;
    bool whole;
    fee_result_t r;
    (void)snprintf(ctx, 64U, "clear: cfg=%u cut n=%u", cfg, n);
    configure_fake(cfg);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), ctx);
    save_saved(&f, ID_A, 1U, 20U);
    save_saved(&f, ID_B, 2U, 9U);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    r = do_clear(&f);
    whole = (wflash_fake_steps() - before) <= n;
    if (!whole) {
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_FAILED, r, ctx);            /* the cut is an error of the flash */
    }
    wflash_fake_power_cycle();
    check_and_begin();
    /* after the reset, clear called again ends with FEE_OK and the area works (in the writing mode the start may
     * format or erase by itself; it never clears a BROKEN area, so the request is still needed) */
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_TRUE_MESSAGE((fee_state(&f) == FEE_IDLE) || (fee_state(&f) == FEE_BROKEN), ctx);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_clear(&f), ctx);
    expect_cleared_and_works(&f);
    return whole;
}

/* @test ARC-NVM-064 : a power cut at every step of a clear, in every mode of the fake: after the reset, fee_clear called again ends with FEE_OK and the area works */
void test_a_power_cut_at_every_step_of_a_clear_in_every_mode(void)
{
    unsigned cfg;
    char ctx[64];
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned n = 0U;
        while (!clear_cut_case(cfg, n, ctx)) {
            n++;
            TEST_ASSERT_TRUE(n < 400U);
        }
        TEST_ASSERT_TRUE(n > (2U * SECTORS));                         /* every erase and the format were cut in turn */
    }
}

/* @test ARC-NVM-064 : the same from the images that were BROKEN: a cut at every step, after the reset a clear ends with FEE_OK */
void test_a_power_cut_in_a_clear_of_a_broken_area(void)
{
    unsigned img;
    for (img = (unsigned)IMG_NO_ACTIVE; img < (unsigned)IMG_COUNT; img++) {
        unsigned cfg;
        for (cfg = 0U; cfg < 4U; cfg++) {
            unsigned n;
            for (n = 0U; n < 150U; n += 3U) {
                fee_t f;
                wflash_fake_reset();
                wflash_fake_set_torn_mode((wf_torn_mode_t)cfg);
                if (img == (unsigned)IMG_NO_ACTIVE) {
                    bank_with(BANK0, 3U, FEE_READY, FEE_BLANK, FEE_BLANK);
                    bank_with(BANK1, 4U, FEE_READY, FEE_BLANK, FEE_BLANK);
                    add_data_entry(BANK0, 0U, ID_A, 2U, D5, 5U, 0x1FF8U);
                    add_data_entry(BANK1, 0U, ID_B, 1U, D5, 5U, 0x1FF8U);
                } else if (img == (unsigned)IMG_OTHER_BANK0) {
                    other_format_header(BANK0);
                } else if (img == (unsigned)IMG_OTHER_BANK1) {
                    other_format_header(BANK1);
                } else {
                    other_format_header(BANK0);
                    other_format_header(BANK1);
                }
                begin();
                start_fee(&f, FEE_READ_WRITE, true);
                TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
                wflash_fake_fail_after((int)n);
                (void)do_clear(&f);
                wflash_fake_power_cycle();
                check_and_begin();
                start_fee(&f, FEE_READ_WRITE, true);
                TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
                expect_cleared_and_works(&f);
            }
        }
    }
}

/* ======================= what the clear leaves in the RAM of Fee, and in the flash ======================= */

/* A word of the flash, as it is (the fake's own read, not Fee's). */
static uint32_t flash_word(uint32_t addr)
{
    uint8_t b[4];
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(addr, b, 4U));
    return word_of(b);
}

/* @test ARC-NVM-064 : after a clear the header of bank 0 is the one of a new chip: READY, ACTIVE, DECIDED yes, and SETTLED yes (ARC-NVM-066, 073) */
void test_clear_programs_settled_like_a_new_chip(void)
{
    fee_t f;
    uint8_t clear_hdr[48];
    uint8_t new_hdr[48];
    image_and_start(&f, IMG_OTHER_BOTH);
    check_and_begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    TEST_ASSERT_EQUAL_HEX32(FEE_READY, flash_word(BANK0 + 32U));
    TEST_ASSERT_EQUAL_HEX32(FEE_ACTIVE, flash_word(BANK0 + 36U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, flash_word(BANK0 + 40U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, flash_word(BANK0 + 44U));       /* SETTLED */
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(BANK0, clear_hdr, 48U));
    /* and the same 48 bytes as the first format of a new chip */
    wflash_fake_reset();
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(0, g_wflash_fake.read_checked(BANK0, new_hdr, 48U));
    TEST_ASSERT_EQUAL_MEMORY(new_hdr, clear_hdr, 48U);
    assert_hygiene();
}

/* @test ARC-NVM-064 : a program call that reports success but leaves another value, or nothing, in any of the 5 steps of the format,
 * ends the clear with FEE_FAILED and BROKEN: a wrong read back is never taken as good. A later clear works. */
void test_a_wrong_read_back_in_the_format_ends_the_clear_with_failed(void)
{
    unsigned kind;
    unsigned n;
    for (kind = 0U; kind < 2U; kind++) {
        for (n = 1U; n <= 5U; n++) {
            fee_t f;
            char ctx[64];
            image_and_start(&f, IMG_NORMAL);
            check_and_begin();
            if (kind == 0U) { g_spy.corrupt_write_at = n; } else { g_spy.lose_write_at = n; }
            (void)snprintf(ctx, sizeof ctx, "kind=%u program call n=%u", kind, n);
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_FAILED, do_clear(&f), ctx);
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_BROKEN, fee_state(&f), ctx);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(n, g_spy.write_calls, ctx);      /* it stopped at the bad read back */
            check_and_begin();
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_clear(&f), ctx);
            expect_cleared_and_works(&f);
        }
    }
}

/* @test ARC-NVM-064 : a clear forgets the IDs of the index: after it, saves of one new ID until the bank switches; the old IDs still
 * give FEE_NO_DATA, and the new bank has no entry for them (also after a reset) */
void test_clear_resets_the_index(void)
{
    fee_t f;
    unsigned i = 0U;
    image_and_start(&f, IMG_NORMAL);                                  /* ID_A, ID_B, ID_C saved */
    save_saved(&f, 20U, 1U, 11U);
    save_saved(&f, 21U, 1U, 12U);
    check_and_begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    while ((f.active_bank == 0) && (i < 300U)) {
        save_saved(&f, 100U, (uint8_t)(1U + (i % 200U)), 60U);
        i++;
    }
    TEST_ASSERT_TRUE(i < 300U);
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(2U, f.entry_count);                      /* ID 100 copied, and the save that switched */
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(BANK1 + 48U + (2U * 24U), 24U));
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_result(&f, ID_B, FEE_NO_DATA);
    expect_result(&f, ID_C, FEE_NO_DATA);
    expect_result(&f, 20U, FEE_NO_DATA);
    expect_result(&f, 21U, FEE_NO_DATA);
    wflash_fake_power_cycle();
    check_and_begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(2U, f.entry_count);
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_result(&f, 21U, FEE_NO_DATA);
    assert_hygiene();
}

static uint8_t g_big[2048];

/* @test ARC-NVM-064 : a clear of a nearly full bank: a save that fits only in an empty bank makes no switch after it */
void test_clear_resets_the_lowest_data(void)
{
    fee_t f;
    image_and_start(&f, IMG_NORMAL);
    memset(g_big, 0xA5, sizeof g_big);
    /* three saves of 2000 bytes: the data of bank 0 now begins near 2200; another 2048 bytes don't fit there */
    TEST_ASSERT_TRUE(fee_write(&f, 40U, 1U, g_big, 2000U));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    TEST_ASSERT_TRUE(fee_write(&f, 41U, 1U, g_big, 2000U));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    TEST_ASSERT_TRUE(fee_write(&f, 42U, 1U, g_big, 2000U));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* no switch so far */
    check_and_begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    check_and_begin();
    TEST_ASSERT_TRUE(fee_write(&f, 43U, 1U, g_big, 2048U));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* it fits in the empty bank: no switch */
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    assert_hygiene();
}

/* ======================= fee_clear in the erase in advance (ARC-NVM-064) ======================= */

/* A started new chip with one value saved, and the erase in advance of bank 1 stopped between two sectors (BUSY_INTERNAL). */
static void start_in_the_erase_in_advance(fee_t *f)
{
    unsigned n = 0U;
    wflash_fake_reset();
    begin();
    start_fee(f, FEE_READ_WRITE, true);
    value_of(ID_A, 1U, 20U, g_big);
    TEST_ASSERT_TRUE(fee_write(f, ID_A, 1U, g_big, 20U));
    while ((fee_state(f) == FEE_BUSY) && (n < 2000U)) { main_call(f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(f));
    TEST_ASSERT_TRUE(fee_erase_due(f));
    n = 0U;
    while (((fee_state(f) != FEE_BUSY_INTERNAL) || (g_spy.erase_calls < 3U)) && (n < 2000U)) { main_call(f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_BUSY_INTERNAL, fee_state(f));
    TEST_ASSERT_TRUE(g_spy.erase_calls >= 3U);
    TEST_ASSERT_TRUE(fee_erase_due(f));
}

/* @test ARC-NVM-064 : between two sectors of the erase in advance, with the permission, fee_clear is accepted and ends with FEE_OK */
void test_clear_in_the_erase_in_advance_with_permission(void)
{
    fee_t f;
    start_in_the_erase_in_advance(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_clear(&f));
    expect_cleared_and_works(&f);
}

/* @test ARC-NVM-064 : between two sectors of the erase in advance, without the permission, fee_clear is accepted and ends with
 * FEE_ERASE_NEEDED: no erase, no program call, the state is the one from before and the erase in advance is still due; the value is
 * there, and with the permission the erase in advance goes on */
void test_clear_in_the_erase_in_advance_without_permission(void)
{
    fee_t f;
    unsigned n = 0U;
    uint8_t buf[64];
    start_in_the_erase_in_advance(&f);
    fee_allow_erase(&f, false);
    check_and_begin();
    TEST_ASSERT_TRUE(fee_clear(&f));
    TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
    while ((fee_state(&f) == FEE_BUSY) && (n < 100U)) { main_call(&f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, fee_result(&f));
    TEST_ASSERT_EQUAL_INT(FEE_BUSY_INTERNAL, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_main(&f);                                                     /* no permission: the erase waits */
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(&f, ID_A, buf, (uint16_t)sizeof buf));   /* nothing was cleared */
    fee_allow_erase(&f, true);
    n = 0U;
    while (fee_erase_due(&f) && (n < 1000U)) { main_call(&f); n++; }
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(&f, ID_A, buf, (uint16_t)sizeof buf));
    assert_hygiene();
}

/* ======================= Fee never clears by itself (ARC-NVM-065) ======================= */

/* @test ARC-NVM-065 : no start erases or formats a BROKEN area, with erases allowed, and the fake counts no call outside the area */
/* @test ARC-NVM-065 : fee_main in BROKEN, any number of calls, changes nothing either */
void test_no_start_clears_a_broken_area(void)
{
    unsigned img;
    for (img = (unsigned)IMG_NO_ACTIVE; img < (unsigned)IMG_COUNT; img++) {
        fee_t f;
        unsigned steps;
        unsigned i;
        unsigned s;
        unsigned erases[2U * SECTORS];
        wflash_fake_reset();
        if (img == (unsigned)IMG_NO_ACTIVE) {
            bank_with(BANK0, 3U, FEE_READY, FEE_BLANK, FEE_BLANK);
            bank_with(BANK1, 4U, FEE_READY, FEE_BLANK, FEE_BLANK);
            add_data_entry(BANK0, 0U, ID_A, 2U, D5, 5U, 0x1FF8U);
            add_data_entry(BANK1, 0U, ID_B, 1U, D5, 5U, 0x1FF8U);
        } else if (img == (unsigned)IMG_OTHER_BANK0) {
            other_format_header(BANK0);
        } else if (img == (unsigned)IMG_OTHER_BANK1) {
            other_format_header(BANK1);
        } else {
            other_format_header(BANK0);
            other_format_header(BANK1);
        }
        for (s = 0U; s < (2U * SECTORS); s++) { erases[s] = wflash_fake_erase_count(BANK0 + (s * WF_SECTOR_SIZE)); }
        steps = wflash_fake_steps();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        for (i = 0U; i < 100U; i++) { main_call(&f); }
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        TEST_ASSERT_EQUAL_UINT(steps, wflash_fake_steps());
        for (s = 0U; s < (2U * SECTORS); s++) {
            TEST_ASSERT_EQUAL_UINT(erases[s], wflash_fake_erase_count(BANK0 + (s * WF_SECTOR_SIZE)));
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-065 : a normal area with data is never cleared by a start, not after any number of starts and resets */
void test_no_start_clears_a_normal_area(void)
{
    fee_t f;
    unsigned i;
    image_and_start(&f, IMG_NORMAL);
    for (i = 0U; i < 3U; i++) {
        wflash_fake_power_cycle();
        check_and_begin();
        start_fee(&f, FEE_READ_WRITE, true);
        expect_saved(&f, ID_A, 4U, 21U);
        expect_saved(&f, ID_B, 2U, 9U);
        expect_saved(&f, ID_C, 3U, 33U);
    }
    assert_hygiene();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_clear_of_a_normal_area_with_data);
    RUN_TEST(test_clear_of_every_broken_area);
    RUN_TEST(test_clear_twice_and_from_a_new_chip);
    RUN_TEST(test_clear_leaves_the_other_bank_ready);
    RUN_TEST(test_clear_is_refused_in_read_only_mode);
    RUN_TEST(test_clear_is_refused_while_starting);
    RUN_TEST(test_clear_is_refused_during_a_job);
    RUN_TEST(test_clear_without_permission_ends_with_erase_needed_and_changes_nothing);
    RUN_TEST(test_clear_right_after_init_has_no_permission);
    RUN_TEST(test_permission_taken_away_in_the_middle_of_a_clear);
    RUN_TEST(test_an_erase_error_ends_the_clear_with_failed);
    RUN_TEST(test_a_broken_sector_ends_the_clear_with_failed);
    RUN_TEST(test_a_power_cut_at_every_step_of_a_clear_in_every_mode);
    RUN_TEST(test_a_power_cut_in_a_clear_of_a_broken_area);
    RUN_TEST(test_clear_programs_settled_like_a_new_chip);
    RUN_TEST(test_a_wrong_read_back_in_the_format_ends_the_clear_with_failed);
    RUN_TEST(test_clear_resets_the_index);
    RUN_TEST(test_clear_resets_the_lowest_data);
    RUN_TEST(test_clear_in_the_erase_in_advance_with_permission);
    RUN_TEST(test_clear_in_the_erase_in_advance_without_permission);
    RUN_TEST(test_no_start_clears_a_broken_area);
    RUN_TEST(test_no_start_clears_a_normal_area);
    return UNITY_END();
}
