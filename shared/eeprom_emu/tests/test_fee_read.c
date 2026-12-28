/*
 * test_fee_read.c — host tests for the read job of Fee in FEE_READ_ONLY mode
 * (docs/architecture/nvm.md sections 2.2 and 4.1; ADR-0028 D3, D5, D6, D11).
 *
 * Every test builds a flash image on the work-flash fake with fee_format, starts Fee on a spy that
 * sits between Fee and the fake, and reads. The spy counts what Fee asks for; the fake counts what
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

#define BSIZE       0x2000U
#define BANK0       WF_BASE
#define BANK1       (WF_BASE + BSIZE)
#define SPARE       (WF_BASE + (2U * BSIZE))     /* the 1 KB nobody may touch */
#define HDR         48U                          /* the first entry, after the 12-word header */
#define ENTRY_BYTES 24U

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    unsigned blank_calls;
    unsigned read_calls;
    unsigned write_calls;
    unsigned erase_calls;
    unsigned cpu_read_calls;
    unsigned main_ops;          /* reads and blank checks since the last call of fee_main began */
    uint32_t max_len;           /* longest read or blank check, over the test */
    unsigned unchecked_reads;   /* a read not covered by the last blank check that said "not blank" */
    uint32_t bk_addr;
    size_t   bk_len;
    int      bk_result;
    uint32_t lo;                /* lowest address of any call since the window was opened */
    uint32_t hi;                /* highest address+length of any call since then */
} spy_t;

static spy_t    g_spy;
static unsigned g_base_steps;
static unsigned g_base_calls;

static void spy_range(uint32_t addr, size_t len)
{
    if (addr < g_spy.lo) { g_spy.lo = addr; }
    if ((addr + len) > g_spy.hi) { g_spy.hi = (uint32_t)(addr + len); }
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
}

static int spy_blank(uint32_t addr, size_t len)
{
    int r = g_wflash_fake.blank_check(addr, len);
    g_spy.blank_calls++;
    g_spy.main_ops++;
    spy_range(addr, len);
    g_spy.bk_addr = addr;
    g_spy.bk_len = len;
    g_spy.bk_result = r;
    return r;
}

static int spy_read_checked(uint32_t addr, uint8_t *dst, size_t len)
{
    g_spy.read_calls++;
    g_spy.main_ops++;
    spy_range(addr, len);
    if (!((g_spy.bk_result == 0) && (addr >= g_spy.bk_addr) &&
          ((addr + len) <= (g_spy.bk_addr + g_spy.bk_len)))) {
        g_spy.unchecked_reads++;
    }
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

static void window_open(void)
{
    g_spy.lo = 0xFFFFFFFFU;
    g_spy.hi = 0U;
}

/* After the image is built: from here on, every call is Fee's. */
static void begin(void)
{
    memset(&g_spy, 0, sizeof g_spy);
    window_open();
    g_base_steps = wflash_fake_steps();
    g_base_calls = wflash_fake_calls();
}

/* ARC-NVM-011, 013, 020: what Fee did to the flash in this test. */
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

/* Every call of the read lay inside this bank (ARC-NVM-021, 003). */
static void assert_inside(uint32_t bank)
{
    TEST_ASSERT_TRUE(g_spy.lo >= bank);
    TEST_ASSERT_TRUE(g_spy.hi <= (bank + BSIZE));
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

static uint32_t head_crc(const uint32_t w[3])
{
    uint8_t  b[12];
    uint32_t i;
    for (i = 0U; i < 12U; i++) { b[i] = (uint8_t)(w[i / 4U] >> (8U * (i % 4U))); }
    return fee_crc32(b, 12U);
}

static uint32_t g_low[2];       /* where the lowest data of each bank begins */
static uint32_t g_next[2];      /* the index of the next entry of each bank */

static unsigned bidx(uint32_t bank) { return (bank == BANK1) ? 1U : 0U; }

/* A bank that is active in the full sense (ACTIVE and DECIDED yes), still without entries. */
static void new_bank(uint32_t bank, uint32_t number)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, BSIZE, w));
    put_words(bank, w, 8U);
    put_word(bank + 32U, FEE_READY);
    put_word(bank + 36U, FEE_ACTIVE);
    put_word(bank + 40U, FEE_DECIDED_YES);
    g_low[bidx(bank)]  = BSIZE;
    g_next[bidx(bank)] = 0U;
}

static uint32_t slot_of(uint32_t bank, uint32_t index)
{
    return bank + HDR + (index * ENTRY_BYTES);
}

/* Appends an entry of kind DATA with `valid` and `decided` as given (FEE_BLANK: not programmed) and
 * a data CRC changed by `crc_flip`. Returns the address of its slot. */
static uint32_t save_marks(uint32_t bank, uint16_t id, uint8_t version, const uint8_t *data, uint16_t len,
                           uint32_t valid, uint32_t decided, uint32_t crc_flip)
{
    static uint8_t padded[FEE_MAX_LENGTH + 4U];
    uint32_t    w[4];
    fee_entry_t e;
    unsigned    b = bidx(bank);
    uint32_t    plen = fee_padded_length(len);
    uint32_t    place = g_low[b] - plen;
    uint32_t    slot = slot_of(bank, g_next[b]);
    e.block_id = id; e.version = version; e.kind = FEE_KIND_DATA; e.length = len;
    e.place = (uint16_t)place; e.data_crc = 0U;
    memset(padded, 0, sizeof padded);
    memcpy(padded, data, len);
    TEST_ASSERT_TRUE(fee_entry_build(&e, data, w));
    if (crc_flip != 0U) {
        w[2] ^= crc_flip;
        w[3] = head_crc(w);
    }
    put_words(slot, w, 4U);
    put_bytes(bank + place, padded, plen);
    if (valid != FEE_BLANK)   { put_word(slot + 16U, valid); }
    if (decided != FEE_BLANK) { put_word(slot + 20U, decided); }
    g_low[b] = place;
    g_next[b]++;
    return slot;
}

static uint32_t save(uint32_t bank, uint16_t id, uint8_t version, const uint8_t *data, uint16_t len)
{
    return save_marks(bank, id, version, data, len, fee_valid_word(id), FEE_DECIDED_YES, 0U);
}

/* An entry without data: kind LOST or INVALIDATED, complete. */
static void save_kind(uint32_t bank, uint16_t id, uint8_t version, fee_kind_t kind)
{
    uint32_t    w[4];
    fee_entry_t e;
    unsigned    b = bidx(bank);
    uint32_t    slot = slot_of(bank, g_next[b]);
    e.block_id = id; e.version = version; e.kind = kind; e.length = 0U; e.place = 0U; e.data_crc = 0U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, NULL, w));
    put_words(slot, w, 4U);
    put_word(slot + 16U, fee_valid_word(id));
    put_word(slot + 20U, FEE_DECIDED_YES);
    g_next[b]++;
}

/* An entry from raw words 0 to 2, with a good CRC in word 3 and good marks: for contents that
 * fee_entry_build would refuse. It lowers no data place. */
static void save_raw(uint32_t bank, uint16_t id, uint32_t w0, uint32_t w1, uint32_t w2)
{
    uint32_t w[4];
    unsigned b = bidx(bank);
    uint32_t slot = slot_of(bank, g_next[b]);
    w[0] = w0; w[1] = w1; w[2] = w2;
    w[3] = head_crc(w);
    put_words(slot, w, 4U);
    put_word(slot + 16U, fee_valid_word(id));
    put_word(slot + 20U, FEE_DECIDED_YES);
    g_next[b]++;
}

static void fill(uint8_t *p, uint32_t n, uint8_t seed)
{
    uint32_t i;
    for (i = 0U; i < n; i++) { p[i] = (uint8_t)(seed + (7U * i)); }
}

/* ---- running Fee ---- */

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

static void start_idle(fee_t *f)
{
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(f, &g_area, &g_spy_if, FEE_READ_ONLY));
    run_start(f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
}

/* One read, from the request to its end. */
static fee_result_t run_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    unsigned n = 0U;
    window_open();
    TEST_ASSERT_TRUE(fee_read(f, id, dst, size));
    TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(f));
    TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(f));
    while (fee_state(f) == FEE_BUSY) {
        g_spy.main_ops = 0U;
        fee_main(f);
        TEST_ASSERT_TRUE(g_spy.main_ops <= 8U);                       /* ARC-NVM-011 */
        n++;
        TEST_ASSERT_TRUE(n < 200000U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    return fee_result(f);
}

void setUp(void)
{
    wflash_fake_reset();
    begin();
}

void tearDown(void) {}

/* ================= the newest complete entry (ARC-NVM-034, 015, 012) ================= */

/* @test ARC-NVM-034 : a read returns the newest complete entry of the ID */
/* @test ARC-NVM-015 : with its version and its length in fee_info */
/* @test ARC-NVM-012 : and ends with FEE_OK */
void test_read_returns_the_newest_entry_with_version_and_length(void)
{
    fee_t f;
    uint8_t d1[4], d2[5], buf[16];
    fee_info_t info;
    fill(d1, sizeof d1, 10U);
    fill(d2, sizeof d2, 50U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, d1, 4U);
    save(BANK0, 3U, 2U, d2, 5U);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    info = fee_info(&f);
    TEST_ASSERT_EQUAL_UINT8(2U, info.version);
    TEST_ASSERT_EQUAL_UINT16(5U, info.length);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d2, buf, 5U);
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[5]);                            /* only `length` bytes are written */
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    assert_inside(BANK0);
    assert_clean();
}

/* @test ARC-NVM-034 : each ID gets its own value, and a read of one does not see another */
void test_read_gives_each_id_its_own_value(void)
{
    fee_t f;
    uint8_t da[8], db[4], buf[8];
    fill(da, sizeof da, 1U);
    fill(db, sizeof db, 99U);
    new_bank(BANK0, 3U);
    save(BANK0, 10U, 1U, da, 8U);
    save(BANK0, 11U, 4U, db, 4U);
    save(BANK0, 10U, 2U, db, 4U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 11U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(4U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT16(4U, fee_info(&f).length);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(db, buf, 4U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 10U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(2U, fee_info(&f).version);
    assert_clean();
}

/* @test ARC-NVM-034 : the active bank can be the second one */
void test_read_from_bank_1(void)
{
    fee_t f;
    uint8_t d[8], buf[8];
    fill(d, sizeof d, 3U);
    new_bank(BANK0, 2U);
    save(BANK0, 3U, 1U, d, 8U);
    new_bank(BANK1, 3U);
    save(BANK1, 3U, 7U, d, 8U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(7U, fee_info(&f).version);
    assert_inside(BANK1);
    assert_clean();
}

/* @test ARC-NVM-015 : lengths from 1 to 2048 are stored and reported, also across 32-byte steps */
void test_read_lengths_at_the_edges_and_across_steps(void)
{
    static const uint16_t lens[] = { 1U, 4U, 31U, 32U, 33U, 64U, 65U, 2047U, 2048U };
    uint32_t i;
    for (i = 0U; i < (sizeof lens / sizeof lens[0]); i++) {
        fee_t f;
        static uint8_t d[FEE_MAX_LENGTH];
        static uint8_t buf[FEE_MAX_LENGTH + 4U];
        wflash_fake_reset();
        fill(d, lens[i], (uint8_t)i);
        new_bank(BANK0, 3U);
        save(BANK0, 9U, (uint8_t)(i + 1U), d, lens[i]);
        begin();
        start_idle(&f);
        memset(buf, 0xAA, sizeof buf);
        TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 9U, buf, (uint16_t)FEE_MAX_LENGTH));
        TEST_ASSERT_EQUAL_UINT16(lens[i], fee_info(&f).length);
        TEST_ASSERT_EQUAL_UINT8((uint8_t)(i + 1U), fee_info(&f).version);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(d, buf, lens[i]);
        TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[lens[i]]);
        assert_inside(BANK0);
        assert_clean();
    }
}

/* @test ARC-NVM-034 : a value whose bytes are all 0xFF reads back as itself */
void test_read_value_of_all_ones(void)
{
    fee_t f;
    uint8_t d[8], buf[8];
    memset(d, 0xFF, sizeof d);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, d, 8U);
    begin();
    start_idle(&f);
    memset(buf, 0U, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, buf, 8U);
    assert_clean();
}

/* ================= entries that are not complete (ARC-NVM-034) ================= */

/* @test ARC-NVM-034 : an entry with neither a good VALID nor a good DECIDED is ignored */
void test_entry_without_valid_and_decided_is_ignored(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, FEE_BLANK, FEE_BLANK, 0U);   /* cut before VALID */
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(1U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(old_v, buf, 4U);
    assert_clean();
}

/* @test ARC-NVM-034 : a VALID that is not 0xC0DE, with DECIDED blank, is not good */
void test_entry_with_a_wrong_valid_is_ignored(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, 0x12340000U, FEE_BLANK, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(1U, fee_info(&f).version);
    assert_clean();
}

/* @test ARC-NVM-034 : a VALID that names another ID is not good */
void test_entry_with_the_valid_of_another_id_is_ignored(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, fee_valid_word(4U), FEE_BLANK, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(1U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 4U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-034 : an entry with a no in DECIDED is ignored, also with a good VALID */
void test_entry_with_no_in_decided_is_ignored(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, fee_valid_word(3U), FEE_DECIDED_NO, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(1U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(old_v, buf, 4U);
    assert_clean();
}

/* @test ARC-NVM-034 : a no in DECIDED wins also over a good VALID that is missing */
void test_entry_with_no_in_decided_and_no_valid_is_ignored(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, FEE_BLANK, FEE_DECIDED_NO, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(1U, fee_info(&f).version);
    assert_clean();
}

/* @test ARC-NVM-034 : a yes in DECIDED is enough, without VALID */
void test_a_yes_in_decided_alone_makes_the_entry_complete(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, FEE_BLANK, FEE_DECIDED_YES, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(2U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(new_v, buf, 4U);
    assert_clean();
}

/* @test ARC-NVM-034 : a good VALID is enough, without DECIDED */
void test_a_good_valid_alone_makes_the_entry_complete(void)
{
    fee_t f;
    uint8_t old_v[4], new_v[4], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 4U);
    save_marks(BANK0, 3U, 2U, new_v, 4U, fee_valid_word(3U), FEE_BLANK, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(2U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(new_v, buf, 4U);
    assert_clean();
}

/* @test ARC-NVM-034 : an incomplete entry of an ID that has no other entry gives FEE_NO_DATA */
void test_an_incomplete_only_entry_is_no_data(void)
{
    fee_t f;
    uint8_t d[4], buf[8];
    fill(d, sizeof d, 1U);
    new_bank(BANK0, 3U);
    save_marks(BANK0, 3U, 1U, d, 4U, FEE_BLANK, FEE_BLANK, 0U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* ================= a damaged current value is lost, never the older one (ARC-NVM-035) ================= */

/* @test ARC-NVM-035 : a damaged data word of the newest entry gives FEE_LOST, not the older value */
void test_damaged_data_is_lost_never_the_older_value(void)
{
    fee_t f;
    uint8_t old_v[8], new_v[8], buf[8];
    uint32_t slot;
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 8U);
    slot = save(BANK0, 3U, 2U, new_v, 8U);
    (void)slot;
    wflash_fake_decay_word(BANK0 + (BSIZE - 16U) + 4U);               /* the second word of the newest data */
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_INT(FEE_LOST, fee_result(&f));
    assert_inside(BANK0);
    assert_clean();
}

/* @test ARC-NVM-035 : data that reads but does not match its CRC gives FEE_LOST as well */
void test_data_with_a_wrong_crc_is_lost(void)
{
    fee_t f;
    uint8_t old_v[8], new_v[8], buf[8];
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 8U);
    save_marks(BANK0, 3U, 2U, new_v, 8U, fee_valid_word(3U), FEE_DECIDED_YES, 0x00010000U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-035 : a data word that cannot be read in the middle of a long value gives FEE_LOST */
void test_damaged_word_in_a_long_value_is_lost(void)
{
    fee_t f;
    static uint8_t d[200];
    static uint8_t buf[200];
    fill(d, sizeof d, 5U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, d, 200U);
    wflash_fake_decay_word(BANK0 + (BSIZE - 200U) + 100U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-035 : a damaged word 1 of the newest entry gives FEE_LOST, not the older value */
void test_damaged_entry_word_is_lost_never_the_older_value(void)
{
    fee_t f;
    uint8_t old_v[8], new_v[8], buf[8];
    uint32_t slot;
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 8U);
    slot = save(BANK0, 3U, 2U, new_v, 8U);
    wflash_fake_decay_word(slot + 4U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-035 : the same for each of the words 0 to 3, one at a time */
void test_each_damaged_head_word_is_lost(void)
{
    uint32_t word;
    for (word = 0U; word < 4U; word++) {
        fee_t f;
        uint8_t old_v[8], new_v[8], buf[8];
        uint32_t slot;
        wflash_fake_reset();
        fill(old_v, sizeof old_v, 1U);
        fill(new_v, sizeof new_v, 2U);
        new_bank(BANK0, 3U);
        save(BANK0, 3U, 1U, old_v, 8U);
        slot = save(BANK0, 3U, 2U, new_v, 8U);
        wflash_fake_decay_word(slot + (4U * word));
        begin();
        start_idle(&f);
        TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
        assert_clean();
    }
}

/* @test ARC-NVM-035 : a newest entry of kind LOST gives FEE_LOST, not the older value */
void test_an_entry_of_kind_lost_is_lost(void)
{
    fee_t f;
    uint8_t old_v[8], buf[8];
    fill(old_v, sizeof old_v, 1U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 1U, old_v, 8U);
    save_kind(BANK0, 3U, 1U, FEE_KIND_LOST);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-035 : a damaged OLDER entry does not matter when a newer one is good */
void test_a_damaged_older_entry_does_not_matter(void)
{
    fee_t f;
    uint8_t old_v[8], new_v[8], buf[8];
    uint32_t slot;
    fill(old_v, sizeof old_v, 1U);
    fill(new_v, sizeof new_v, 2U);
    new_bank(BANK0, 3U);
    slot = save(BANK0, 3U, 1U, old_v, 8U);
    save(BANK0, 3U, 2U, new_v, 8U);
    wflash_fake_decay_word(slot + 8U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(2U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(new_v, buf, 8U);
    assert_clean();
}

/* @test ARC-NVM-034 : a damaged entry in the middle does not hide the entries after it */
void test_a_damaged_entry_in_the_middle_hides_nobody(void)
{
    fee_t f;
    uint8_t da[8], db[8], dc[8], buf[8];
    uint32_t slot;
    fill(da, sizeof da, 1U);
    fill(db, sizeof db, 2U);
    fill(dc, sizeof dc, 3U);
    new_bank(BANK0, 3U);
    save(BANK0, 1U, 1U, da, 8U);
    slot = save(BANK0, 2U, 1U, db, 8U);
    save(BANK0, 3U, 1U, dc, 8U);
    wflash_fake_decay_word(slot + 4U);                                /* the middle one: words 0 to 3 */
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(dc, buf, 8U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 1U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(da, buf, 8U);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 2U, buf, (uint16_t)sizeof buf));   /* its own ID is lost */
    assert_clean();
}

/* @test ARC-NVM-034 : an entry in the middle whose slot cannot be checked does not hide those after it */
void test_an_entry_with_a_bad_mark_in_the_middle_hides_nobody(void)
{
    fee_t f;
    uint8_t da[8], db[8], buf[8];
    uint32_t slot;
    fill(da, sizeof da, 1U);
    fill(db, sizeof db, 2U);
    new_bank(BANK0, 3U);
    slot = save(BANK0, 1U, 1U, da, 8U);
    save(BANK0, 2U, 1U, db, 8U);
    wflash_fake_decay_word(slot + 16U);                               /* VALID of the first one */
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 2U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(db, buf, 8U);
    assert_clean();
}

/* ================= impossible content with good checksums (ARC-NVM-021) ================= */

/* The entry 0 is a good value of ID 5 (data at 0x1FF8). Entry 1 is the one under test: words 0 to 3
 * with a good CRC and good marks, but this content. The result must be FEE_LOST (never the value of
 * entry 0), and no call may leave the bank. */
static void expect_impossible_is_lost(uint32_t bank, uint32_t w0, uint32_t w1, uint32_t w2)
{
    fee_t f;
    uint8_t d[8], buf[64];
    if (bank == BANK1) {
        new_bank(BANK0, 2U);
    }
    new_bank(bank, 3U);
    fill(d, sizeof d, 1U);
    save(bank, 5U, 1U, d, 8U);
    save_raw(bank, 5U, w0, w1, w2);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_LOST, run_read(&f, 5U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    assert_inside(bank);
    assert_clean();
}

#define W0(len, id)              ((uint32_t)(len) | ((uint32_t)(id) << 16))
#define W1(place, ver, kind)     ((uint32_t)(place) | ((uint32_t)(ver) << 16) | ((uint32_t)(kind) << 24))

/* @test ARC-NVM-021 : data that starts before the end of its entry (inside the entry 1: 0x48..0x60) */
void test_impossible_data_before_the_end_of_the_entry(void)
{
    expect_impossible_is_lost(BANK0, W0(4U, 5U), W1(0x50U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : data that starts inside the bank header */
void test_impossible_data_inside_the_header(void)
{
    expect_impossible_is_lost(BANK0, W0(4U, 5U), W1(0x10U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : data that ends behind the bank (last bank, so behind it is the spare flash) */
void test_impossible_data_behind_the_end_of_the_bank(void)
{
    expect_impossible_is_lost(BANK1, W0(8U, 5U), W1(0x1FFCU, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : data that overlaps the data of a good entry before it */
void test_impossible_data_overlapping_a_good_entry(void)
{
    expect_impossible_is_lost(BANK0, W0(16U, 5U), W1(0x1FF0U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : data that is not on a word boundary */
void test_impossible_data_not_on_a_word_boundary(void)
{
    expect_impossible_is_lost(BANK0, W0(4U, 5U), W1(0x1F00U + 1U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : a length of 0 for data */
void test_impossible_length_0(void)
{
    expect_impossible_is_lost(BANK0, W0(0U, 5U), W1(0x1F00U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : a length above 2048 for data (the place is otherwise fine) */
void test_impossible_length_2049(void)
{
    expect_impossible_is_lost(BANK0, W0(2049U, 5U), W1(0x1000U, 2U, 1U), 0x11111111U);
}

/* @test ARC-NVM-021 : an unknown kind */
void test_impossible_unknown_kind(void)
{
    expect_impossible_is_lost(BANK0, W0(4U, 5U), W1(0x1F00U, 2U, 9U), 0x11111111U);
}

/* @test ARC-NVM-021 : a kind without data that still carries a length */
void test_impossible_invalidated_with_a_length(void)
{
    expect_impossible_is_lost(BANK0, W0(4U, 5U), W1(0U, 2U, 3U), 0U);
}

/* ================= a value that does not fit (FEE_TOO_SMALL) ================= */

/* @test ARC-NVM-012 : a value longer than `size` gives FEE_TOO_SMALL with its length, dst untouched */
void test_a_value_longer_than_size_is_too_small(void)
{
    fee_t f;
    uint8_t d[12], buf[16];
    fee_info_t info;
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 12U);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_TOO_SMALL, run_read(&f, 3U, buf, 8U));
    info = fee_info(&f);
    TEST_ASSERT_EQUAL_UINT16(12U, info.length);
    TEST_ASSERT_EQUAL_UINT8(6U, info.version);
    {
        uint8_t all_aa[16];
        memset(all_aa, 0xAA, sizeof all_aa);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(all_aa, buf, sizeof buf);       /* dst is untouched, also past `size` */
    }
    assert_clean();
}

/* @test ARC-NVM-012 : one byte too few is too small, the exact size is enough */
void test_the_size_boundary(void)
{
    fee_t f;
    uint8_t d[12], buf[16];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 12U);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_TOO_SMALL, run_read(&f, 3U, buf, 11U));
    TEST_ASSERT_EQUAL_UINT16(12U, fee_info(&f).length);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, 12U));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, buf, 12U);
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[12]);
    assert_clean();
}

/* @test ARC-NVM-012 : a size of 0 asks for the length: FEE_TOO_SMALL, nothing written */
void test_size_0_reports_the_length(void)
{
    fee_t f;
    uint8_t d[5], buf[4];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 5U);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_TOO_SMALL, run_read(&f, 3U, buf, 0U));
    TEST_ASSERT_EQUAL_UINT16(5U, fee_info(&f).length);
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    assert_clean();
}

/* ================= no data (FEE_NO_DATA) ================= */

/* @test ARC-NVM-012 : an ID that was never saved gives FEE_NO_DATA, and info is cleared */
void test_an_id_never_saved_is_no_data(void)
{
    fee_t f;
    uint8_t d[12], buf[16];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 12U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_TOO_SMALL, run_read(&f, 3U, buf, 4U));  /* info now says 6 and 12 */
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 4U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT16(0U, fee_info(&f).length);
    TEST_ASSERT_EQUAL_UINT8(0U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    assert_clean();
}

/* @test ARC-NVM-034 : an ID that was invalidated gives FEE_NO_DATA, not the value before */
void test_an_invalidated_id_is_no_data(void)
{
    fee_t f;
    uint8_t d[8], buf[8];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    save_kind(BANK0, 3U, 6U, FEE_KIND_INVALIDATED);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-034 : a value saved again after its invalidation is current again */
void test_a_value_saved_after_an_invalidation_is_current(void)
{
    fee_t f;
    uint8_t d[8], e[8], buf[8];
    fill(d, sizeof d, 7U);
    fill(e, sizeof e, 8U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    save_kind(BANK0, 3U, 6U, FEE_KIND_INVALIDATED);
    save(BANK0, 3U, 7U, e, 8U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_UINT8(7U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(e, buf, 8U);
    assert_clean();
}

/* @test ARC-NVM-034 : a new chip gives FEE_NO_DATA for every ID, with no read of blank flash */
void test_a_new_chip_gives_no_data_for_every_id(void)
{
    fee_t f;
    uint8_t buf[8];
    uint16_t ids[] = { 0U, 1U, 3U, 255U, 256U, 0xFFFFU };
    uint32_t i;
    start_idle(&f);
    for (i = 0U; i < (sizeof ids / sizeof ids[0]); i++) {
        memset(buf, 0xAA, sizeof buf);
        TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, ids[i], buf, (uint16_t)sizeof buf));
        TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    }
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.read_calls);
    assert_clean();
}

/* @test ARC-NVM-034 : an active bank without entries gives FEE_NO_DATA as well */
void test_an_empty_active_bank_gives_no_data(void)
{
    fee_t f;
    uint8_t buf[8];
    new_bank(BANK1, 3U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* ================= many IDs (ARC-NVM-053) ================= */

/* The value of ID `id` in save number `round`: 4 bytes, so 200 of them fit in a bank of 8 KB. */
static void value_of(uint16_t id, uint8_t round, uint8_t out[4])
{
    out[0] = (uint8_t)id;
    out[1] = (uint8_t)(id >> 8);
    out[2] = round;
    out[3] = (uint8_t)(0xA5U ^ id);
}

/* @test ARC-NVM-053 : with 65 different IDs (one more than the index holds), each is read correctly */
void test_65_ids_are_all_read_correctly(void)
{
    fee_t f;
    uint8_t v[4], buf[8];
    uint16_t k;
    new_bank(BANK0, 3U);
    for (k = 0U; k < 65U; k++) {
        value_of((uint16_t)(100U + (7U * k)), 1U, v);
        save(BANK0, (uint16_t)(100U + (7U * k)), 1U, v, 4U);
    }
    for (k = 0U; k < 65U; k++) {                                      /* a newer save of each */
        value_of((uint16_t)(100U + (7U * k)), 2U, v);
        save(BANK0, (uint16_t)(100U + (7U * k)), 2U, v, 4U);
    }
    begin();
    start_idle(&f);
    for (k = 0U; k < 65U; k++) {
        uint16_t id = (uint16_t)(100U + (7U * k));
        value_of(id, 2U, v);
        TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, id, buf, (uint16_t)sizeof buf));
        TEST_ASSERT_EQUAL_UINT8(2U, fee_info(&f).version);
        TEST_ASSERT_EQUAL_UINT16(4U, fee_info(&f).length);
        TEST_ASSERT_EQUAL_UINT8_ARRAY(v, buf, 4U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 99U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 100U + (7U * 65U), buf, (uint16_t)sizeof buf));
    assert_inside(BANK0);
    assert_clean();
}

/* @test ARC-NVM-053 : with 200 different IDs, each is read correctly, and an unknown one is NO_DATA */
void test_200_ids_are_all_read_correctly(void)
{
    fee_t f;
    uint8_t v[4], buf[8];
    uint16_t k;
    new_bank(BANK1, 3U);
    for (k = 0U; k < 200U; k++) {
        value_of((uint16_t)(1000U + (3U * k)), 1U, v);
        save(BANK1, (uint16_t)(1000U + (3U * k)), 1U, v, 4U);
    }
    begin();
    start_idle(&f);
    for (k = 0U; k < 200U; k++) {
        uint16_t id = (uint16_t)(1000U + (3U * k));
        value_of(id, 1U, v);
        TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, id, buf, (uint16_t)sizeof buf));
        TEST_ASSERT_EQUAL_UINT8_ARRAY(v, buf, 4U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 1001U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_INT(FEE_NO_DATA, run_read(&f, 5U, buf, (uint16_t)sizeof buf));
    assert_inside(BANK1);
    assert_clean();
}

/* ================= one job at a time (ARC-NVM-010) ================= */

/* @test ARC-NVM-010 : while a read is pending every request is refused, and the read ends as without them */
void test_requests_are_refused_while_a_read_is_pending(void)
{
    fee_t f;
    uint8_t d[8], other[8], buf[8], again[8];
    const uint8_t src[4] = { 1U, 2U, 3U, 4U };
    unsigned i;
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    save(BANK0, 4U, 1U, d, 8U);
    begin();
    start_idle(&f);
    memset(buf, 0xAA, sizeof buf);
    memset(other, 0xBB, sizeof other);
    TEST_ASSERT_TRUE(fee_read(&f, 3U, buf, (uint16_t)sizeof buf));
    for (i = 0U; i < 3U; i++) {                                       /* before and between the steps */
        TEST_ASSERT_FALSE(fee_read(&f, 4U, other, (uint16_t)sizeof other));
        TEST_ASSERT_FALSE(fee_write(&f, 3U, 1U, src, 4U));
        TEST_ASSERT_FALSE(fee_invalidate(&f, 3U));
        TEST_ASSERT_FALSE(fee_clear(&f));
        TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(&f));
        TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(&f));
        g_spy.main_ops = 0U;
        fee_main(&f);
        TEST_ASSERT_TRUE(g_spy.main_ops <= 8U);
    }
    while (fee_state(&f) == FEE_BUSY) {
        TEST_ASSERT_FALSE(fee_read(&f, 4U, other, (uint16_t)sizeof other));
        g_spy.main_ops = 0U;
        fee_main(&f);
        TEST_ASSERT_TRUE(g_spy.main_ops <= 8U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    TEST_ASSERT_EQUAL_UINT8(6U, fee_info(&f).version);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(d, buf, 8U);
    TEST_ASSERT_EQUAL_HEX8(0xBBU, other[0]);                          /* the refused read wrote nothing */
    /* the same read, with no request in between, ends the same way */
    memset(again, 0xAA, sizeof again);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, again, (uint16_t)sizeof again));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(buf, again, 8U);
    assert_clean();
}

/* @test ARC-NVM-010 : once the read has ended, the next request is accepted; write, invalidate and clear stay refused */
void test_requests_after_a_read(void)
{
    fee_t f;
    uint8_t d[8], buf[8];
    const uint8_t src[4] = { 1U, 2U, 3U, 4U };
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_FALSE(fee_write(&f, 3U, 1U, src, 4U));                /* read-only mode: nothing is written */
    TEST_ASSERT_FALSE(fee_invalidate(&f, 3U));
    TEST_ASSERT_FALSE(fee_clear(&f));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));                    /* a refused request changes nothing */
    assert_clean();
}

/* @test ARC-NVM-010 : a read without a buffer is refused and changes nothing */
void test_a_read_without_a_buffer_is_refused(void)
{
    fee_t f;
    uint8_t d[8];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    begin();
    start_idle(&f);
    TEST_ASSERT_FALSE(fee_read(&f, 3U, NULL, 8U));
    TEST_ASSERT_FALSE(fee_read(NULL, 3U, d, 8U));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    assert_clean();
}

/* @test ARC-NVM-010 : a read before the start has finished is refused, and the start goes on */
void test_a_read_during_the_start_is_refused(void)
{
    fee_t f;
    uint8_t d[8], buf[8];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 8U);
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_ONLY));
    memset(buf, 0xAA, sizeof buf);
    TEST_ASSERT_FALSE(fee_read(&f, 3U, buf, (uint16_t)sizeof buf));
    g_spy.main_ops = 0U;
    fee_main(&f);
    TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
    TEST_ASSERT_FALSE(fee_read(&f, 3U, buf, (uint16_t)sizeof buf));
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    TEST_ASSERT_EQUAL_HEX8(0xAAU, buf[0]);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    assert_clean();
}

/* @test ARC-NVM-010 : in BROKEN a read is refused too */
void test_a_read_in_broken_is_refused(void)
{
    fee_t f;
    uint8_t buf[8];
    new_bank(BANK0, 3U);
    new_bank(BANK1, 3U);                                              /* the same number twice */
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_ONLY));
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    TEST_ASSERT_FALSE(fee_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    assert_clean();
}

/* ================= the flash is never changed (ARC-NVM-013) ================= */

/* @test ARC-NVM-013 : whatever the reads find, in unstable flash, nothing is erased or programmed */
void test_reads_never_change_flash_whatever_they_find(void)
{
    uint32_t seed;
    for (seed = 1U; seed <= 6U; seed++) {
        fee_t f;
        uint8_t d[8], buf[8];
        uint32_t slot;
        uint16_t id;
        wflash_fake_reset();
        wflash_fake_set_torn_mode(WF_TORN_UNSTABLE);
        wflash_fake_set_seed(seed);
        fill(d, sizeof d, (uint8_t)seed);
        new_bank(BANK0, 3U);
        save(BANK0, 1U, 1U, d, 8U);
        slot = save(BANK0, 2U, 1U, d, 8U);
        save(BANK0, 3U, 1U, d, 8U);
        wflash_fake_decay_word(slot + 4U);
        wflash_fake_decay_word(slot + 20U);
        wflash_fake_decay_word(BANK0 + (BSIZE - 8U));
        wflash_fake_power_cycle();
        begin();
        start_idle(&f);
        for (id = 1U; id <= 4U; id++) {
            fee_result_t r = run_read(&f, id, buf, (uint16_t)sizeof buf);
            TEST_ASSERT_TRUE((r == FEE_OK) || (r == FEE_LOST) || (r == FEE_NO_DATA));
        }
        assert_inside(BANK0);
        assert_clean();
    }
}

/* @test ARC-NVM-020 : every read of the flash follows a blank check that said "not blank" */
void test_reads_only_where_not_blank(void)
{
    fee_t f;
    uint8_t d[40], buf[40];
    fill(d, sizeof d, 7U);
    new_bank(BANK0, 3U);
    save(BANK0, 3U, 6U, d, 40U);
    begin();
    start_idle(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, run_read(&f, 3U, buf, (uint16_t)sizeof buf));
    TEST_ASSERT_TRUE(g_spy.read_calls > 0U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);
    assert_clean();
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_read_returns_the_newest_entry_with_version_and_length);
    RUN_TEST(test_read_gives_each_id_its_own_value);
    RUN_TEST(test_read_from_bank_1);
    RUN_TEST(test_read_lengths_at_the_edges_and_across_steps);
    RUN_TEST(test_read_value_of_all_ones);
    RUN_TEST(test_entry_without_valid_and_decided_is_ignored);
    RUN_TEST(test_entry_with_a_wrong_valid_is_ignored);
    RUN_TEST(test_entry_with_the_valid_of_another_id_is_ignored);
    RUN_TEST(test_entry_with_no_in_decided_is_ignored);
    RUN_TEST(test_entry_with_no_in_decided_and_no_valid_is_ignored);
    RUN_TEST(test_a_yes_in_decided_alone_makes_the_entry_complete);
    RUN_TEST(test_a_good_valid_alone_makes_the_entry_complete);
    RUN_TEST(test_an_incomplete_only_entry_is_no_data);
    RUN_TEST(test_damaged_data_is_lost_never_the_older_value);
    RUN_TEST(test_data_with_a_wrong_crc_is_lost);
    RUN_TEST(test_damaged_word_in_a_long_value_is_lost);
    RUN_TEST(test_damaged_entry_word_is_lost_never_the_older_value);
    RUN_TEST(test_each_damaged_head_word_is_lost);
    RUN_TEST(test_an_entry_of_kind_lost_is_lost);
    RUN_TEST(test_a_damaged_older_entry_does_not_matter);
    RUN_TEST(test_a_damaged_entry_in_the_middle_hides_nobody);
    RUN_TEST(test_an_entry_with_a_bad_mark_in_the_middle_hides_nobody);
    RUN_TEST(test_impossible_data_before_the_end_of_the_entry);
    RUN_TEST(test_impossible_data_inside_the_header);
    RUN_TEST(test_impossible_data_behind_the_end_of_the_bank);
    RUN_TEST(test_impossible_data_overlapping_a_good_entry);
    RUN_TEST(test_impossible_data_not_on_a_word_boundary);
    RUN_TEST(test_impossible_length_0);
    RUN_TEST(test_impossible_length_2049);
    RUN_TEST(test_impossible_unknown_kind);
    RUN_TEST(test_impossible_invalidated_with_a_length);
    RUN_TEST(test_a_value_longer_than_size_is_too_small);
    RUN_TEST(test_the_size_boundary);
    RUN_TEST(test_size_0_reports_the_length);
    RUN_TEST(test_an_id_never_saved_is_no_data);
    RUN_TEST(test_an_invalidated_id_is_no_data);
    RUN_TEST(test_a_value_saved_after_an_invalidation_is_current);
    RUN_TEST(test_a_new_chip_gives_no_data_for_every_id);
    RUN_TEST(test_an_empty_active_bank_gives_no_data);
    RUN_TEST(test_65_ids_are_all_read_correctly);
    RUN_TEST(test_200_ids_are_all_read_correctly);
    RUN_TEST(test_requests_are_refused_while_a_read_is_pending);
    RUN_TEST(test_requests_after_a_read);
    RUN_TEST(test_a_read_without_a_buffer_is_refused);
    RUN_TEST(test_a_read_during_the_start_is_refused);
    RUN_TEST(test_a_read_in_broken_is_refused);
    RUN_TEST(test_reads_never_change_flash_whatever_they_find);
    RUN_TEST(test_reads_only_where_not_blank);
    return UNITY_END();
}
