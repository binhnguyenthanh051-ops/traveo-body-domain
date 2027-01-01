/*
 * test_fee_write.c — host tests for the writing mode of Fee: the first format of a new chip, the
 * entries that decide whether an area holds data, a save and an invalidation
 * (docs/architecture/nvm.md sections 2.2, 5.1 and 5.3; ADR-0028 D2, D3, D4, D6, D10).
 *
 * Every test works on the work-flash fake, with a spy between Fee and the fake. The spy logs every
 * call (kind, address, length), can fail the nth blank check or program, and can flip a bit of the
 * nth checked read. In every test (assert_hygiene): no CPU read, no call outside the area, no
 * reprogrammed word (counted by the fake), a read only where a blank check said "not blank", and
 * no call at all in the spare 1 KB. One call of fee_main makes at most one erase or program call,
 * or at most 8 reads and blank checks of at most 32 bytes (main_call).
 *
 * A step of a save that fails before VALID is good gives the entry *no* in DECIDED, and the save goes on in
 * the other bank (the second try, ARC-NVM-043): a switch, tested in test_fee_switch.c. Here the tests of the
 * first try: what the entry in the old bank holds, and that a second try that fails too leaves the old value.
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
#define ENTRY0      48U                          /* the first entry, after the 12-word header */
#define ENTRY_BYTES 24U
#define SECTORS     (BSIZE / WF_SECTOR_SIZE)
#define ID_A        3U
#define ID_B        4U
#define ID_C        7U

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    char     op;            /* 'B' blank check, 'R' checked read, 'W' write, 'E' erase */
    uint32_t addr;
    uint32_t len;
    uint32_t word0;         /* of a write: its first word */
} call_t;

#define LOG_MAX 6000U

typedef struct {
    unsigned blank_calls;
    unsigned read_calls;
    unsigned write_calls;
    unsigned erase_calls;
    unsigned cpu_read_calls;
    uint32_t max_len;           /* longest read or blank check */
    unsigned unchecked_reads;   /* a read not covered by the last blank check that said "not blank" */
    uint32_t bk_addr;
    size_t   bk_len;
    int      bk_result;
    unsigned log_n;
    unsigned log_over;
    unsigned fail_blank_at;     /* the nth blank check (counted since begin) returns -1; 0 = never */
    unsigned fail_write_at;     /* the nth write returns -1 and programs nothing */
    unsigned bad_read_at;       /* the nth checked read returns data with one bit flipped */
    unsigned fail_write_from;   /* the nth write and every one after it returns -1 and programs nothing */
    unsigned err_idx;          /* log index of the failed blank check */
    bool     err_set;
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
        g_spy.err_idx = g_spy.log_n;
        g_spy.err_set = true;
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

/* What the spy saw of the program and erase calls since index `from`. */
static unsigned count_ops(char op, unsigned from)
{
    unsigned i;
    unsigned n = 0U;
    for (i = from; (i < g_spy.log_n); i++) {
        if (g_log[i].op == op) { n++; }
    }
    return n;
}

/* ARC-NVM-002, 011, 020: what Fee did to the flash in this test. */
static void assert_hygiene(void)
{
    unsigned s;
    unsigned i;
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.cpu_read_calls);
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());   /* 0 reprogrammed words */
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_out_of_range());
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.unchecked_reads);
    TEST_ASSERT_TRUE(g_spy.max_len <= 32U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.log_over);
    for (s = 0U; s < 8U; s++) {                                       /* the spare 1 KB */
        TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_sector_calls(SPARE + (s * WF_SECTOR_SIZE)));
    }
    for (i = 0U; i < g_spy.log_n; i++) {                              /* writes and erases stay in the banks */
        if ((g_log[i].op == 'W') || (g_log[i].op == 'E')) {
            TEST_ASSERT_TRUE((g_log[i].addr >= BANK0) && ((g_log[i].addr + g_log[i].len) <= (BANK0 + (2U * BSIZE))));
        }
    }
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

/* A bank header with its marks. `settled` is word 11 (ARC-NVM-073). */
static void bank_with_s(uint32_t addr, uint32_t number, uint32_t size, uint32_t ready, uint32_t active,
                        uint32_t decided, uint32_t settled)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, size, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
    if (settled != FEE_BLANK) { put_word(addr + 44U, settled); }
}

/* The usual image: a decision that is given (yes or no) is settled too, as a finished format or switch leaves it. */
static void bank_with(uint32_t addr, uint32_t number, uint32_t size, uint32_t ready, uint32_t active,
                      uint32_t decided)
{
    bank_with_s(addr, number, size, ready, active, decided,
                ((decided == FEE_DECIDED_YES) || (decided == FEE_DECIDED_NO)) ? decided : FEE_BLANK);
}

static uint32_t slot_of(uint32_t bank, uint32_t index)
{
    return bank + ENTRY0 + (index * ENTRY_BYTES);
}

/* Words 0 to 3 of a data entry (data of at most 8 bytes is written too if `with_data`). */
static void add_head(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                     uint16_t len, uint16_t place, bool with_data)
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
    if (with_data) { put_bytes(bank + place, padded, fee_padded_length(len)); }
}

/* A complete entry: head, data, VALID and DECIDED yes. */
static void add_data_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                           uint16_t len, uint16_t place)
{
    add_head(bank, index, id, version, data, len, place, true);
    put_word(slot_of(bank, index) + 16U, fee_valid_word(id));
    put_word(slot_of(bank, index) + 20U, FEE_DECIDED_YES);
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

static void fill(uint8_t *p, uint32_t n, uint8_t seed)
{
    uint32_t i;
    for (i = 0U; i < n; i++) { p[i] = (uint8_t)(seed + (7U * i) + 1U); }
}

/* ---- running Fee ---- */

/* One call of fee_main, and what it may do at most (ARC-NVM-011). */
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

/* The start, bounded: true if it ended. */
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
    TEST_ASSERT_TRUE(run_start_max(f, 20000U));
}

static void run_job(fee_t *f)
{
    unsigned n = 0U;
    while (((fee_state(f) == FEE_BUSY) || (fee_state(f) == FEE_BUSY_INTERNAL)) && (n < 20000U)) {
        main_call(f);
        n++;
    }
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    TEST_ASSERT_TRUE(fee_result(f) != FEE_PENDING);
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
    TEST_ASSERT_EQUAL_INT(FEE_BUSY, fee_state(f));
    TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(f));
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

/* After the image is built, nothing of it may count. */
static void configure_fake(unsigned cfg)
{
    wflash_fake_reset();
    if (cfg < 4U) {
        wflash_fake_set_torn_mode((wf_torn_mode_t)cfg);
    } else {
        wflash_fake_set_torn_mode(WF_TORN_UNSTABLE);
        wflash_fake_set_seed(cfg - 3U);                               /* the fixed seeds 1 to 24 */
    }
}

#define CFG_ALL_MODES   28U     /* 4 modes, then the seeds 1 to 24 of the unstable one */

void setUp(void)
{
    wflash_fake_reset();
    begin();
}

void tearDown(void) {}

/* ======================= the first format of a new chip (ARC-NVM-066) ======================= */

/* @test ARC-NVM-066 : a blank flash is formatted: bank 0, number 1, header twice, READY, ACTIVE, DECIDED yes, SETTLED yes */
/* @test ARC-NVM-073 : SETTLED is programmed after DECIDED was read back, and it is yes in the active bank */
/* @test ARC-NVM-030 : the bank header has the word SETTLED at word 11 */
/* @test ARC-NVM-066 : and without an erase, and without permission to erase */
/* @test ARC-NVM-016 : no erase is due while the start has none to do; on a new chip bank 1 has no READY, so one is due after it */
void test_blank_flash_is_formatted_with_bank_0_number_1_without_an_erase(void)
{
    fee_t f;
    uint32_t w[8];
    uint32_t i;
    unsigned w_idx = 0U;
    new_fee(&f, FEE_READ_WRITE, false);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    TEST_ASSERT_TRUE(fee_erase_due(&f));                              /* bank 1 is blank, without READY: not ready for a switch */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_TRUE(fee_header_build(1U, BSIZE, w));
    for (i = 0U; i < 8U; i++) { TEST_ASSERT_EQUAL_HEX32(w[i], peek(BANK0 + (4U * i))); }
    TEST_ASSERT_EQUAL_HEX32(FEE_READY, peek(BANK0 + 32U));
    TEST_ASSERT_EQUAL_HEX32(FEE_ACTIVE, peek(BANK0 + 36U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK0 + 40U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK0 + 44U));              /* SETTLED: the decision once more */
    TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(BANK0 + ENTRY0));
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(BANK1, BSIZE));        /* bank 1 is not touched */
    /* the order: the header, then READY, ACTIVE, DECIDED and SETTLED, each read back before the next */
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') {
            static const uint32_t addr[5] = { 0U, 32U, 36U, 40U, 44U };
            TEST_ASSERT_TRUE(w_idx < 5U);
            TEST_ASSERT_EQUAL_HEX32(BANK0 + addr[w_idx], g_log[i].addr);
            if (w_idx == 4U) {
                TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, g_log[i].word0);
                TEST_ASSERT_EQUAL_CHAR('B', g_log[i - 2U].op);            /* the read back of DECIDED, just before */
                TEST_ASSERT_EQUAL_HEX32(BANK0 + 40U, g_log[i - 2U].addr);
                TEST_ASSERT_EQUAL_CHAR('R', g_log[i - 1U].op);
                TEST_ASSERT_EQUAL_HEX32(BANK0 + 40U, g_log[i - 1U].addr);
            }
            w_idx++;
        }
    }
    TEST_ASSERT_EQUAL_UINT(5U, w_idx);
    expect_result(&f, ID_A, FEE_NO_DATA);
    assert_hygiene();
}

/* @test ARC-NVM-066 : read-only never formats: a new chip has no data */
void test_read_only_does_not_format_a_blank_flash(void)
{
    fee_t f;
    start_fee(&f, FEE_READ_ONLY, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    assert_hygiene();
}

/* A flash image with a trace of data in no active bank. */
static void trace_image(unsigned which)
{
    const uint8_t d[5] = { 1U, 2U, 3U, 4U, 5U };
    switch (which) {
    case 0U:                                                          /* an entry in bank 1, bank 0 blank */
        bank_with(BANK1, 2U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        add_data_entry(BANK1, 0U, ID_A, 1U, d, 5U, 0x1FF8U);
        break;
    case 1U:                                                          /* an entry in bank 0, no header at all */
        add_data_entry(BANK0, 0U, ID_A, 1U, d, 5U, 0x1FF8U);
        break;
    case 2U:                                                          /* a good VALID alone, in bank 1 */
        put_word(slot_of(BANK1, 0U) + 16U, fee_valid_word(ID_A));
        break;
    case 3U:                                                          /* a good VALID alone, in bank 0 */
        put_word(slot_of(BANK0, 0U) + 16U, fee_valid_word(ID_B));
        break;
    case 4U:                                                          /* a good head alone, in bank 1 */
        add_head(BANK1, 3U, ID_A, 1U, d, 5U, 0x1FF8U, false);
        break;
    default:                                                          /* bank 0: number 2 (not the first format) */
        bank_with(BANK0, 2U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        add_data_entry(BANK0, 0U, ID_A, 1U, d, 5U, 0x1FF8U);
        break;
    }
}

/* @test ARC-NVM-061 : no active bank and a good entry or a good VALID in either bank: BROKEN, nothing changed */
/* @test ARC-NVM-066 : and it is not formatted, and nothing is erased, also with erases allowed */
void test_a_good_entry_or_valid_without_an_active_bank_is_broken(void)
{
    unsigned which;
    unsigned m;
    for (which = 0U; which < 6U; which++) {
        for (m = 0U; m < 2U; m++) {
            fee_t f;
            wflash_fake_reset();
            trace_image(which);
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
            TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, (const uint8_t *)"abcd", 4U));
            TEST_ASSERT_FALSE(fee_read(&f, ID_A, (uint8_t[4]){ 0U }, 4U));
            TEST_ASSERT_FALSE(fee_erase_due(&f));
            assert_hygiene();
        }
    }
}

/* @test ARC-NVM-061 : marks alone are no trace of data: without an entry the area is a new chip */
void test_marks_without_entries_are_no_trace_in_read_only(void)
{
    fee_t f;
    bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
    wflash_fake_decay_word(BANK0 + 36U);                              /* ACTIVE: written, but can't be read */
    bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_YES);
    wflash_fake_decay_word(BANK1 + 12U);                              /* both copies of the header of bank 1 */
    wflash_fake_decay_word(BANK1 + 28U);                              /* have a bad word: it is not valid */
    begin();
    start_fee(&f, FEE_READ_ONLY, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    assert_hygiene();
}

/* ============ a bank 0 with number 1 and an entry is active without a mark (ARC-NVM-068) ============ */

/* @test ARC-NVM-068 : bank 0, number 1, a good entry, marks blank or unreadable, bank 1 without entries: active */
void test_bank_0_with_number_1_and_an_entry_is_active_without_marks(void)
{
    unsigned variant;
    unsigned m;
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    for (variant = 0U; variant < 4U; variant++) {
        for (m = 0U; m < 2U; m++) {
            fee_t f;
            wflash_fake_reset();
            if (variant == 0U) {
                bank_with(BANK0, 1U, BSIZE, FEE_BLANK, FEE_BLANK, FEE_BLANK);
            } else if (variant == 1U) {
                bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_BLANK);
                wflash_fake_decay_word(BANK0 + 36U);                  /* ACTIVE can't be read */
            } else if (variant == 2U) {
                bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
                wflash_fake_decay_word(BANK0 + 36U);                  /* both marks can't be read */
                wflash_fake_decay_word(BANK0 + 40U);
            } else {
                bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
                bank_with(BANK1, 2U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);   /* a header, but no entry */
            }
            add_data_entry(BANK0, 0U, ID_A, 3U, d, 5U, 0x1FF8U);
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
            TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
            expect_value(&f, ID_A, 3U, d, 5U);
            if ((variant == 3U) && (m == 1U)) {
                /* the header of bank 1 has a higher number and is not blank: ARC-NVM-073 asks for a no in its SETTLED, nothing else */
                TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
                TEST_ASSERT_EQUAL_UINT(1U, g_spy.write_calls);
                TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(BANK1 + 44U));
                TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(BANK1 + 40U));
            } else {
                TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
            }
            assert_hygiene();
        }
    }
}

/* @test ARC-NVM-068 : a no in DECIDED, another number, or a trace in bank 1: BROKEN and nothing changed */
void test_bank_0_with_number_1_is_not_active_when_a_condition_fails(void)
{
    unsigned variant;
    unsigned m;
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    for (variant = 0U; variant < 5U; variant++) {
        for (m = 0U; m < 2U; m++) {
            fee_t f;
            wflash_fake_reset();
            if (variant == 0U) {
                bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_NO);
            } else if (variant == 1U) {
                bank_with(BANK0, 2U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
            } else {
                bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
            }
            add_data_entry(BANK0, 0U, ID_A, 3U, d, 5U, 0x1FF8U);
            if (variant == 2U) {
                add_data_entry(BANK1, 0U, ID_B, 1U, d, 5U, 0x1FF8U);                    /* a good entry in bank 1 */
            } else if (variant == 3U) {
                put_word(slot_of(BANK1, 5U) + 16U, fee_valid_word(ID_B));               /* a good VALID in bank 1 */
            } else if (variant == 4U) {
                bank_with(BANK1, 5U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
                add_head(BANK1, 1U, ID_B, 1U, d, 5U, 0x1FF8U, false);                   /* a good head in bank 1 */
            } else {
                /* bank 1 stays blank */
            }
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
            assert_hygiene();
        }
    }
}

/* ================== no active bank and no readable entry: erase, then format ================== */

/* A flash image in which no bank is active and no entry can be read, but bank 0 is not blank. */
static void dirty_bank_0(unsigned which)
{
    const uint8_t d[5] = { 1U, 2U, 3U, 4U, 5U };
    switch (which) {
    case 0U:
        bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        break;
    case 1U:
        bank_with(BANK0, 3U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        put_word(BANK0 + 40U, 0x12345678U);                           /* a mark that is neither yes nor no */
        break;
    case 2U:
        put_word(BANK0 + 36U, FEE_ACTIVE);                            /* marks, no header */
        break;
    case 3U:
        bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_DECIDED_NO);   /* a no: not active */
        break;
    case 4U:
        bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        add_data_entry(BANK0, 0U, ID_A, 1U, d, 5U, 0x1FF8U);          /* an entry ... */
        wflash_fake_decay_word(BANK0 + ENTRY0 + 4U);                  /* ... that can't be read */
        wflash_fake_decay_word(BANK0 + ENTRY0 + 16U);                 /* and its VALID too */
        break;
    default:
        put_word(BANK0 + 0x1000U, 0xDEADBEEFU);                       /* data from the back, nothing else */
        break;
    }
    /* bank 1 is not blank either, and must be left alone */
    bank_with(BANK1, 4U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
}

#define DIRTY_VARIANTS 6U

/* @test ARC-NVM-066 : without an active bank and a readable entry, a bank 0 that is not blank waits for the permission */
/* @test ARC-NVM-016 : fee_erase_due is true while it waits, and false when it is done */
/* @test ARC-NVM-014 : nothing is erased or programmed until erases are allowed, not even the no */
/* @test ARC-NVM-061 : whatever the headers and marks hold */
void test_a_dirty_bank_0_waits_for_the_permission_then_is_erased_and_formatted(void)
{
    unsigned which;
    for (which = 0U; which < DIRTY_VARIANTS; which++) {
        fee_t f;
        uint32_t w[8];
        uint32_t i;
        wflash_fake_reset();
        dirty_bank_0(which);
        begin();
        new_fee(&f, FEE_READ_WRITE, false);
        TEST_ASSERT_FALSE(run_start_max(&f, 3000U));
        TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
        TEST_ASSERT_TRUE(fee_erase_due(&f));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
        TEST_ASSERT_FALSE(fee_read(&f, ID_A, (uint8_t[4]){ 0U }, 4U));
        fee_allow_erase(&f, true);
        TEST_ASSERT_TRUE(fee_erase_due(&f));                          /* still due: not done yet */
        run_start(&f);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_TRUE(fee_erase_due(&f));                          /* bank 1 has a header: it is not ready for a switch */
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
        TEST_ASSERT_TRUE(fee_header_build(1U, BSIZE, w));
        for (i = 0U; i < 8U; i++) { TEST_ASSERT_EQUAL_HEX32(w[i], peek(BANK0 + (4U * i))); }
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK0 + 40U));
        TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(BANK0 + ENTRY0));
        TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(BANK0 + 0x1000U));
        TEST_ASSERT_EQUAL_HEX32(FEE_READY, peek(BANK1 + 32U));        /* bank 1 is left alone */
        for (i = 0U; i < SECTORS; i++) {
            TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_erase_count(BANK1 + (i * WF_SECTOR_SIZE)));
        }
        expect_result(&f, ID_A, FEE_NO_DATA);
        assert_hygiene();
    }
}

/* @test ARC-NVM-066 : read-only does not erase a bank 0 that is not blank: no data, and erase is not due */
void test_read_only_does_not_erase_a_dirty_bank_0(void)
{
    fee_t f;
    dirty_bank_0(0U);
    begin();
    start_fee(&f, FEE_READ_ONLY, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(-1, f.active_bank);
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    assert_hygiene();
}

/* The calls that change the flash, in order: 'W' with its address, 'E' with its address. */
typedef struct { char op; uint32_t addr; uint32_t word0; } mut_t;

static unsigned mutations(mut_t *out, unsigned max)
{
    unsigned i;
    unsigned n = 0U;
    for (i = 0U; (i < g_spy.log_n) && (n < max); i++) {
        if ((g_log[i].op == 'W') || (g_log[i].op == 'E')) {
            out[n].op = g_log[i].op;
            out[n].addr = g_log[i].addr;
            out[n].word0 = g_log[i].word0;
            n++;
        }
    }
    return n;
}

/* The erases of bank 0 after position `at` of the mutations: sectors 1 to 63, then the one with the header. */
static void expect_erase_order(const mut_t *m, unsigned at)
{
    unsigned k;
    for (k = 1U; k < SECTORS; k++) {
        TEST_ASSERT_EQUAL_CHAR('E', m[at + k - 1U].op);
        TEST_ASSERT_EQUAL_HEX32(BANK0 + (k * WF_SECTOR_SIZE), m[at + k - 1U].addr);
    }
    TEST_ASSERT_EQUAL_CHAR('E', m[at + SECTORS - 1U].op);
    TEST_ASSERT_EQUAL_HEX32(BANK0, m[at + SECTORS - 1U].addr);          /* the header's sector is last */
}

/* @test ARC-NVM-067 : a blank DECIDED and a blank SETTLED get no first, then the sectors are erased, the one with the header last */
/* @test ARC-NVM-014 : and nothing is programmed before erases are allowed, not even the no */
void test_a_blank_decided_gets_no_before_the_erase_and_the_header_sector_is_last(void)
{
    fee_t f;
    mut_t m[200];
    unsigned n;
    bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
    begin();
    new_fee(&f, FEE_READ_WRITE, false);
    TEST_ASSERT_FALSE(run_start_max(&f, 3000U));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
    fee_allow_erase(&f, true);
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    n = mutations(m, 200U);
    TEST_ASSERT_EQUAL_UINT(2U + SECTORS + 5U, n);
    TEST_ASSERT_EQUAL_CHAR('W', m[0].op);                             /* the no of DECIDED, before every erase */
    TEST_ASSERT_EQUAL_HEX32(BANK0 + 40U, m[0].addr);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[0].word0);
    TEST_ASSERT_EQUAL_CHAR('W', m[1].op);                             /* and the no of SETTLED */
    TEST_ASSERT_EQUAL_HEX32(BANK0 + 44U, m[1].addr);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[1].word0);
    expect_erase_order(m, 2U);
    TEST_ASSERT_EQUAL_CHAR('W', m[2U + SECTORS].op);                  /* then the format */
    TEST_ASSERT_EQUAL_HEX32(BANK0, m[2U + SECTORS].addr);
    assert_hygiene();
}

/* @test ARC-NVM-067 : a DECIDED or a SETTLED that is not blank is left alone: no program for it before the erases */
void test_a_decided_that_is_not_blank_is_left_alone(void)
{
    unsigned which;
    for (which = 0U; which < 3U; which++) {
        fee_t f;
        mut_t m[200];
        unsigned n;
        unsigned first = 0U;                                          /* the calls before the erases: the no of the one that is blank */
        wflash_fake_reset();
        if (which == 0U) {                                            /* both are no: nothing to program */
            bank_with_s(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_NO, FEE_DECIDED_NO);
        } else if (which == 1U) {                                     /* DECIDED is not blank, SETTLED is */
            bank_with_s(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, 0x12345678U, FEE_BLANK);
            first = 1U;
        } else {                                                      /* SETTLED is not blank, DECIDED is */
            bank_with_s(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK, 0x12345678U);
            first = 1U;
        }
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        n = mutations(m, 200U);
        TEST_ASSERT_EQUAL_UINT(first + SECTORS + 5U, n);
        if (which == 1U) {
            TEST_ASSERT_EQUAL_CHAR('W', m[0].op);
            TEST_ASSERT_EQUAL_HEX32(BANK0 + 44U, m[0].addr);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[0].word0);
        } else if (which == 2U) {
            TEST_ASSERT_EQUAL_CHAR('W', m[0].op);
            TEST_ASSERT_EQUAL_HEX32(BANK0 + 40U, m[0].addr);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[0].word0);
        } else {
            /* no program before the erases */
        }
        expect_erase_order(m, first);
        TEST_ASSERT_EQUAL_CHAR('W', m[first + SECTORS].op);
        assert_hygiene();
    }
}

/* @test ARC-NVM-067 : an error while programming the no (of DECIDED, or of SETTLED) does not stop the erase */
void test_an_error_while_programming_the_no_does_not_stop_the_erase(void)
{
    unsigned which;
    for (which = 1U; which <= 2U; which++) {
        fee_t f;
        mut_t m[200];
        unsigned n;
        wflash_fake_reset();
        bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        begin();
        g_spy.fail_write_at = which;                                  /* the no of DECIDED, then the no of SETTLED */
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        n = mutations(m, 200U);
        TEST_ASSERT_EQUAL_UINT(2U + SECTORS + 5U, n);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[0].word0);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, m[1].word0);
        expect_erase_order(m, 2U);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK0 + 40U));
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK0 + 44U));
        assert_hygiene();
    }
}

/* @test ARC-NVM-014 : an erase starts only while erases are allowed: taking the permission away stops it */
void test_taking_the_permission_away_stops_the_erase(void)
{
    fee_t f;
    unsigned n = 0U;
    bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_DECIDED_NO);
    begin();
    new_fee(&f, FEE_READ_WRITE, true);
    while ((g_spy.erase_calls < 10U) && (n < 5000U)) { main_call(&f); n++; }
    TEST_ASSERT_EQUAL_UINT(10U, g_spy.erase_calls);
    fee_allow_erase(&f, false);
    TEST_ASSERT_FALSE(run_start_max(&f, 300U));
    TEST_ASSERT_EQUAL_UINT(10U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);
    TEST_ASSERT_TRUE(fee_erase_due(&f));
    fee_allow_erase(&f, true);
    run_start(&f);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);               /* none twice: it went on where it stopped */
    assert_hygiene();
}

/* @test ARC-NVM-062 : another format in either bank, no active bank, no readable entry: BROKEN, nothing changes */
void test_another_format_is_broken_and_nothing_is_erased_or_programmed(void)
{
    unsigned which;
    for (which = 0U; which < 4U; which++) {
        fee_t f;
        wflash_fake_reset();
        if (which == 0U) {
            other_format_header(BANK0);
        } else if (which == 1U) {
            other_format_header(BANK1);
        } else if (which == 2U) {
            other_format_header(BANK0);
            bank_with(BANK1, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
        } else {
            bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
            other_format_header(BANK1);
        }
        begin();
        start_fee(&f, FEE_READ_WRITE, true);                          /* with erases allowed */
        TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
        TEST_ASSERT_FALSE(fee_erase_due(&f));
        TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, (const uint8_t *)"abcd", 4U));
        TEST_ASSERT_FALSE(fee_invalidate(&f, ID_A));                  /* fee_clear is the way out: test_fee_clear.c */
        fee_main(&f);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls + g_spy.erase_calls);
        assert_hygiene();
    }
}

/* ============================= a save (ARC-NVM-040 to 044) ============================= */

/* A formatted chip with Fee started on it, in writing mode. */
static void formatted(fee_t *f)
{
    start_fee(f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    begin();
}

/* @test ARC-NVM-040 : a save gives the new value, version and length, and others stay */
/* @test ARC-NVM-041 : FEE_OK, then the value is read, also after a reset */
void test_a_save_then_a_read_gives_the_new_value_also_after_a_reset(void)
{
    fee_t f;
    uint8_t a1[5];
    uint8_t a2[9];
    uint8_t b1[4];
    fill(a1, 5U, 1U);
    fill(a2, 9U, 40U);
    fill(b1, 4U, 90U);
    formatted(&f);
    save_ok(&f, ID_B, 5U, b1, 4U);
    save_ok(&f, ID_A, 1U, a1, 5U);
    expect_value(&f, ID_A, 1U, a1, 5U);
    save_ok(&f, ID_A, 2U, a2, 9U);
    expect_value(&f, ID_A, 2U, a2, 9U);
    expect_value(&f, ID_B, 5U, b1, 4U);
    expect_result(&f, ID_C, FEE_NO_DATA);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    expect_value(&f, ID_A, 2U, a2, 9U);
    expect_value(&f, ID_B, 5U, b1, 4U);
    expect_result(&f, ID_C, FEE_NO_DATA);
    start_fee(&f, FEE_READ_ONLY, true);                               /* the bootloader sees it too */
    expect_value(&f, ID_A, 2U, a2, 9U);
    assert_hygiene();
}

/* @test ARC-NVM-040 : every length from 1 to 40 bytes, and the longest, 2048 bytes, comes back whole */
void test_lengths_from_1_to_40_and_2048_come_back_whole(void)
{
    fee_t f;
    uint8_t v[2048];
    uint16_t len;
    formatted(&f);
    for (len = 1U; len <= 40U; len++) {                               /* 40 saves fit in the 8 KB bank */
        fill(v, len, (uint8_t)len);
        save_ok(&f, ID_A, (uint8_t)len, v, len);
        expect_value(&f, ID_A, (uint8_t)len, v, len);
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        expect_value(&f, ID_A, (uint8_t)len, v, len);
    }
    wflash_fake_reset();
    begin();
    formatted(&f);
    fill(v, 2048U, 77U);
    save_ok(&f, ID_B, 9U, v, 2048U);
    expect_value(&f, ID_B, 9U, v, 2048U);
    assert_hygiene();
}

/* @test ARC-NVM-040 : the order is words 0 to 3, the data, VALID, DECIDED, and each is read back before the next */
/* @test ARC-NVM-042 : a save programs nothing but its own entry and data, and erases nothing */
void test_the_order_of_a_save_and_each_step_is_read_back(void)
{
    fee_t f;
    uint8_t v[40];
    unsigned i;
    unsigned seen = 0U;
    uint32_t slot = slot_of(BANK0, 0U);
    uint32_t place = BANK0 + BSIZE - 40U;
    uint32_t data_next = place;
    fill(v, 40U, 5U);
    formatted(&f);
    save_ok(&f, ID_A, 2U, v, 40U);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') {
            const call_t *w = &g_log[i];
            TEST_ASSERT_TRUE(w->len <= 32U);
            if (seen == 0U) {                                         /* words 0 to 3 */
                TEST_ASSERT_EQUAL_HEX32(slot, w->addr);
                TEST_ASSERT_EQUAL_UINT32(16U, w->len);
                seen = 1U;
            } else if (seen == 1U) {                                  /* the data, in order, up to its end */
                TEST_ASSERT_EQUAL_HEX32(data_next, w->addr);
                data_next += w->len;
                if (data_next == (place + 40U)) { seen = 2U; }
            } else if (seen == 2U) {                                  /* VALID */
                TEST_ASSERT_EQUAL_HEX32(slot + 16U, w->addr);
                TEST_ASSERT_EQUAL_HEX32(fee_valid_word(ID_A), w->word0);
                seen = 3U;
            } else if (seen == 3U) {                                  /* DECIDED, yes */
                TEST_ASSERT_EQUAL_HEX32(slot + 20U, w->addr);
                TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, w->word0);
                seen = 4U;
            } else {
                TEST_FAIL_MESSAGE("a write too many");
            }
            /* each is read back before the next is programmed: a blank check, then a read, of the same bytes */
            TEST_ASSERT_TRUE((i + 2U) < g_spy.log_n);
            TEST_ASSERT_EQUAL_CHAR('B', g_log[i + 1U].op);
            TEST_ASSERT_EQUAL_HEX32(w->addr, g_log[i + 1U].addr);
            TEST_ASSERT_EQUAL_UINT32(w->len, g_log[i + 1U].len);
            TEST_ASSERT_EQUAL_CHAR('R', g_log[i + 2U].op);
            TEST_ASSERT_EQUAL_HEX32(w->addr, g_log[i + 2U].addr);
            TEST_ASSERT_EQUAL_UINT32(w->len, g_log[i + 2U].len);
        }
    }
    TEST_ASSERT_EQUAL_UINT(4U, seen);
    assert_hygiene();
}

/* @test ARC-NVM-042 : a save never programs a word outside its own entry and data, and makes no erase call */
void test_a_save_programs_only_its_own_entry_and_data(void)
{
    fee_t f;
    uint8_t v[13];
    unsigned i;
    unsigned round;
    formatted(&f);
    for (round = 0U; round < 5U; round++) {
        uint32_t slot = slot_of(BANK0, round);
        uint32_t padded = 16U;
        uint32_t low = BSIZE - (round * 16U);
        unsigned from = g_spy.log_n;
        fill(v, 13U, (uint8_t)round);
        save_ok(&f, ID_A, 1U, v, 13U);
        for (i = from; i < g_spy.log_n; i++) {
            TEST_ASSERT_TRUE(g_log[i].op != 'E');
            if (g_log[i].op == 'W') {
                bool in_entry = (g_log[i].addr >= slot) && ((g_log[i].addr + g_log[i].len) <= (slot + ENTRY_BYTES));
                bool in_data = (g_log[i].addr >= (BANK0 + low - padded)) && ((g_log[i].addr + g_log[i].len) <= (BANK0 + low));
                TEST_ASSERT_TRUE(in_entry || in_data);
            }
        }
    }
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    assert_hygiene();
}

/* @test ARC-NVM-041 : FEE_OK is reported only after VALID was read back */
void test_ok_comes_only_after_valid_was_read_back(void)
{
    fee_t f;
    uint8_t v[5];
    unsigned n = 0U;
    unsigned i;
    bool valid_read = false;
    uint32_t valid_addr = slot_of(BANK0, 0U) + 16U;
    fill(v, 5U, 3U);
    formatted(&f);
    TEST_ASSERT_TRUE(fee_write(&f, ID_A, 1U, v, 5U));
    while ((fee_result(&f) == FEE_PENDING) && (n < 1000U)) { main_call(&f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'R') && (g_log[i].addr == valid_addr)) { valid_read = true; }
    }
    TEST_ASSERT_TRUE(valid_read);
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    assert_hygiene();
}

/* @test ARC-NVM-011 : one call of fee_main makes at most one erase or one program call, or at most 8 reads and blank checks */
void test_one_call_of_main_is_small_in_every_phase(void)
{
    fee_t f;
    uint8_t v[200];
    fill(v, 200U, 1U);
    start_fee(&f, FEE_READ_WRITE, true);                              /* main_call checks every call */
    save_ok(&f, ID_A, 1U, v, 200U);
    expect_value(&f, ID_A, 1U, v, 200U);
    TEST_ASSERT_TRUE(do_invalidate(&f, ID_A) == FEE_OK);
    assert_hygiene();
}

/* @test ARC-NVM-010 : requests are refused while a save runs, and in read-only mode, and with a bad argument */
void test_requests_are_refused_when_they_cannot_be_taken(void)
{
    fee_t f;
    uint8_t v[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    uint8_t big[2049] = { 0U };
    uint8_t dst[8];
    unsigned calls;
    new_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, v, 8U));                /* the start has not finished */
    TEST_ASSERT_FALSE(fee_invalidate(&f, ID_A));
    run_start(&f);
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, NULL, 8U));
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, v, 0U));
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, big, 2049U));
    TEST_ASSERT_FALSE(fee_write(NULL, ID_A, 1U, v, 8U));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT(FEE_NONE, fee_result(&f));
    TEST_ASSERT_TRUE(fee_write(&f, ID_A, 1U, v, 8U));
    calls = g_spy.blank_calls + g_spy.read_calls + g_spy.write_calls;
    TEST_ASSERT_FALSE(fee_write(&f, ID_B, 1U, v, 8U));                /* during the job */
    TEST_ASSERT_FALSE(fee_invalidate(&f, ID_B));
    TEST_ASSERT_FALSE(fee_read(&f, ID_A, dst, 8U));
    TEST_ASSERT_FALSE(fee_clear(&f));
    TEST_ASSERT_EQUAL_UINT(calls, g_spy.blank_calls + g_spy.read_calls + g_spy.write_calls);
    TEST_ASSERT_EQUAL_INT(FEE_PENDING, fee_result(&f));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    start_fee(&f, FEE_READ_ONLY, true);                               /* read-only: nothing can program */
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, v, 8U));
    TEST_ASSERT_FALSE(fee_invalidate(&f, ID_A));
    assert_hygiene();
}

/* @test ARC-NVM-032 : at least one blank entry stays between the last entry and the data */
void test_a_save_leaves_one_blank_entry_before_the_data(void)
{
    uint32_t place0;
    for (place0 = 116U; place0 <= 136U; place0 += 4U) {
        fee_t f;
        const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
        const uint8_t v[5] = { 9U, 9U, 9U, 9U, 9U };
        fee_result_t r;
        /* entry 0 has 8 bytes of data at place0; the save is entry 1 with 8 bytes below them.
         * It needs: its data place >= the start of entry 3 = 48 + 3*24 = 120 */
        bool fits = (place0 - 8U) >= (ENTRY0 + (3U * ENTRY_BYTES));
        wflash_fake_reset();
        start_fee(&f, FEE_READ_WRITE, true);
        add_data_entry(BANK0, 0U, ID_B, 1U, d, 8U, (uint16_t)place0);
        start_fee(&f, FEE_READ_WRITE, true);
        begin();
        r = do_save(&f, ID_A, 1U, v, 5U);
        TEST_ASSERT_EQUAL_INT(FEE_OK, r);                                       /* what does not fit goes to the other bank */
        if (fits) {
            TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK0, 2U)));       /* the blank entry stays */
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        } else {
            TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);                 /* the switch erased bank 1 */
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        }
        expect_value(&f, ID_A, 1U, v, 5U);
        expect_value(&f, ID_B, 1U, d, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-032 : the same for an invalidation, which has no data */
void test_an_invalidation_leaves_one_blank_entry_before_the_data_too(void)
{
    uint32_t place0;
    for (place0 = 112U; place0 <= 128U; place0 += 4U) {
        fee_t f;
        const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
        fee_result_t r;
        bool fits = place0 >= 120U;                                   /* entry 1 ends at 96, one blank entry: 120 */
        wflash_fake_reset();
        start_fee(&f, FEE_READ_WRITE, true);
        add_data_entry(BANK0, 0U, ID_B, 1U, d, 8U, (uint16_t)place0);
        start_fee(&f, FEE_READ_WRITE, true);
        begin();
        r = do_invalidate(&f, ID_B);
        TEST_ASSERT_EQUAL_INT(FEE_OK, r);                                 /* what does not fit goes to the other bank */
        TEST_ASSERT_EQUAL_UINT(fits ? 0U : SECTORS, g_spy.erase_calls);
        expect_result(&f, ID_B, FEE_NO_DATA);
        assert_hygiene();
    }
}

/* @test ARC-NVM-042 : a save that fits erases nothing, until the bank is full: the entries and the data meet */
/* @test ARC-NVM-032 : and nothing else is damaged; the save that does not fit switches (test_fee_switch.c) */
void test_a_save_erases_nothing_until_the_bank_is_full(void)
{
    fee_t f;
    uint8_t v[200];
    unsigned saves = 0U;
    fill(v, 200U, 1U);
    formatted(&f);
    while ((g_spy.erase_calls == 0U) && (saves < 100U)) {
        TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_A, 1U, v, 200U));
        saves++;
    }
    TEST_ASSERT_TRUE(saves >= 30U);                                   /* 8 KB hold about 36 saves of 200 bytes */
    TEST_ASSERT_TRUE(saves < 100U);
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);                        /* the save that did not fit made the switch */
    expect_value(&f, ID_A, 1U, v, 200U);                              /* everything stays readable */
    assert_hygiene();
}

/* @test ARC-NVM-044 : new data ends where the lowest data of all good entries begins */
void test_new_data_ends_where_the_lowest_data_begins(void)
{
    fee_t f;
    const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    const uint8_t v[5] = { 9U, 8U, 7U, 6U, 5U };
    unsigned i;
    bool data_write = false;
    start_fee(&f, FEE_READ_WRITE, true);
    add_data_entry(BANK0, 0U, ID_B, 1U, d, 8U, 0x1FF8U);
    /* a good head with a no and without VALID: a save that was cut. Its data place counts as well. A complete entry follows it,
     * so the start stays in this bank (a last entry that is not complete would make it switch, ARC-NVM-071). */
    add_head(BANK0, 1U, ID_C, 1U, d, 8U, 0x1FE8U, false);
    put_word(slot_of(BANK0, 1U) + 20U, FEE_DECIDED_NO);
    add_data_entry(BANK0, 2U, ID_C, 2U, d, 8U, 0x1FF0U);
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    begin();
    save_ok(&f, ID_A, 1U, v, 5U);
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'W') && (g_log[i].addr >= (BANK0 + 0x1000U))) {
            TEST_ASSERT_EQUAL_HEX32(BANK0 + 0x1FE8U - 8U, g_log[i].addr);       /* ends at 0x1FE8 */
            data_write = true;
        }
    }
    TEST_ASSERT_TRUE(data_write);
    expect_value(&f, ID_A, 1U, v, 5U);
    expect_value(&f, ID_B, 1U, d, 8U);
    assert_hygiene();
}

/* @test ARC-NVM-044 : if that place is not blank, nothing is programmed there, and nothing in this bank: the save switches
 * (the switch itself: test_fee_switch.c). Here a failed blank check of that place is a failed step (ARC-NVM-022). */
void test_a_failed_blank_check_of_the_data_place_is_failed_and_nothing_is_programmed(void)
{
    fee_t f;
    const uint8_t d[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
    const uint8_t v[40] = { 9U };
    start_fee(&f, FEE_READ_WRITE, true);
    add_data_entry(BANK0, 0U, ID_B, 1U, d, 8U, 0x1FF8U);
    start_fee(&f, FEE_READ_WRITE, true);
    begin();
    g_spy.fail_blank_at = 1U;                                         /* the first blank check of the save is that of the place */
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_save(&f, ID_A, 1U, v, 40U));
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.write_calls);                    /* nothing is programmed there, or anywhere */
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK0, 1U)));
    g_spy.fail_blank_at = 0U;
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, d, 8U);
    assert_hygiene();
}

/* ============== a step that fails before VALID is good (ARC-NVM-043) ============== */

/* A formatted chip with one saved value, ready for a second save of the same ID. */
static void with_old_value(fee_t *f, uint8_t old[5])
{
    fill(old, 5U, 11U);
    begin();
    formatted(f);
    save_ok(f, ID_A, 1U, old, 5U);
}

/* The second try worked: the entry of the first try holds *no*, the other bank was erased once, whole, and holds
 * the new value, in the session and after a reset; the next save works. */
static void expect_second_try_in_bank_1(fee_t *f, fee_result_t r, const uint8_t old[5], const uint8_t nw[5])
{
    uint32_t slot = slot_of(BANK0, 1U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, r);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(slot + 20U));        /* the entry of the first try */
    TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);               /* one erase of the other bank, and nothing else */
    TEST_ASSERT_EQUAL_INT32(1, f->active_bank);
    expect_value(f, ID_A, 2U, nw, 5U);
    g_spy.fail_write_at = 0U;
    g_spy.bad_read_at = 0U;
    (void)old;
    wflash_fake_power_cycle();                                        /* also after a reset */
    start_fee(f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT32(1, f->active_bank);
    expect_value(f, ID_A, 2U, nw, 5U);
    save_ok(f, ID_A, 3U, old, 5U);                                    /* and the next save goes on */
    expect_value(f, ID_A, 3U, old, 5U);
    assert_hygiene();
}

/* @test ARC-NVM-043 : a program error before VALID is good: the entry gets no, Fee switches the bank and tries once more: FEE_OK, the new value, also after a reset */
/* @test ARC-NVM-042 : the entry of the first try is not erased or programmed again: only the other bank is erased */
void test_a_program_error_before_valid_is_good_is_tried_again_in_the_other_bank(void)
{
    unsigned k;
    for (k = 1U; k <= 3U; k++) {                                      /* words 0 to 3, the data, VALID */
        fee_t f;
        uint8_t old[5];
        uint8_t nw[5];
        wflash_fake_reset();
        with_old_value(&f, old);
        begin();
        fill(nw, 5U, 99U);
        g_spy.fail_write_at = k;
        expect_second_try_in_bank_1(&f, do_save(&f, ID_A, 2U, nw, 5U), old, nw);
    }
}

/* @test ARC-NVM-043 : a step that reads back wrong before VALID is good: no, the other bank, the second try: FEE_OK */
void test_a_wrong_read_back_before_valid_is_good_is_tried_again_in_the_other_bank(void)
{
    unsigned k;
    for (k = 1U; k <= 3U; k++) {                                      /* the read back of words 0 to 3, data, VALID */
        fee_t f;
        uint8_t old[5];
        uint8_t nw[5];
        wflash_fake_reset();
        with_old_value(&f, old);
        begin();
        fill(nw, 5U, 99U);
        g_spy.bad_read_at = k;
        expect_second_try_in_bank_1(&f, do_save(&f, ID_A, 2U, nw, 5U), old, nw);   /* VALID may be good, but the no wins */
    }
}

/* @test ARC-NVM-043 : a bad sector that does not take the program: the second try in the other bank works */
void test_a_sector_that_does_not_program_is_left_for_the_other_bank(void)
{
    fee_t f;
    uint8_t old[5];
    uint8_t nw[5];
    fill(nw, 5U, 99U);
    with_old_value(&f, old);
    begin();
    wflash_fake_break_program(BANK0 + BSIZE - 128U, 1);               /* the sector of the next data */
    expect_second_try_in_bank_1(&f, do_save(&f, ID_A, 2U, nw, 5U), old, nw);
}

/* One save whose first try fails, and a second try that fails too: variant v.
 * 0: the target can't be erased (the sector 5 of bank 1); 1: every program call fails from step k on, the no too;
 * 2: the read back of VALID is wrong and the target can't be erased (VALID is good, and the no must win). */
static void second_try_fails_too(unsigned cfg, unsigned k, unsigned v)
{
    fee_t f;
    uint8_t old[5];
    uint8_t nw[5];
    uint32_t slot = slot_of(BANK0, 1U);
    unsigned i;
    unsigned bad_erases = 0U;
    unsigned worst = 0U;
    unsigned per_sector[2U * SECTORS];
    configure_fake(cfg);
    with_old_value(&f, old);
    begin();
    fill(nw, 5U, 99U);
    if ((v == 0U) || (v == 2U)) { wflash_fake_break_erase(BANK1 + (5U * WF_SECTOR_SIZE), 1); }
    if (v == 0U) { g_spy.fail_write_at = k; }
    if (v == 1U) { g_spy.fail_write_from = k; }
    if (v == 2U) { g_spy.bad_read_at = 3U; }
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_save(&f, ID_A, 2U, nw, 5U));
    memset(per_sector, 0, sizeof per_sector);
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'E') {
            unsigned s = (g_log[i].addr - BANK0) / WF_SECTOR_SIZE;
            per_sector[s]++;
            if (per_sector[s] > worst) { worst = per_sector[s]; }
            if (g_log[i].addr == (BANK1 + (5U * WF_SECTOR_SIZE))) { bad_erases++; }
        }
    }
    TEST_ASSERT_TRUE(worst <= 2U);                                    /* one erase and one more try; never a third */
    TEST_ASSERT_TRUE(g_spy.erase_calls >= 1U);                        /* the other bank was tried */
    if (v != 1U) { TEST_ASSERT_EQUAL_UINT(2U, bad_erases); }
    TEST_ASSERT_EQUAL_HEX32((v == 1U) ? FEE_BLANK : FEE_DECIDED_NO, peek(slot + 20U));   /* v 1: the no failed too */
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);                        /* the old bank stays active */
    expect_value(&f, ID_A, 1U, old, 5U);
    g_spy.fail_write_at = 0U;
    g_spy.fail_write_from = 0U;
    g_spy.bad_read_at = 0U;
    wflash_fake_break_erase(BANK1 + (5U * WF_SECTOR_SIZE), 0);
    wflash_fake_power_cycle();                                        /* the value is not read after a reset either */
    start_fee(&f, FEE_READ_WRITE, true);
    expect_value(&f, ID_A, 1U, old, 5U);
    save_ok(&f, ID_A, 2U, nw, 5U);                                    /* and the next save works */
    expect_value(&f, ID_A, 2U, nw, 5U);
    assert_hygiene();
}

/* @test ARC-NVM-043 : if the second try fails too, the save ends with FEE_FAILED and the old value stays, in the session and after a reset */
/* @test ARC-NVM-055 : the old bank stays active, and no sector is erased more than twice */
/* @test ARC-NVM-043 : a value whose save ended with FEE_FAILED is not read after a reset, also when its no failed too, in every mode of the fake */
void test_a_second_failed_try_ends_with_failed_and_the_old_value_stays(void)
{
    unsigned cfg;
    unsigned k;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        for (k = 1U; k <= 3U; k++) {                                  /* words 0 to 3, the data, VALID */
            second_try_fails_too(cfg, k, 0U);
            second_try_fails_too(cfg, k, 1U);
        }
        second_try_fails_too(cfg, 3U, 2U);
    }
}

/* @test ARC-NVM-055 : the second try needs an erase and none is allowed: FEE_ERASE_NEEDED, the old value is read, also after a reset, and a later save with the permission works */
void test_a_second_try_without_permission_to_erase_ends_with_erase_needed(void)
{
    unsigned k;
    unsigned wrong;
    for (wrong = 0U; wrong < 2U; wrong++) {                           /* 0: a program error, 1: a wrong read back */
        for (k = 1U; k <= 3U; k++) {
            fee_t f;
            uint8_t old[5];
            uint8_t nw[5];
            wflash_fake_reset();
            with_old_value(&f, old);
            begin();
            fill(nw, 5U, 99U);
            fee_allow_erase(&f, false);
            if (wrong == 0U) { g_spy.fail_write_at = k; } else { g_spy.bad_read_at = k; }
            TEST_ASSERT_EQUAL_INT(FEE_ERASE_NEEDED, do_save(&f, ID_A, 2U, nw, 5U));
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);            /* the fake counts no erase call */
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(slot_of(BANK0, 1U) + 20U));
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
            expect_value(&f, ID_A, 1U, old, 5U);
            g_spy.fail_write_at = 0U;
            g_spy.bad_read_at = 0U;
            wflash_fake_power_cycle();
            /* also after a reset: the entry with the no is not complete, so the start wants a clean bank (ARC-NVM-071), and that
             * needs an erase: without the permission it waits in STARTING, and fee_erase_due says so */
            new_fee(&f, FEE_READ_WRITE, false);
            TEST_ASSERT_FALSE(run_start_max(&f, 6000U));
            TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));
            TEST_ASSERT_TRUE(fee_erase_due(&f));
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
            fee_allow_erase(&f, true);
            run_start(&f);
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            expect_value(&f, ID_A, 1U, old, 5U);
            save_ok(&f, ID_A, 2U, nw, 5U);                            /* a later save, with the permission */
            expect_value(&f, ID_A, 2U, nw, 5U);
            assert_hygiene();
        }
    }
}

/* ====================== an invalidation (REQ-NVM-004) ====================== */

/* @test ARC-NVM-040 : after an invalidation the ID gives NO_DATA, also after a reset, until it is saved again */
void test_an_invalidated_id_gives_no_data_until_it_is_saved_again(void)
{
    fee_t f;
    uint8_t a[5];
    uint8_t b[3];
    uint8_t c[6];
    fill(a, 5U, 1U);
    fill(b, 3U, 50U);
    fill(c, 6U, 70U);
    formatted(&f);
    save_ok(&f, ID_A, 1U, a, 5U);
    save_ok(&f, ID_B, 1U, b, 3U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, ID_A));
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, b, 3U);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, b, 3U);
    start_fee(&f, FEE_READ_ONLY, true);
    expect_result(&f, ID_A, FEE_NO_DATA);
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_A, 2U, c, 6U);
    expect_value(&f, ID_A, 2U, c, 6U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, ID_C));            /* an ID that was never saved */
    expect_result(&f, ID_C, FEE_NO_DATA);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    assert_hygiene();
}

/* ========== a failed blank check is never taken for blank (ARC-NVM-022) ========== */

/* Fee on a chip with older and newer values, invalidated and unknown IDs. */
static const uint8_t g_va1[5] = { 1U, 1U, 1U, 1U, 1U };
static const uint8_t g_va2[5] = { 2U, 2U, 2U, 2U, 2U };
static const uint8_t g_vb[3]  = { 3U, 3U, 3U };

static void image_values(void)
{
    fee_t f;
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    save_ok(&f, ID_A, 1U, g_va1, 5U);
    save_ok(&f, ID_A, 2U, g_va2, 5U);
    save_ok(&f, ID_B, 1U, g_vb, 3U);
    save_ok(&f, ID_C, 1U, g_vb, 3U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_invalidate(&f, ID_C));
}

/* @test ARC-NVM-022 : a blank check that fails during a read: FEE_FAILED, never an older value or NO_DATA or LOST */
void test_a_failed_blank_check_in_a_read_gives_failed_and_the_next_read_the_value(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        static const uint16_t ids[4] = { ID_A, ID_B, ID_C, 9U };
        unsigned k;
        wflash_fake_reset();
        begin();
        image_values();
        for (k = 0U; k < 4U; k++) {
            fee_t f;
            uint8_t buf[8];
            unsigned nb;
            unsigned n;
            fee_result_t want;
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            begin();
            want = do_read(&f, ids[k], buf, 8U);                      /* the baseline */
            nb = g_spy.blank_calls;
            TEST_ASSERT_TRUE(nb > 1U);
            TEST_ASSERT_EQUAL_INT((k < 2U) ? FEE_OK : FEE_NO_DATA, want);
            for (n = 1U; n <= nb; n++) {
                memset(buf, 0xAA, sizeof buf);
                begin();
                g_spy.fail_blank_at = n;
                TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_read(&f, ids[k], buf, 8U));
                TEST_ASSERT_TRUE(g_spy.err_set);
                begin();
                if (k == 0U) {
                    expect_value(&f, ID_A, 2U, g_va2, 5U);            /* the same read again: the current value */
                } else if (k == 1U) {
                    expect_value(&f, ID_B, 1U, g_vb, 3U);
                } else {
                    TEST_ASSERT_EQUAL_INT(want, do_read(&f, ids[k], buf, 8U));
                }
                assert_hygiene();
            }
        }
    }
}

/* A flash image for the sweeps of a start. */
static void image_none(void) {}

static void image_dirty(void)
{
    bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_BLANK, FEE_BLANK);
}

static void image_068(void)
{
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    bank_with(BANK0, 1U, BSIZE, FEE_BLANK, FEE_BLANK, FEE_BLANK);
    add_data_entry(BANK0, 0U, ID_A, 3U, d, 5U, 0x1FF8U);
}

/* A cut save as the last entry: the start of the writing mode switches to a clean bank (ARC-NVM-071). */
static void image_cut_entry(void)
{
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    bank_with(BANK0, 1U, BSIZE, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry(BANK0, 0U, ID_A, 3U, d, 5U, 0x1FF8U);
    add_head(BANK0, 1U, ID_B, 1U, d, 5U, 0x1FF0U, true);
}

/* What is true after the reset that follows a failed start. */
static void post_values(fee_t *f, fee_mode_t mode)
{
    (void)mode;
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    expect_value(f, ID_A, 2U, g_va2, 5U);
    expect_value(f, ID_B, 1U, g_vb, 3U);
    expect_result(f, ID_C, FEE_NO_DATA);
}

static void post_068(fee_t *f, fee_mode_t mode)
{
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    (void)mode;
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    expect_value(f, ID_A, 3U, d, 5U);
}

static void post_no_data(fee_t *f, fee_mode_t mode)
{
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    TEST_ASSERT_EQUAL_INT32((mode == FEE_READ_WRITE) ? 0 : -1, f->active_bank);   /* only the writing mode formats */
    expect_result(f, ID_A, FEE_NO_DATA);
}

typedef struct {
    void (*setup)(void);
    void (*post)(fee_t *f, fee_mode_t mode);
} scenario_t;

static void post_cut_entry(fee_t *f, fee_mode_t mode)
{
    const uint8_t d[5] = { 9U, 8U, 7U, 6U, 5U };
    (void)mode;
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(f));
    expect_value(f, ID_A, 3U, d, 5U);
    expect_result(f, ID_B, FEE_NO_DATA);
}

#define SCENARIOS 5U

static const scenario_t g_scen[SCENARIOS] = {
    { image_values, post_values },
    { image_none, post_no_data },
    { image_dirty, post_no_data },
    { image_068, post_068 },
    { image_cut_entry, post_cut_entry },
};

/* @test ARC-NVM-022 : a blank check that fails during the start: BROKEN, nothing erased or programmed after it, and after a reset all is read as before */
void test_a_failed_blank_check_in_a_start_is_broken_in_both_modes(void)
{
    unsigned s;
    unsigned m;
    for (s = 0U; s < SCENARIOS; s++) {
        for (m = 0U; m < 2U; m++) {
            fee_mode_t mode = (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE;
            fee_t f;
            unsigned nb;
            unsigned n;
            wflash_fake_reset();
            begin();
            g_scen[s].setup();
            begin();
            start_fee(&f, mode, true);
            nb = g_spy.blank_calls;
            TEST_ASSERT_TRUE(nb >= 2U);
            for (n = 1U; n <= nb; n++) {
                wflash_fake_reset();
                begin();
                g_scen[s].setup();
                begin();
                g_spy.fail_blank_at = n;
                new_fee(&f, mode, true);
                run_start(&f);
                TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
                TEST_ASSERT_TRUE(g_spy.err_set);
                TEST_ASSERT_EQUAL_UINT(0U, count_ops('W', g_spy.err_idx + 1U) + count_ops('E', g_spy.err_idx + 1U));
                fee_main(&f);                                         /* and it stays so */
                TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
                TEST_ASSERT_EQUAL_UINT(0U, count_ops('W', g_spy.err_idx + 1U) + count_ops('E', g_spy.err_idx + 1U));
                wflash_fake_power_cycle();                            /* the reset */
                begin();
                start_fee(&f, mode, true);
                g_scen[s].post(&f, mode);
                assert_hygiene();
            }
        }
    }
}

/* @test ARC-NVM-022 : a failed blank check when a save is read back or its place is checked: FEE_FAILED or FEE_OK, and the read agrees */
void test_a_failed_blank_check_in_a_save_gives_failed_or_ok_and_the_read_agrees(void)
{
    uint8_t old[5];
    uint8_t nw[40];
    unsigned nb;
    unsigned n;
    unsigned failed = 0U;
    unsigned ok = 0U;
    fee_t f;
    fill(nw, 40U, 99U);
    with_old_value(&f, old);
    begin();
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_A, 2U, nw, 40U));
    nb = g_spy.blank_calls;
    for (n = 1U; n <= nb; n++) {
        fee_result_t r;
        wflash_fake_reset();
        begin();
        with_old_value(&f, old);
        begin();
        g_spy.fail_blank_at = n;
        r = do_save(&f, ID_A, 2U, nw, 40U);
        TEST_ASSERT_TRUE(g_spy.err_set);
        TEST_ASSERT_TRUE((r == FEE_FAILED) || (r == FEE_OK));
        begin();
        if (r == FEE_OK) {
            ok++;
            expect_value(&f, ID_A, 2U, nw, 40U);
        } else {
            failed++;
            expect_value(&f, ID_A, 1U, old, 5U);
        }
        wflash_fake_power_cycle();                                    /* the same after a reset */
        start_fee(&f, FEE_READ_WRITE, true);
        if (r == FEE_OK) {
            expect_value(&f, ID_A, 2U, nw, 40U);
        } else {
            expect_value(&f, ID_A, 1U, old, 5U);
        }
        assert_hygiene();
    }
    TEST_ASSERT_TRUE(failed > 0U);
    TEST_ASSERT_TRUE(ok > 0U);
}

/* ============================ power cut at every step ============================ */

static char     g_ctx[96];
static bool     g_first_whole;                                       /* the first format was not cut at all */

/* The first format, cut at step n, and the start after it cut at step m (m < 0: not cut). The next start
 * is allowed to erase: it ends in IDLE, a save works, and the value is read then and at three later starts.
 * true if the second start was not cut at all, so no larger m needs a try.
 *
 * No exception: SETTLED (ARC-NVM-073) is the word that settles what a half-written ACTIVE and DECIDED leave open,
 * so the case that ended in BROKEN for the seeds 7 and 18 (n = 9, m = 0) ends in IDLE too. */
static bool first_format_case(unsigned cfg, unsigned n, int m)
{
    fee_t f;
    unsigned before = 0U;
    unsigned first_before;
    bool second_whole = true;
    uint8_t v[5];
    unsigned i;
    fill(v, 5U, (uint8_t)cfg);
    (void)snprintf(g_ctx, sizeof g_ctx, "first format: cfg=%u cut n=%u, second cut m=%d", cfg, n, m);
    configure_fake(cfg);
    begin();
    first_before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    new_fee(&f, FEE_READ_WRITE, true);
    run_start(&f);                                                    /* ends, whatever the dead flash answers */
    g_first_whole = (wflash_fake_steps() - first_before) <= n;
    wflash_fake_power_cycle();
    if (m >= 0) {
        before = wflash_fake_steps();
        wflash_fake_fail_after(m);
        new_fee(&f, FEE_READ_WRITE, true);
        run_start(&f);
        second_whole = (wflash_fake_steps() - before) <= (unsigned)m;
        wflash_fake_power_cycle();
    }
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);   /* in bank 0, or in bank 1 after a clean switch (ARC-NVM-071) */
    TEST_ASSERT_TRUE_MESSAGE(f.active_bank >= 0, g_ctx);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, 2U, v, 5U), g_ctx);
    expect_value(&f, ID_A, 2U, v, 5U);
    for (i = 0U; i < 3U; i++) {
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        expect_value(&f, ID_A, 2U, v, 5U);
    }
    assert_hygiene();
    return second_whole;
}

/* @test ARC-NVM-066 : a power cut at every step of the first format, in every mode, and the start after it */
/* @test ARC-NVM-067 : and again at every step of the start after it, with the erase and the no */
/* @test ARC-NVM-068 : the values are read at three later starts, though ACTIVE and DECIDED may look different each time */
void test_a_power_cut_at_every_step_of_the_first_format_and_of_the_start_after_it(void)
{
    unsigned cfg;
    unsigned n;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        n = 0U;
        do {
            int m;
            (void)first_format_case(cfg, n, -1);                      /* no second cut */
            for (m = 0; m < 400; m++) {
                if (first_format_case(cfg, n, m)) { break; }
            }
            TEST_ASSERT_TRUE(m < 400);
            n++;
            TEST_ASSERT_TRUE(n < 200U);
        } while (!g_first_whole);                                     /* ends on a run that was not cut */
    }
}

/* One cut of a save at step n. true if the save was not cut at all. */
static bool save_cut_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    uint8_t old[5];
    uint8_t oldb[3];
    uint8_t nw[100];
    uint8_t buf[2048];
    unsigned before;
    fee_result_t r;
    fee_info_t info;
    fill(old, 5U, 11U);
    fill(oldb, 3U, 31U);
    fill(nw, len, 99U);
    configure_fake(cfg);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    save_ok(&f, ID_A, 1U, old, 5U);
    save_ok(&f, ID_B, 7U, oldb, 3U);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    r = do_save(&f, ID_A, 2U, nw, len);
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_read(&f, ID_A, buf, (uint16_t)sizeof buf));
    info = fee_info(&f);
    if ((info.version == 1U) && (info.length == 5U)) {
        TEST_ASSERT_EQUAL_MEMORY(old, buf, 5U);
        TEST_ASSERT_TRUE(r != FEE_OK);                                /* the new one, whenever FEE_OK was reported */
    } else {
        TEST_ASSERT_EQUAL_UINT8(2U, info.version);
        TEST_ASSERT_EQUAL_UINT16(len, info.length);
        TEST_ASSERT_EQUAL_MEMORY(nw, buf, len);                       /* whole */
    }
    expect_value(&f, ID_B, 7U, oldb, 3U);
    assert_hygiene();
    return (wflash_fake_steps() - before) > n ? false : true;
}

/* @test ARC-NVM-040 : a power cut at every step of a save, in every mode: the old value or the new one, whole */
/* @test ARC-NVM-041 : and the new one whenever FEE_OK was reported */
void test_a_power_cut_at_every_step_of_a_save_leaves_the_old_or_the_new_value(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {                      /* the 4 modes, then the seeds 1 to 24 */
        static const uint16_t lens[3] = { 5U, 40U, 100U };
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!save_cut_case(cfg, n, lens[k])) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_blank_flash_is_formatted_with_bank_0_number_1_without_an_erase);
    RUN_TEST(test_read_only_does_not_format_a_blank_flash);
    RUN_TEST(test_a_good_entry_or_valid_without_an_active_bank_is_broken);
    RUN_TEST(test_marks_without_entries_are_no_trace_in_read_only);
    RUN_TEST(test_bank_0_with_number_1_and_an_entry_is_active_without_marks);
    RUN_TEST(test_bank_0_with_number_1_is_not_active_when_a_condition_fails);
    RUN_TEST(test_a_dirty_bank_0_waits_for_the_permission_then_is_erased_and_formatted);
    RUN_TEST(test_read_only_does_not_erase_a_dirty_bank_0);
    RUN_TEST(test_a_blank_decided_gets_no_before_the_erase_and_the_header_sector_is_last);
    RUN_TEST(test_a_decided_that_is_not_blank_is_left_alone);
    RUN_TEST(test_an_error_while_programming_the_no_does_not_stop_the_erase);
    RUN_TEST(test_taking_the_permission_away_stops_the_erase);
    RUN_TEST(test_another_format_is_broken_and_nothing_is_erased_or_programmed);
    RUN_TEST(test_a_save_then_a_read_gives_the_new_value_also_after_a_reset);
    RUN_TEST(test_lengths_from_1_to_40_and_2048_come_back_whole);
    RUN_TEST(test_the_order_of_a_save_and_each_step_is_read_back);
    RUN_TEST(test_a_save_programs_only_its_own_entry_and_data);
    RUN_TEST(test_ok_comes_only_after_valid_was_read_back);
    RUN_TEST(test_one_call_of_main_is_small_in_every_phase);
    RUN_TEST(test_requests_are_refused_when_they_cannot_be_taken);
    RUN_TEST(test_a_save_leaves_one_blank_entry_before_the_data);
    RUN_TEST(test_an_invalidation_leaves_one_blank_entry_before_the_data_too);
    RUN_TEST(test_a_save_erases_nothing_until_the_bank_is_full);
    RUN_TEST(test_new_data_ends_where_the_lowest_data_begins);
    RUN_TEST(test_a_failed_blank_check_of_the_data_place_is_failed_and_nothing_is_programmed);
    RUN_TEST(test_a_program_error_before_valid_is_good_is_tried_again_in_the_other_bank);
    RUN_TEST(test_a_wrong_read_back_before_valid_is_good_is_tried_again_in_the_other_bank);
    RUN_TEST(test_a_sector_that_does_not_program_is_left_for_the_other_bank);
    RUN_TEST(test_a_second_failed_try_ends_with_failed_and_the_old_value_stays);
    RUN_TEST(test_a_second_try_without_permission_to_erase_ends_with_erase_needed);
    RUN_TEST(test_an_invalidated_id_gives_no_data_until_it_is_saved_again);
    RUN_TEST(test_a_failed_blank_check_in_a_read_gives_failed_and_the_next_read_the_value);
    RUN_TEST(test_a_failed_blank_check_in_a_start_is_broken_in_both_modes);
    RUN_TEST(test_a_failed_blank_check_in_a_save_gives_failed_or_ok_and_the_read_agrees);
    RUN_TEST(test_a_power_cut_at_every_step_of_the_first_format_and_of_the_start_after_it);
    RUN_TEST(test_a_power_cut_at_every_step_of_a_save_leaves_the_old_or_the_new_value);
    return UNITY_END();
}
