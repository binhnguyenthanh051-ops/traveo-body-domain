/*
 * test_fee_decide.c — host tests for what the start decides after a power cut
 * (docs/architecture/nvm.md sections 5.3 and 6.2; ADR-0028 D10, D11): yes or no into a blank DECIDED of
 * the last entry and of the bank headers, and an entry with no in DECIDED that sets no limit for later data.
 *
 * Every test works on the work-flash fake, with a spy between Fee and the fake (the same as in
 * test_fee_write.c). In every test (assert_hygiene): no CPU read, no call outside the area, no reprogrammed
 * word, a read only where a blank check said "not blank", and no call at all in the spare 1 KB. One call
 * of fee_main makes at most one erase or program call, or at most 8 reads and blank checks of at most 32
 * bytes (main_call).
 *
 * Where a decision is not settled, or the last entry is not complete, the start of the writing mode copies
 * everything into a clean bank before it accepts a request (ARC-NVM-071), and the word SETTLED repeats the
 * decision of a bank (ARC-NVM-073): tests of both are in the sections "the clean bank" and "SETTLED" below.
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
#define ID_D        9U
#define CFG_ALL_MODES 28U                        /* 4 modes, then the seeds 1 to 24 of the unstable one */

/* ---- the spy between Fee and the fake ---- */

typedef struct {
    char     op;            /* 'B' blank check, 'R' checked read, 'W' write, 'E' erase */
    uint32_t addr;
    uint32_t len;
    uint32_t word0;         /* of a write: its first word */
    unsigned steps;         /* erase/program steps of the fake before this call */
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
    unsigned fail_write_at;     /* the nth write returns -1 and programs nothing */
    uint32_t swallow_addr;      /* the next write to this address returns 0 and programs nothing (the word still reads blank) */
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
        g_log[g_spy.log_n].steps = wflash_fake_steps();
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
    int r = g_wflash_fake.blank_check(addr, len);
    g_spy.blank_calls++;
    if (len > g_spy.max_len) { g_spy.max_len = (uint32_t)len; }
    log_call('B', addr, len, 0U);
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
    log_call('R', addr, len, 0U);
    return g_wflash_fake.read_checked(addr, dst, len);
}

static int spy_write(uint32_t addr, const uint8_t *src, size_t len)
{
    g_spy.write_calls++;
    log_call('W', addr, len, word_of(src));
    if ((g_spy.fail_write_at != 0U) && (g_spy.write_calls == g_spy.fail_write_at)) {
        return -1;
    }
    if ((g_spy.swallow_addr != 0U) && (addr == g_spy.swallow_addr)) {
        g_spy.swallow_addr = 0U;                                      /* once: later writes to this address take */
        return 0;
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

/* From here on, every call is Fee's. */
static void begin(void)
{
    memset(&g_spy, 0, sizeof g_spy);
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

/* The calls that changed the flash since the last begin(). */
static unsigned writes_n(void)
{
    unsigned i;
    unsigned n = 0U;
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') { n++; }
    }
    return n;
}

static unsigned mutations_n(void)
{
    return g_spy.write_calls + g_spy.erase_calls;
}

/* The nth write (from 0) of the log, or NULL. */
static const call_t *nth_write(unsigned n)
{
    unsigned i;
    for (i = 0U; i < g_spy.log_n; i++) {
        if (g_log[i].op == 'W') {
            if (n == 0U) { return &g_log[i]; }
            n--;
        }
    }
    return NULL;
}

/* ---- flash images, written straight into the fake ---- */

static bool peek_ok(uint32_t addr, uint32_t *w)
{
    uint8_t b[4];
    bool ok = (g_wflash_fake.blank_check(addr, 4U) == 0) && (g_wflash_fake.read_checked(addr, b, 4U) == 0);
    if (ok) { *w = word_of(b); }
    return ok;
}

static uint32_t peek(uint32_t addr)
{
    uint32_t w = FEE_BLANK;
    if (g_wflash_fake.blank_check(addr, 4U) == 0) {
        TEST_ASSERT_TRUE(peek_ok(addr, &w));
    }
    return w;
}

/* A word that is not blank, and can't be read now. */
static bool unreadable(uint32_t addr)
{
    uint8_t b[4];
    return (g_wflash_fake.blank_check(addr, 4U) == 0) && (g_wflash_fake.read_checked(addr, b, 4U) != 0);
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
static void bank_with_s(uint32_t addr, uint32_t number, uint32_t ready, uint32_t active, uint32_t decided,
                        uint32_t settled)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, BSIZE, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
    if (settled != FEE_BLANK) { put_word(addr + 44U, settled); }
}

/* The usual image: a decision that is given (yes or no) is settled too, as a finished format or switch leaves it. */
static void bank_with(uint32_t addr, uint32_t number, uint32_t ready, uint32_t active, uint32_t decided)
{
    bank_with_s(addr, number, ready, active, decided,
                ((decided == FEE_DECIDED_YES) || (decided == FEE_DECIDED_NO)) ? decided : FEE_BLANK);
}

static uint32_t slot_of(uint32_t bank, uint32_t index)
{
    return bank + ENTRY0 + (index * ENTRY_BYTES);
}

/* Words 0 to 3 of a data entry (its data of at most 8 bytes is written too if `with_data`). */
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

static void put_valid(uint32_t bank, uint32_t index, uint16_t id)
{
    put_word(slot_of(bank, index) + 16U, fee_valid_word(id));
}

static void put_decided(uint32_t bank, uint32_t index, uint32_t v)
{
    put_word(slot_of(bank, index) + 20U, v);
}

/* A complete entry: head, data, VALID and DECIDED yes. */
static void add_data_entry(uint32_t bank, uint32_t index, uint16_t id, uint8_t version, const uint8_t *data,
                           uint16_t len, uint16_t place)
{
    add_head(bank, index, id, version, data, len, place, true);
    put_valid(bank, index, id);
    put_decided(bank, index, FEE_DECIDED_YES);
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
    run_job(f);
    return fee_result(f);
}

static void save_ok(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t len)
{
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(f, id, version, src, len));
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

void setUp(void)
{
    wflash_fake_reset();
    begin();
}

void tearDown(void) {}

/* ================ a cut save: the chip, the cut, and what ID_A reads afterwards ================ */

static char    g_ctx[120];
static uint8_t g_old[5];
static uint8_t g_oldb[3];
static uint8_t g_new[100];
static uint8_t g_newer[40];

#define CUT_ENTRY   2U          /* the entries 0 and 1 are the two saves before the cut one */

/* A chip with two saved values, then a save of ID_A cut at step n. The power is back, nothing is started.
 * true if the save was not cut at all (so no larger n needs a try). */
static bool setup_cut(unsigned cfg, unsigned n, uint16_t len, fee_result_t *r)
{
    fee_t f;
    unsigned before;
    fill(g_old, 5U, 11U);
    fill(g_oldb, 3U, 31U);
    fill(g_new, len, 99U);
    configure_fake(cfg);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    save_ok(&f, ID_A, 1U, g_old, 5U);
    save_ok(&f, ID_B, 7U, g_oldb, 3U);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)n);
    *r = do_save(&f, ID_A, 2U, g_new, len);
    wflash_fake_power_cycle();
    return (wflash_fake_steps() - before) <= n;
}

/* ID_A reads as the old value (version 1) or the new one (version 2), whole. Returns the version. */
static unsigned a_version(fee_t *f, uint16_t len)
{
    uint8_t buf[2048];
    fee_info_t info;
    memset(buf, 0xEE, sizeof buf);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_read(f, ID_A, buf, (uint16_t)sizeof buf), g_ctx);
    info = fee_info(f);
    if (info.version == 1U) {
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(5U, info.length, g_ctx);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(g_old, buf, 5U, g_ctx);
    } else {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(2U, info.version, g_ctx);
        TEST_ASSERT_EQUAL_UINT16_MESSAGE(len, info.length, g_ctx);
        TEST_ASSERT_EQUAL_MEMORY_MESSAGE(g_new, buf, len, g_ctx);
    }
    return info.version;
}

static const uint16_t g_lens[3] = { 5U, 40U, 100U };

/* One cut, then six starts with half-written words that read differently at each one. */
static bool later_starts_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    unsigned v1 = 0U;
    unsigned i;
    bool whole;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    for (i = 0U; i < 6U; i++) {
        unsigned v;
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);   /* one cut never makes a start BROKEN */
        v = a_version(&f, len);
        if (i == 0U) {
            v1 = v;
            if (r == FEE_OK) { TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, v, g_ctx); }
        } else {
            TEST_ASSERT_EQUAL_UINT_MESSAGE(v1, v, g_ctx);                /* always the value of the first start */
        }
        expect_value(&f, ID_B, 7U, g_oldb, 3U);
        wflash_fake_power_cycle();
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-070 : a power cut at every step of a save, half-written words changing at each start: five later starts give the value of the first */
/* @test ARC-NVM-060 : and the bank stays active at every one of them */
void test_five_later_starts_give_the_value_of_the_first_one(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!later_starts_case(cfg, n, g_lens[k])) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
}

static unsigned g_yes_n;
static unsigned g_no_n;
static unsigned g_stay_n;
static unsigned g_switch_n;

/* One cut, then the first start. It programs yes or no into the blank DECIDED of the last entry, before anything
 * else (ARC-NVM-070). If that leaves the entry complete and every mark settled, it stays in the bank and
 * programs nothing more; else it switches to the clean bank 1 (ARC-NVM-071) and programs nothing in the old
 * bank. It ends in IDLE either way. */
static bool first_start_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    bool whole;
    uint32_t w;
    bool valid_ok;
    unsigned i;
    unsigned in_old = 0U;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    valid_ok = peek_ok(slot_of(BANK0, CUT_ENTRY) + 16U, &w) && (w == fee_valid_word(ID_A));
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'W') && (g_log[i].addr < BANK1)) {
            in_old++;
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(slot_of(BANK0, CUT_ENTRY) + 20U, g_log[i].addr, g_ctx);   /* the only mark of the old bank */
            TEST_ASSERT_EQUAL_UINT_MESSAGE(4U, g_log[i].len, g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((g_log[i].word0 == FEE_DECIDED_YES) || (g_log[i].word0 == FEE_DECIDED_NO), g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((g_log[i].word0 == FEE_DECIDED_YES) == valid_ok, g_ctx);       /* yes if VALID is good, else no */
            if (g_log[i].word0 == FEE_DECIDED_YES) { g_yes_n++; } else { g_no_n++; }
            TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, in_old, g_ctx);
        }
    }
    if (f.active_bank == 0) {
        g_stay_n++;
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy.erase_calls, g_ctx);
        TEST_ASSERT_TRUE_MESSAGE(writes_n() <= 1U, g_ctx);
    } else {
        g_switch_n++;
        TEST_ASSERT_EQUAL_INT32_MESSAGE(1, f.active_bank, g_ctx);
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(2U, f.active_number, g_ctx);
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-070 : after a cut, the first start programs yes or no into the blank DECIDED of the last entry first, and into no other word of the old bank */
/* @test ARC-NVM-071 : then it stays, or switches to the clean bank before its first answer, and ends in IDLE either way */
void test_the_first_start_after_a_cut_programs_only_the_decided_of_the_last_entry(void)
{
    unsigned cfg;
    g_yes_n = 0U;
    g_no_n = 0U;
    g_stay_n = 0U;
    g_switch_n = 0U;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!first_start_case(cfg, n, g_lens[k])) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
    TEST_ASSERT_TRUE(g_yes_n > 0U);
    TEST_ASSERT_TRUE(g_no_n > 0U);
    TEST_ASSERT_TRUE(g_stay_n > 0U);
    TEST_ASSERT_TRUE(g_switch_n > 0U);
}

static bool     g_save_whole;                                         /* the first cut did not reach the save */
static unsigned g_second_cuts;                                        /* second cuts that hit a step of the start */

/* A second cut at step m of the start after the cut save. That start copies everything to a clean bank (ARC-NVM-071),
 * so m runs through its marks, the erase of 64 sectors and the copy. Then, with the power on:
 *  - a start ends in IDLE (never BROKEN) with the old value of ID_A or the new one, whole, and ID_B as saved;
 *  - a new save of ID_A ends with FEE_OK, and five later starts all give that new value, and ID_B.
 * true if the second start was not cut at all. */
static bool second_cut_case(unsigned cfg, unsigned n, unsigned m, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    unsigned before;
    unsigned i;
    bool second_whole;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u, second cut m=%u, len=%u", cfg, n, m, (unsigned)len);
    g_save_whole = setup_cut(cfg, n, len, &r);
    before = wflash_fake_steps();
    wflash_fake_fail_after((int)m);
    new_fee(&f, FEE_READ_WRITE, true);
    run_start(&f);                                                    /* ends, whatever the dead flash answers */
    second_whole = (wflash_fake_steps() - before) <= m;
    if (!second_whole) { g_second_cuts++; }                           /* the cut really hit a step of the start */
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    (void)a_version(&f, len);                                         /* the old or the new one, never a mix */
    expect_value(&f, ID_B, 7U, g_oldb, 3U);                           /* a value that was saved is never lost */
    fill(g_newer, 40U, 55U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, 3U, g_newer, 40U), g_ctx);
    for (i = 0U; i < 5U; i++) {
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        expect_value(&f, ID_A, 3U, g_newer, 40U);
        expect_value(&f, ID_B, 7U, g_oldb, 3U);
    }
    assert_hygiene();
    return second_whole;
}

/* @test ARC-NVM-071 : a second cut at every step of the start that copies to a clean bank: the next start ends in IDLE with the old or the new value, never a mix, nothing lost */
/* @test ARC-NVM-073 : two cuts, every step of a save that fits and then every step of the start after it, in every mode and with the seeds 1 to 24: a new save is FEE_OK, and five later starts give it */
/* @test ARC-NVM-060 : the bank that is active is the same one at all of these starts, whatever the half-written marks look like */
void test_a_second_cut_at_every_step_of_the_first_start(void)
{
    unsigned cfg;
    g_second_cuts = 0U;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned n = 0U;
        do {
            unsigned m = 0U;
            while (!second_cut_case(cfg, n, m, 40U)) {
                m++;
                TEST_ASSERT_TRUE(m < 400U);
            }
            n++;
            TEST_ASSERT_TRUE(n < 400U);
        } while (!g_save_whole);                                      /* ends on a save that was not cut */
    }
    TEST_ASSERT_TRUE(g_second_cuts > 1000U);                          /* the first start does program, erase, and was cut */
}

/* A cut, the first start, a new save of the same ID, and five later starts. true if the cut did not reach the save. */
static bool new_save_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    bool whole;
    unsigned i;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);    /* one cut never ends a start in BROKEN, erases allowed */
    fill(g_newer, 40U, 55U);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, 3U, g_newer, 40U), g_ctx);
    for (i = 0U; i < 5U; i++) {
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        expect_value(&f, ID_A, 3U, g_newer, 40U);
        expect_value(&f, ID_B, 7U, g_oldb, 3U);
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-070 : a cut at every step of a save, in every mode and with the seeds 1 to 24: the next start is IDLE, a new save is OK, and five later starts give it */
/* @test ARC-NVM-021 : the entry of the cut save has no, or its value was decided: it never damages the new entry */
void test_a_new_save_after_a_cut_is_read_at_five_later_starts(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!new_save_case(cfg, n, g_lens[k])) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
}

/* ================ the read-only mode decides nothing ================ */

static bool read_only_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    bool whole;
    unsigned i;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    begin();
    for (i = 0U; i < 3U; i++) {
        unsigned v;
        start_fee(&f, FEE_READ_ONLY, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        v = a_version(&f, len);
        if (r == FEE_OK) { TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, v, g_ctx); }
        expect_value(&f, ID_B, 7U, g_oldb, 3U);
        wflash_fake_power_cycle();
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, mutations_n(), g_ctx);        /* nothing is decided or programmed */
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-072 : read-only decides nothing and programs nothing, and the read gives the old value or the new one */
void test_read_only_decides_and_programs_nothing(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!read_only_case(cfg, n, g_lens[k])) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
}

/* ================ images: what is decided, exactly ================ */

static const uint8_t D0[8] = { 1U, 2U, 3U, 4U, 5U, 6U, 7U, 8U };
static const uint8_t D1[8] = { 11U, 12U, 13U, 14U, 15U, 16U, 17U, 18U };

/* Bank 0 is active (number 1, all marks) with the entry 0 complete: ID_B = D0. */
static void active_bank_0(void)
{
    bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
}

/* The entry 1 is the last one. variant: 0 VALID good, 1 VALID blank, 2 only the head, 3 VALID alone (no head). */
static void last_entry(unsigned variant)
{
    switch (variant) {
    case 0U:
        add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, true);
        put_valid(BANK0, 1U, ID_A);
        break;
    case 1U:
        add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, true);
        break;
    case 2U:
        add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, false);
        break;
    default:
        put_valid(BANK0, 1U, ID_A);
        break;
    }
}

/* @test ARC-NVM-070 : the last entry gets yes if its VALID is good, and no if it is not; nothing else is programmed */
/* @test ARC-NVM-034 : and the value is read as the decision says, also at the next start */
void test_the_last_entry_gets_yes_when_valid_is_good_and_no_when_it_is_not(void)
{
    unsigned variant;
    for (variant = 0U; variant < 4U; variant++) {
        fee_t f;
        const call_t *c;
        uint32_t want = (variant == 0U || variant == 3U) ? FEE_DECIDED_YES : FEE_DECIDED_NO;
        wflash_fake_reset();
        active_bank_0();
        last_entry(variant);
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        if (want == FEE_DECIDED_YES) {                                /* the entry is complete: the start stays in the bank */
            TEST_ASSERT_EQUAL_UINT(1U, writes_n());
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        } else {                                                      /* it is not: the no first, then a clean bank (ARC-NVM-071) */
            TEST_ASSERT_TRUE(writes_n() > 1U);
            TEST_ASSERT_TRUE(g_spy.erase_calls > 0U);
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
            TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
        }
        c = nth_write(0U);
        TEST_ASSERT_NOT_NULL(c);
        TEST_ASSERT_EQUAL_HEX32(slot_of(BANK0, 1U) + 20U, c->addr);
        TEST_ASSERT_EQUAL_HEX32(want, c->word0);
        TEST_ASSERT_EQUAL_HEX32(want, peek(slot_of(BANK0, 1U) + 20U));
        expect_value(&f, ID_B, 1U, D0, 8U);
        if (variant == 0U) {
            expect_value(&f, ID_A, 2U, D1, 8U);
        } else if (variant == 3U) {
            expect_result(&f, ID_A, FEE_LOST);                        /* complete, but its words 0 to 3 are not there */
        } else {
            expect_result(&f, ID_A, FEE_NO_DATA);
        }
        begin();                                                      /* the next start has nothing left to decide */
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        assert_hygiene();
    }
}

/* @test ARC-NVM-072 : read-only gives the same values from the same image, and programs nothing */
void test_read_only_does_not_decide_the_last_entry(void)
{
    unsigned variant;
    for (variant = 0U; variant < 4U; variant++) {
        fee_t f;
        wflash_fake_reset();
        active_bank_0();
        last_entry(variant);
        begin();
        start_fee(&f, FEE_READ_ONLY, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK0, 1U) + 20U));
        expect_value(&f, ID_B, 1U, D0, 8U);
        if (variant == 0U) {
            expect_value(&f, ID_A, 2U, D1, 8U);
        } else if (variant == 3U) {
            expect_result(&f, ID_A, FEE_LOST);
        } else {
            expect_result(&f, ID_A, FEE_NO_DATA);
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : only the last entry is decided: an earlier one with a blank DECIDED is not programmed by the start */
/* @test ARC-NVM-071 : it is not settled, though: the writing mode copies everything into a clean bank, the read-only mode changes nothing */
void test_an_earlier_entry_with_a_blank_decided_is_left_alone(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        wflash_fake_reset();
        bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
        add_head(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U, true);        /* VALID good, DECIDED blank, and not the last */
        put_valid(BANK0, 0U, ID_B);
        add_data_entry(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U);
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        if (m == 0U) {
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        } else {
            TEST_ASSERT_TRUE(mutations_n() > 0U);
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);                /* the copy in the clean bank */
            TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(slot_of(BANK0, 0U) + 20U));   /* and the old bank is not touched */
        }
        expect_value(&f, ID_B, 1U, D0, 8U);
        expect_value(&f, ID_A, 2U, D1, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : a start without a cut before it programs nothing, also after saves and an invalidation */
/* @test ARC-NVM-071 : a start whose last entry is complete, with settled marks, switches nothing */
/* @test ARC-NVM-071 : after a failed save, whose entry has a no, the next start switches to a clean bank; the starts after that program nothing */
void test_a_start_without_a_cut_before_it_programs_nothing(void)
{
    fee_t f;
    unsigned i;
    uint8_t v[20];
    fill(v, 20U, 5U);
    wflash_fake_reset();
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_A, 1U, v, 20U);
    save_ok(&f, ID_B, 2U, v, 7U);
    TEST_ASSERT_EQUAL_INT(FEE_OK, do_save(&f, ID_C, 1U, v, 3U));
    TEST_ASSERT_TRUE(fee_invalidate(&f, ID_C));
    run_job(&f);
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(&f));
    for (i = 0U; i < 3U; i++) {                                       /* the last entry is complete, every mark is settled */
        wflash_fake_power_cycle();
        begin();
        start_fee(&f, (i == 1U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        expect_value(&f, ID_A, 1U, v, 20U);
        expect_result(&f, ID_C, FEE_NO_DATA);
        assert_hygiene();
    }
    start_fee(&f, FEE_READ_WRITE, true);
    g_spy.fail_write_at = g_spy.write_calls + 2U;                     /* a step that fails: its entry gets no */
    wflash_fake_break_erase(BANK1, 1);                                /* and the second try fails too: the other bank can't be erased */
    TEST_ASSERT_EQUAL_INT(FEE_FAILED, do_save(&f, ID_A, 2U, v, 20U));
    g_spy.fail_write_at = 0U;
    wflash_fake_break_erase(BANK1, 0);
    for (i = 0U; i < 3U; i++) {
        wflash_fake_power_cycle();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        if (i == 0U) {
            TEST_ASSERT_TRUE(mutations_n() > 0U);                     /* the entry with the no is not complete: a clean bank */
            TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        } else {
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        }
        expect_value(&f, ID_A, 1U, v, 20U);
        expect_result(&f, ID_C, FEE_NO_DATA);
        assert_hygiene();
    }
}

/* ================ the bank headers ================ */

/* @test ARC-NVM-070 : a header with ACTIVE good and DECIDED blank gets yes, and only that is programmed */
/* @test ARC-NVM-060 : the bank is active, in both modes; read-only programs nothing */
void test_a_header_with_active_good_and_decided_blank_gets_yes(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        const call_t *c;
        wflash_fake_reset();
        active_bank_0();
        bank_with(BANK1, 2U, FEE_READY, FEE_ACTIVE, FEE_BLANK);
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
        if (m == 0U) {
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
            TEST_ASSERT_EQUAL_HEX32(FEE_BLANK, peek(BANK1 + 40U));
        } else {
            TEST_ASSERT_EQUAL_UINT(2U, writes_n());                   /* DECIDED yes, then SETTLED yes (ARC-NVM-073) */
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
            c = nth_write(0U);
            TEST_ASSERT_NOT_NULL(c);
            TEST_ASSERT_EQUAL_HEX32(BANK1 + 40U, c->addr);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, c->word0);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 40U));
            c = nth_write(1U);
            TEST_ASSERT_NOT_NULL(c);
            TEST_ASSERT_EQUAL_HEX32(BANK1 + 44U, c->addr);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, c->word0);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 44U));
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : an unfinished header (no ACTIVE) gets no, and only that is programmed */
/* @test ARC-NVM-060 : and it never becomes active later, whatever ACTIVE reads at a later start */
void test_an_unfinished_header_gets_no_and_never_becomes_active(void)
{
    fee_t f;
    const call_t *c;
    unsigned m;
    wflash_fake_reset();
    active_bank_0();
    bank_with(BANK1, 2U, FEE_READY, FEE_BLANK, FEE_BLANK);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT(2U, writes_n());                           /* the no of DECIDED, then the no of SETTLED (ARC-NVM-073) */
    c = nth_write(0U);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_HEX32(BANK1 + 40U, c->addr);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, c->word0);
    c = nth_write(1U);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_HEX32(BANK1 + 44U, c->addr);
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, c->word0);
    put_word(BANK1 + 36U, FEE_ACTIVE);                                /* a half-written ACTIVE that reads good now */
    for (m = 0U; m < 2U; m++) {
        begin();
        wflash_fake_power_cycle();
        start_fee(&f, (m == 0U) ? FEE_READ_WRITE : FEE_READ_ONLY, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        expect_value(&f, ID_B, 1U, D0, 8U);
    }
    assert_hygiene();
}

/* A header whose ACTIVE was half-written at the cut: at each start it reads differently. */
static void header_case(unsigned cfg)
{
    fee_t f;
    unsigned i;
    int32_t bank_at_first = -1;
    configure_fake(cfg);
    active_bank_0();
    bank_with(BANK1, 2U, FEE_READY, FEE_ACTIVE, FEE_BLANK);
    wflash_fake_decay_word(BANK1 + 36U);
    (void)snprintf(g_ctx, sizeof g_ctx, "header: cfg=%u", cfg);
    begin();
    for (i = 0U; i < 6U; i++) {
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        if (i == 0U) {
            const call_t *c = nth_write(0U);
            const call_t *s = nth_write(1U);
            bank_at_first = f.active_bank;
            TEST_ASSERT_NOT_NULL_MESSAGE(c, g_ctx);
            TEST_ASSERT_NOT_NULL_MESSAGE(s, g_ctx);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, writes_n(), g_ctx);    /* DECIDED, then SETTLED (ARC-NVM-073) */
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(BANK1 + 40U, c->addr, g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) == (bank_at_first == 1), g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) || (c->word0 == FEE_DECIDED_NO), g_ctx);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(BANK1 + 44U, s->addr, g_ctx);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(c->word0, s->word0, g_ctx);   /* the same decision once more */
        }
        TEST_ASSERT_EQUAL_INT32_MESSAGE(bank_at_first, f.active_bank, g_ctx);   /* decided once */
        if (bank_at_first == 0) {
            expect_value(&f, ID_B, 1U, D0, 8U);
        } else {
            expect_result(&f, ID_B, FEE_NO_DATA);
        }
        wflash_fake_power_cycle();
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(2U, writes_n(), g_ctx);            /* only the first start programmed */
    assert_hygiene();
}

/* @test ARC-NVM-070 : a half-written ACTIVE that reads differently at each start: the header is decided once, at the first */
/* @test ARC-NVM-073 : and SETTLED repeats that decision, programmed after DECIDED */
void test_a_half_written_active_is_decided_once(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        header_case(cfg);
    }
}

/* ================ an entry with no sets no limit (ARC-NVM-021, changed on 2026-12-29) ================ */

/* The entry 0 has good words 0 to 3 and its place, and in DECIDED `no` (or blank if !with_no). Bank 0 is active. */
static void image_with_no_entry(uint16_t place0, bool with_no, uint16_t place1)
{
    bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_head(BANK0, 0U, ID_B, 1U, D0, 8U, place0, false);
    if (with_no) { put_decided(BANK0, 0U, FEE_DECIDED_NO); }
    add_data_entry(BANK0, 1U, ID_A, 4U, D1, 8U, place1);
}

/* @test ARC-NVM-021 : a later entry whose data overlaps the data of an entry with no is read, in both modes */
/* @test ARC-NVM-021 : without the no it counts as damaged, as before (read-only: the writing mode copies, since that DECIDED is blank: ARC-NVM-071) */
void test_the_data_of_an_entry_with_no_does_not_damage_a_later_entry(void)
{
    unsigned m;
    unsigned with_no;
    for (m = 0U; m < 2U; m++) {
        for (with_no = 0U; with_no < 2U; with_no++) {
            fee_t f;
            if ((with_no == 0U) && (m == 1U)) {
                continue;               /* a blank DECIDED before the last entry: the writing mode switches (ARC-NVM-071) */
            }
            wflash_fake_reset();
            image_with_no_entry(0x1FF8U, with_no == 1U, 0x1FF4U);      /* 0x1FF4 .. 0x1FFC overlaps 0x1FF8 .. 0x2000 */
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
            if (with_no == 1U) {
                TEST_ASSERT_EQUAL_UINT32(2U, f.entry_count);          /* the walk of the start went on */
                expect_value(&f, ID_A, 4U, D1, 8U);
            } else {
                expect_result(&f, ID_A, FEE_LOST);
            }
            assert_hygiene();
        }
    }
}

/* @test ARC-NVM-021 : the entries after an entry with no are read although they reach beyond the place of its data */
/* @test ARC-NVM-021 : without the no the search ends there, as before */
void test_the_entries_after_an_entry_with_no_are_read_beyond_its_data_place(void)
{
    unsigned m;
    unsigned with_no;
    for (m = 0U; m < 2U; m++) {
        for (with_no = 0U; with_no < 2U; with_no++) {
            fee_t f;
            if ((with_no == 0U) && (m == 1U)) {
                continue;               /* without the no, the entry 0 is the last one that is reached: the writing mode may settle it */
            }
            wflash_fake_reset();
            image_with_no_entry(0x48U, with_no == 1U, 0x1FF8U);        /* its data would begin where the entry 1 does */
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
            if (with_no == 1U) {
                TEST_ASSERT_EQUAL_UINT32(2U, f.entry_count);
                expect_value(&f, ID_A, 4U, D1, 8U);
            } else {
                expect_result(&f, ID_A, FEE_NO_DATA);
            }
            assert_hygiene();
        }
    }
}

/* @test ARC-NVM-044 : new data still ends below the data of a good entry with no in DECIDED */
void test_new_data_ends_below_the_data_of_an_entry_with_no(void)
{
    fee_t f;
    const uint8_t v[5] = { 9U, 8U, 7U, 6U, 5U };
    unsigned i;
    bool data_write = false;
    wflash_fake_reset();
    bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
    add_head(BANK0, 1U, ID_C, 1U, D0, 8U, 0x1FE8U, false);            /* a cut save with its no: its data would be at 0x1FE8 ... */
    put_decided(BANK0, 1U, FEE_DECIDED_NO);
    add_data_entry(BANK0, 2U, ID_D, 1U, D1, 8U, 0x1FF0U);             /* ... and a complete entry after it: the last one, so no clean bank */
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    save_ok(&f, ID_A, 1U, v, 5U);
    for (i = 0U; i < g_spy.log_n; i++) {
        if ((g_log[i].op == 'W') && (g_log[i].addr >= (BANK0 + 0x1000U))) {
            TEST_ASSERT_EQUAL_HEX32(BANK0 + 0x1FE8U - 8U, g_log[i].addr);   /* ends at 0x1FE8 */
            data_write = true;
        }
    }
    TEST_ASSERT_TRUE(data_write);
    expect_value(&f, ID_A, 1U, v, 5U);
    expect_value(&f, ID_B, 1U, D0, 8U);
    expect_value(&f, ID_D, 1U, D1, 8U);
    assert_hygiene();
}

/* @test ARC-NVM-021 : a cut save whose words 0 to 3 look damaged at one start and good at another: the next save, put at the same place, is read at every later start */
void test_a_save_over_the_place_of_a_half_written_entry_is_read_at_later_starts(void)
{
    unsigned cfg;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        fee_t f;
        const uint8_t v[8] = { 21U, 22U, 23U, 24U, 25U, 26U, 27U, 28U };
        unsigned i;
        configure_fake(cfg);
        wflash_fake_break_erase(BANK1, 1);                            /* no clean bank can be made: the start goes on in this one (ARC-NVM-071) */
        bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
        add_head(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U, false);        /* a cut save: its head, no data, no VALID */
        put_decided(BANK0, 0U, FEE_DECIDED_NO);
        wflash_fake_decay_word(slot_of(BANK0, 0U) + 4U);              /* its word 1 reads differently at each start */
        (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u", cfg);
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        TEST_ASSERT_EQUAL_INT32_MESSAGE(0, f.active_bank, g_ctx);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_OK, do_save(&f, ID_A, 3U, v, 8U), g_ctx);   /* at 0x1FF8 or below it */
        for (i = 0U; i < 6U; i++) {
            wflash_fake_power_cycle();
            start_fee(&f, FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
            expect_value(&f, ID_A, 3U, v, 8U);
        }
        assert_hygiene();
    }
}

/* ================ the clean bank (ARC-NVM-071) ================ */

/* The entry 1 as the last one, and not complete (ARC-NVM-034). variant:
 * 0 head and data, VALID and DECIDED blank (the start gives it a no)   1 head only
 * 2 VALID good, DECIDED no   3 head and data, DECIDED no   4 DECIDED can't be read   5 DECIDED reads neither yes nor no */
#define INCOMPLETE_VARIANTS 6U
static void incomplete_last_entry(unsigned variant)
{
    add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, variant != 1U);
    if (variant == 2U) { put_valid(BANK0, 1U, ID_A); }
    if ((variant == 2U) || (variant == 3U)) {
        put_decided(BANK0, 1U, FEE_DECIDED_NO);
    } else if (variant == 4U) {
        put_decided(BANK0, 1U, 0x12345678U);
        wflash_fake_decay_word(slot_of(BANK0, 1U) + 20U);
        TEST_ASSERT_TRUE(unreadable(slot_of(BANK0, 1U) + 20U));
    } else if (variant == 5U) {
        put_decided(BANK0, 1U, 0x12345678U);
    } else {
        /* DECIDED stays blank */
    }
}

/* Five later starts, each in writing mode: IDLE, bank 1 stays active, nothing is programmed, ID_B as before; ID_A is `a_data` or none. */
static void expect_five_later_starts(const uint8_t *a_data)
{
    fee_t f;
    unsigned i;
    for (i = 0U; i < 5U; i++) {
        wflash_fake_power_cycle();
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());                    /* a clean switch leaves nothing to settle */
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
        expect_value(&f, ID_B, 1U, D0, 8U);
        if (a_data != NULL) {
            expect_value(&f, ID_A, 2U, a_data, 8U);
        } else {
            expect_result(&f, ID_A, FEE_NO_DATA);
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-071 : the last entry is not complete: the start switches to a clean bank, and accepts no request before that */
/* @test ARC-NVM-070 : the no of a blank DECIDED comes first, in the old bank, and nothing else is programmed there */
/* @test ARC-NVM-073 : the new bank is settled by the switch, so five later starts program nothing and give the same values */
void test_a_last_entry_that_is_not_complete_makes_the_start_switch_before_its_first_answer(void)
{
    unsigned variant;
    for (variant = 0U; variant < INCOMPLETE_VARIANTS; variant++) {
        fee_t f;
        unsigned n = 0U;
        wflash_fake_reset();
        active_bank_0();
        incomplete_last_entry(variant);
        begin();
        new_fee(&f, FEE_READ_WRITE, true);
        while ((fee_state(&f) == FEE_STARTING) && (n < 20000U)) {
            TEST_ASSERT_FALSE(fee_write(&f, ID_C, 1U, D0, 4U));       /* no request is accepted before the switch is done */
            TEST_ASSERT_FALSE(fee_read(&f, ID_B, (uint8_t[8]){ 0U }, 8U));
            TEST_ASSERT_TRUE(f.active_bank <= 0);                     /* the old bank is active until the new one is complete */
            main_call(&f);
            n++;
        }
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
        TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);           /* bank 1 was not ready: one erase of every sector */
        TEST_ASSERT_EQUAL_HEX32(FEE_ACTIVE, peek(BANK1 + 36U));
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 40U));
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 44U));
        if (variant == 0U) {
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(slot_of(BANK0, 1U) + 20U));   /* the no, before the switch */
        }
        expect_value(&f, ID_B, 1U, D0, 8U);
        expect_result(&f, ID_A, FEE_NO_DATA);
        assert_hygiene();
        expect_five_later_starts(NULL);
    }
}

/* @test ARC-NVM-071 : a start whose last entry is complete, with settled marks, switches nothing, in both modes */
void test_a_complete_last_entry_with_settled_marks_switches_nothing(void)
{
    unsigned variant;
    unsigned m;
    for (variant = 0U; variant < 2U; variant++) {
        for (m = 0U; m < 2U; m++) {
            fee_t f;
            wflash_fake_reset();
            active_bank_0();
            if (variant == 0U) {
                add_data_entry(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U);        /* VALID and DECIDED yes */
            } else {
                add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, true);         /* DECIDED yes alone: complete too */
                put_decided(BANK0, 1U, FEE_DECIDED_YES);
            }
            begin();
            start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, false);   /* not even the permission to erase is needed */
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
            expect_value(&f, ID_A, 2U, D1, 8U);
            expect_value(&f, ID_B, 1U, D0, 8U);
            assert_hygiene();
        }
    }
}

typedef enum {
    BAD_UNREADABLE = 0,         /* not blank, and can't be read */
    BAD_NEITHER,                /* it reads, and is neither yes nor no */
    BAD_NOT_THERE               /* blank: the program call of the decision takes nothing, and the word still reads blank */
} bad_t;

typedef enum {
    SUBJ_LAST_DECIDED = 0,      /* the DECIDED of the last entry, which is complete by its VALID */
    SUBJ_ACTIVE_SETTLED,        /* the SETTLED of the active bank: ARC-NVM-073 asks for yes */
    SUBJ_OTHER_SETTLED          /* the SETTLED of the other bank (higher number, header not blank): ARC-NVM-073 asks for no */
} subject_t;

static uint32_t subject_addr(subject_t subj)
{
    uint32_t a = slot_of(BANK0, 1U) + 20U;
    if (subj == SUBJ_ACTIVE_SETTLED) { a = BANK0 + 44U; }
    if (subj == SUBJ_OTHER_SETTLED)  { a = BANK1 + 44U; }
    return a;
}

static void put_bad(uint32_t addr, bad_t bad)
{
    if (bad == BAD_UNREADABLE) {
        put_word(addr, 0x12345678U);
        wflash_fake_decay_word(addr);
        TEST_ASSERT_TRUE(unreadable(addr));
    } else if (bad == BAD_NEITHER) {
        put_word(addr, 0x12345678U);
    } else {
        /* stays blank */
    }
}

/* Bank 0 is active with ID_B and ID_A complete, except for the one mark of the subject. */
static void image_bad(subject_t subj, bad_t bad, bool other_ready)
{
    if (subj == SUBJ_ACTIVE_SETTLED) {
        bank_with_s(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES, FEE_BLANK);
        add_data_entry(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
    } else {
        active_bank_0();
    }
    if (subj == SUBJ_LAST_DECIDED) {
        add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, true);
        put_valid(BANK0, 1U, ID_A);
    } else {
        add_data_entry(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U);
    }
    if (subj == SUBJ_OTHER_SETTLED) {
        bank_with_s(BANK1, 5U, FEE_READY, FEE_BLANK, FEE_DECIDED_NO, FEE_BLANK);
    } else if (other_ready) {
        put_word(BANK1 + 32U, FEE_READY);
    } else {
        /* bank 1 is blank: it has no READY, so the switch needs an erase */
    }
    put_bad(subject_addr(subj), bad);
}

/* The mark of the subject is not settled: the start copies everything to a clean bank (ARC-NVM-071). Without the permission
 * to erase, and with an erase to do, it waits in STARTING and fee_erase_due says so. */
static void bad_case(subject_t subj, bad_t bad, bool other_ready)
{
    fee_t f;
    wflash_fake_reset();
    image_bad(subj, bad, other_ready);
    begin();
    if (bad == BAD_NOT_THERE) { g_spy.swallow_addr = subject_addr(subj); }
    new_fee(&f, FEE_READ_WRITE, false);
    if (other_ready) {
        run_start(&f);                                                /* nothing to erase: no permission needed */
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    } else {
        TEST_ASSERT_FALSE(run_start_max(&f, 6000U));
        TEST_ASSERT_EQUAL_INT(FEE_STARTING, fee_state(&f));           /* it waits ... */
        TEST_ASSERT_TRUE(fee_erase_due(&f));                          /* ... and says why */
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        TEST_ASSERT_FALSE(fee_write(&f, ID_C, 1U, D0, 4U));
        TEST_ASSERT_FALSE(fee_read(&f, ID_B, (uint8_t[8]){ 0U }, 8U));
        fee_allow_erase(&f, true);
        TEST_ASSERT_TRUE(fee_erase_due(&f));                          /* still due: not done yet */
        run_start(&f);
        TEST_ASSERT_EQUAL_UINT(SECTORS, g_spy.erase_calls);
    }
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(2U, f.active_number);
    TEST_ASSERT_EQUAL_HEX32(FEE_ACTIVE, peek(BANK1 + 36U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 40U));
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 44U));
    expect_value(&f, ID_B, 1U, D0, 8U);
    expect_value(&f, ID_A, 2U, D1, 8U);
    assert_hygiene();
    expect_five_later_starts(D1);
}

/* @test ARC-NVM-071 : the DECIDED of the last entry can't be read: the start switches to a clean bank, and five later starts give the same values */
void test_an_unreadable_decided_of_the_last_entry_makes_the_start_switch(void)
{
    bad_case(SUBJ_LAST_DECIDED, BAD_UNREADABLE, false);
}

/* @test ARC-NVM-071 : the DECIDED of the last entry reads as neither yes nor no */
void test_a_decided_of_the_last_entry_that_is_neither_yes_nor_no_makes_the_start_switch(void)
{
    bad_case(SUBJ_LAST_DECIDED, BAD_NEITHER, false);
}

/* @test ARC-NVM-071 : the DECIDED of the last entry looks blank after the program call of the yes: not settled */
/* @test ARC-NVM-070 : the decision is read back, and a decision that does not read back is not settled */
void test_a_decided_of_the_last_entry_that_does_not_read_back_makes_the_start_switch(void)
{
    bad_case(SUBJ_LAST_DECIDED, BAD_NOT_THERE, false);
}

/* @test ARC-NVM-071 : the SETTLED of the active bank can't be read */
/* @test ARC-NVM-073 : ARC-NVM-073 asks for a yes in it */
void test_an_unreadable_settled_of_the_active_bank_makes_the_start_switch(void)
{
    bad_case(SUBJ_ACTIVE_SETTLED, BAD_UNREADABLE, false);
}

/* @test ARC-NVM-071 : the SETTLED of the active bank reads as neither yes nor no */
void test_a_settled_of_the_active_bank_that_is_neither_yes_nor_no_makes_the_start_switch(void)
{
    bad_case(SUBJ_ACTIVE_SETTLED, BAD_NEITHER, false);
}

/* @test ARC-NVM-071 : the SETTLED of the active bank looks blank after the program call of the yes */
void test_a_settled_of_the_active_bank_that_does_not_read_back_makes_the_start_switch(void)
{
    bad_case(SUBJ_ACTIVE_SETTLED, BAD_NOT_THERE, false);
}

/* @test ARC-NVM-071 : the SETTLED of the other bank, where ARC-NVM-073 asks for a no, can't be read */
void test_an_unreadable_settled_of_the_other_bank_makes_the_start_switch(void)
{
    bad_case(SUBJ_OTHER_SETTLED, BAD_UNREADABLE, false);
}

/* @test ARC-NVM-071 : the SETTLED of the other bank reads as neither yes nor no */
void test_a_settled_of_the_other_bank_that_is_neither_yes_nor_no_makes_the_start_switch(void)
{
    bad_case(SUBJ_OTHER_SETTLED, BAD_NEITHER, false);
}

/* @test ARC-NVM-071 : the SETTLED of the other bank looks blank after the program call of the no */
void test_a_settled_of_the_other_bank_that_does_not_read_back_makes_the_start_switch(void)
{
    bad_case(SUBJ_OTHER_SETTLED, BAD_NOT_THERE, false);
}

/* @test ARC-NVM-054 : a bank that is ready is the target of that switch without an erase and without the permission */
void test_the_switch_of_the_start_needs_no_erase_when_the_other_bank_is_ready(void)
{
    bad_case(SUBJ_LAST_DECIDED, BAD_NEITHER, true);
    bad_case(SUBJ_ACTIVE_SETTLED, BAD_UNREADABLE, true);
}

/* @test ARC-NVM-072 : read-only never switches, and reads the marks as they are: nothing is programmed */
/* @test ARC-NVM-034 : a good VALID makes the entry complete whatever DECIDED reads (it can't be no) */
void test_read_only_reads_the_same_values_and_programs_nothing_where_the_writing_mode_switches(void)
{
    unsigned subj;
    unsigned bad;
    for (subj = 0U; subj < 3U; subj++) {
        for (bad = 0U; bad < 3U; bad++) {
            fee_t f;
            wflash_fake_reset();
            image_bad((subject_t)subj, (bad_t)bad, false);
            begin();
            start_fee(&f, FEE_READ_ONLY, true);
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
            expect_value(&f, ID_B, 1U, D0, 8U);
            expect_value(&f, ID_A, 2U, D1, 8U);
            assert_hygiene();
        }
    }
}

/* @test ARC-NVM-071 : the copy fails also at the second try (the other bank can't be erased, or not programmed): the start ends in IDLE in the active bank, and every last saved value is read */
void test_a_copy_that_fails_also_at_the_second_try_ends_the_start_in_the_active_bank(void)
{
    unsigned which;
    for (which = 0U; which < 2U; which++) {
        fee_t f;
        unsigned s;
        wflash_fake_reset();
        active_bank_0();
        incomplete_last_entry(0U);
        if (which == 0U) {
            wflash_fake_break_erase(BANK1, 1);                        /* the sector with the header can't be erased */
        } else {
            wflash_fake_break_program(BANK1, 1);                      /* and READY, header and marks can't be programmed */
        }
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
        expect_value(&f, ID_B, 1U, D0, 8U);
        expect_result(&f, ID_A, FEE_NO_DATA);
        for (s = 0U; s < SECTORS; s++) {                              /* two tries, never a third */
            TEST_ASSERT_TRUE(wflash_fake_erase_count(BANK1 + (s * WF_SECTOR_SIZE)) <= 2U);
        }
        TEST_ASSERT_TRUE(g_spy.erase_calls > 0U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-053 : more than 64 IDs in the bank: the start starts no switch, ends in IDLE in the active bank, and every value is read */
/* @test ARC-NVM-071 : the entry that is not complete stays as the marks say */
void test_a_bank_with_more_than_64_ids_is_not_switched_by_the_start(void)
{
    fee_t f;
    unsigned i;
    wflash_fake_reset();
    bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    for (i = 0U; i < 65U; i++) {
        uint8_t d[4];
        d[0] = (uint8_t)i; d[1] = (uint8_t)(i + 1U); d[2] = (uint8_t)(i + 2U); d[3] = (uint8_t)(i + 3U);
        add_data_entry(BANK0, i, (uint16_t)(100U + i), 1U, d, 4U, (uint16_t)(0x1FFCU - (4U * i)));
    }
    add_head(BANK0, 65U, 200U, 1U, D0, 8U, (uint16_t)(0x1FFCU - (4U * 64U) - 8U), false);   /* the last entry is not complete */
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
    TEST_ASSERT_EQUAL_UINT32(1U, f.active_number);
    TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
    TEST_ASSERT_EQUAL_INT(1, g_wflash_fake.blank_check(BANK1, BSIZE));            /* bank 1 was not touched */
    assert_hygiene();
    for (i = 0U; i < 65U; i++) {
        uint8_t d[4];
        d[0] = (uint8_t)i; d[1] = (uint8_t)(i + 1U); d[2] = (uint8_t)(i + 2U); d[3] = (uint8_t)(i + 3U);
        expect_value(&f, (uint16_t)(100U + i), 1U, d, 4U);
        assert_hygiene();
        begin();                                                      /* the log holds one read at a time */
    }
    expect_result(&f, 200U, FEE_NO_DATA);
    assert_hygiene();
}

/* @test ARC-NVM-070 : a decision that can't be programmed (the program call fails) is a decision that does not read back: the start switches */
void test_a_decision_that_cannot_be_programmed_makes_the_start_switch(void)
{
    fee_t f;
    wflash_fake_reset();
    active_bank_0();
    last_entry(0U);                                                   /* VALID good, DECIDED blank: yes would be programmed */
    begin();
    g_spy.fail_write_at = 1U;
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_INT32(1, f.active_bank);
    expect_value(&f, ID_A, 2U, D1, 8U);
    expect_value(&f, ID_B, 1U, D0, 8U);
    assert_hygiene();
    expect_five_later_starts(D1);
}

/* @test ARC-NVM-072 : read-only reads a good VALID with an unreadable DECIDED as complete, and programs nothing */
/* @test ARC-NVM-034 : in writing mode too the value is read, after the switch */
void test_a_good_valid_makes_an_unreadable_decided_harmless(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        wflash_fake_reset();
        image_bad(SUBJ_LAST_DECIDED, BAD_UNREADABLE, true);
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32((m == 0U) ? 0 : 1, f.active_bank);
        if (m == 0U) { TEST_ASSERT_EQUAL_UINT(0U, mutations_n()); }
        expect_value(&f, ID_A, 2U, D1, 8U);
        assert_hygiene();
    }
}

/* ================ the bank that is chosen (ARC-NVM-060) ================ */

#define MARK_UNREADABLE 0xDEAD0001U           /* put in, then made unreadable */

static const uint32_t g_mix_marks[4] = { FEE_BLANK, FEE_DECIDED_YES, FEE_DECIDED_NO, MARK_UNREADABLE };

static void put_mark(uint32_t addr, uint32_t v)
{
    if (v == MARK_UNREADABLE) {
        put_word(addr, 0x12345678U);
        wflash_fake_decay_word(addr);
    } else if (v != FEE_BLANK) {
        put_word(addr, v);
    } else {
        /* blank */
    }
}

/* ARC-NVM-060 as it is written: the decision is what SETTLED says; if that is neither yes nor no, what DECIDED says.
 * Active: the decision is not no, and ACTIVE, or a yes in DECIDED or SETTLED, is good. (The header is valid.) */
static bool mix_is_active(uint32_t decided, uint32_t settled, bool active_good)
{
    uint32_t decision = FEE_BLANK;
    bool     yes_mark;
    if ((settled == FEE_DECIDED_YES) || (settled == FEE_DECIDED_NO)) {
        decision = settled;
    } else if ((decided == FEE_DECIDED_YES) || (decided == FEE_DECIDED_NO)) {
        decision = decided;
    } else {
        /* no decision */
    }
    yes_mark = active_good || (decided == FEE_DECIDED_YES) || (settled == FEE_DECIDED_YES);
    return (decision != FEE_DECIDED_NO) && yes_mark;
}

/* @test ARC-NVM-060 : the bank is chosen by DECIDED and SETTLED for every mix of blank, yes, no and not readable, with ACTIVE good and blank, in both modes */
/* @test ARC-NVM-060 : the bank with the higher number wins if it is active; else the other one, whichever bank it is */
void test_the_bank_is_chosen_by_decided_and_settled_in_every_mix(void)
{
    unsigned orient;
    unsigned m;
    unsigned d;
    unsigned s;
    unsigned a;
    unsigned chose_mix = 0U;
    unsigned chose_fixed = 0U;
    for (orient = 0U; orient < 2U; orient++) {
        uint32_t mixb = (orient == 0U) ? BANK1 : BANK0;
        uint32_t fixb = (orient == 0U) ? BANK0 : BANK1;
        for (m = 0U; m < 2U; m++) {
            for (d = 0U; d < 4U; d++) {
                for (s = 0U; s < 4U; s++) {
                    for (a = 0U; a < 2U; a++) {
                        fee_t f;
                        bool want_mix = mix_is_active(g_mix_marks[d], g_mix_marks[s], a == 1U);
                        int32_t want = want_mix ? ((mixb == BANK1) ? 1 : 0) : ((fixb == BANK1) ? 1 : 0);
                        (void)snprintf(g_ctx, sizeof g_ctx, "orient=%u mode=%u decided=%u settled=%u active=%u", orient, m, d, s, a);
                        wflash_fake_reset();
                        bank_with(fixb, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
                        add_data_entry(fixb, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
                        bank_with_s(mixb, 2U, FEE_READY, (a == 1U) ? FEE_ACTIVE : FEE_BLANK, FEE_BLANK, FEE_BLANK);
                        put_mark(mixb + 40U, g_mix_marks[d]);
                        put_mark(mixb + 44U, g_mix_marks[s]);
                        add_data_entry(mixb, 0U, ID_A, 2U, D1, 8U, 0x1FF8U);
                        begin();
                        new_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, false);   /* a switch would wait for the erase */
                        (void)run_start_max(&f, 20000U);
                        TEST_ASSERT_TRUE_MESSAGE(fee_state(&f) != FEE_BROKEN, g_ctx);
                        TEST_ASSERT_EQUAL_INT32_MESSAGE(want, f.active_bank, g_ctx);
                        if (want_mix) { chose_mix++; } else { chose_fixed++; }
                        if (fee_state(&f) == FEE_IDLE) {
                            if (want_mix) {
                                expect_value(&f, ID_A, 2U, D1, 8U);
                                expect_result(&f, ID_B, FEE_NO_DATA);
                            } else {
                                expect_value(&f, ID_B, 1U, D0, 8U);
                                expect_result(&f, ID_A, FEE_NO_DATA);
                            }
                        }
                        if (m == 0U) { TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, mutations_n(), g_ctx); }
                        assert_hygiene();
                    }
                }
            }
        }
    }
    TEST_ASSERT_TRUE(chose_mix > 0U);
    TEST_ASSERT_TRUE(chose_fixed > 0U);
}

/* ================ SETTLED in the other bank (ARC-NVM-073) ================ */

typedef enum { HDR_INVALID = 0, HDR_LOWER, HDR_HIGHER } hdr_t;

/* The other bank: header not valid, lower or higher than the active bank (number 5), and `extra`, one more word programmed:
 * 0 none (only READY)  1 a word of the header copies  2 ACTIVE  3 DECIDED no  4 SETTLED no */
static void other_bank_image(hdr_t h, unsigned extra)
{
    bank_with(BANK0, 5U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
    add_data_entry(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
    if (h == HDR_INVALID) {
        put_word(BANK1 + 32U, FEE_READY);
        if (extra == 1U) { put_word(BANK1 + 4U, 0x1U); }
    } else {
        bank_with_s(BANK1, (h == HDR_LOWER) ? 3U : 7U, FEE_READY, FEE_BLANK, FEE_BLANK, FEE_BLANK);
    }
    if (extra == 2U) { put_word(BANK1 + 36U, FEE_ACTIVE); }
    if (extra == 3U) { put_word(BANK1 + 40U, FEE_DECIDED_NO); }
    if (extra == 4U) { put_word(BANK1 + 44U, FEE_DECIDED_NO); }
}

/* @test ARC-NVM-073 : the other bank gets a no in SETTLED exactly where it says: a header that is not valid or has a higher number, and a header word other than READY that is not blank */
/* @test ARC-NVM-073 : a valid header with a lower number is the old bank: its SETTLED is left alone */
/* @test ARC-NVM-072 : read-only programs nothing */
void test_the_other_bank_gets_a_no_in_settled_exactly_where_arc_nvm_073_says(void)
{
    unsigned h;
    unsigned extra;
    unsigned m;
    unsigned programmed = 0U;
    unsigned left_alone = 0U;
    for (h = 0U; h < 3U; h++) {
        for (extra = 0U; extra < 5U; extra++) {
            for (m = 0U; m < 2U; m++) {
                fee_t f;
                bool nonblank_word = ((hdr_t)h != HDR_INVALID) || (extra != 0U);
                bool asked = ((hdr_t)h != HDR_LOWER) && nonblank_word;
                bool settled_blank = (extra != 4U);
                unsigned i;
                unsigned at_settled = 0U;
                if (((hdr_t)h == HDR_HIGHER) && (extra == 2U)) {
                    continue;                                         /* ACTIVE good with a higher number: that bank would be the active one */
                }
                (void)snprintf(g_ctx, sizeof g_ctx, "header=%u extra=%u mode=%u", h, extra, m);
                wflash_fake_reset();
                other_bank_image((hdr_t)h, extra);
                begin();
                start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
                TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
                TEST_ASSERT_EQUAL_INT32_MESSAGE(0, f.active_bank, g_ctx);
                TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy.erase_calls, g_ctx);
                for (i = 0U; i < g_spy.log_n; i++) {
                    if ((g_log[i].op == 'W') && (g_log[i].addr == (BANK1 + 44U))) {
                        at_settled++;
                        TEST_ASSERT_EQUAL_HEX32_MESSAGE(FEE_DECIDED_NO, g_log[i].word0, g_ctx);
                    }
                }
                if (m == 0U) {
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, mutations_n(), g_ctx);
                } else if (asked && settled_blank) {
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, at_settled, g_ctx);
                    TEST_ASSERT_EQUAL_HEX32_MESSAGE(FEE_DECIDED_NO, peek(BANK1 + 44U), g_ctx);
                    programmed++;
                } else {
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, at_settled, g_ctx);
                    if (settled_blank) { left_alone++; }
                }
                expect_value(&f, ID_B, 1U, D0, 8U);
                assert_hygiene();
                if (m == 1U) {                                        /* the next start has nothing left to settle */
                    wflash_fake_power_cycle();
                    begin();
                    start_fee(&f, FEE_READ_WRITE, true);
                    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, mutations_n(), g_ctx);
                    assert_hygiene();
                }
            }
        }
    }
    TEST_ASSERT_TRUE(programmed > 0U);
    TEST_ASSERT_TRUE(left_alone > 0U);
}

/* @test ARC-NVM-073 : the DECIDED of the other bank can't be read and its header is higher: a no in SETTLED settles it, no switch is needed */
/* @test ARC-NVM-060 : SETTLED counts before DECIDED: the bank is not active, whatever DECIDED reads */
void test_a_no_in_settled_settles_an_unreadable_decided_of_the_other_bank(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        wflash_fake_reset();
        active_bank_0();
        bank_with_s(BANK1, 2U, FEE_READY, FEE_BLANK, FEE_DECIDED_YES, FEE_BLANK);
        wflash_fake_decay_word(BANK1 + 40U);
        TEST_ASSERT_TRUE(unreadable(BANK1 + 40U));
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
        if (m == 0U) {
            TEST_ASSERT_EQUAL_UINT(0U, mutations_n());                /* read-only: the marks as they read now */
        } else {
            TEST_ASSERT_EQUAL_UINT(1U, writes_n());
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(BANK1 + 44U));
        }
        expect_value(&f, ID_B, 1U, D0, 8U);
        assert_hygiene();
    }
}

/* ================ a blank DECIDED before the last entry is not settled (ARC-NVM-071, F-043) ================ */

#define DIRECT_SEEDS   1000U
#define DIRECT_STARTS  30U

/* The step of the fake at which the save of ID_A (the third entry) programs its VALID: a dry run of the same chip. */
static unsigned valid_step_of_the_save(unsigned cfg, uint16_t len)
{
    fee_t f;
    unsigned before;
    unsigned i;
    unsigned n = 0U;
    bool found = false;
    fill(g_old, 5U, 11U);
    fill(g_oldb, 3U, 31U);
    fill(g_new, len, 99U);
    configure_fake(cfg);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    save_ok(&f, ID_A, 1U, g_old, 5U);
    save_ok(&f, ID_B, 7U, g_oldb, 3U);
    begin();
    before = wflash_fake_steps();
    save_ok(&f, ID_A, 2U, g_new, len);
    for (i = 0U; (i < g_spy.log_n) && (!found); i++) {
        if ((g_log[i].op == 'W') && (g_log[i].addr == (slot_of(BANK0, CUT_ENTRY) + 16U))) {
            n = g_log[i].steps - before;
            found = true;
        }
    }
    TEST_ASSERT_TRUE(found);
    return n;
}

/* @test ARC-NVM-071 : a cut in VALID, a cut in the DECIDED that the next start programs, saves of another ID, then 30 starts:
 * the interrupted value changes at most once, and nothing that was saved is lost (F-043) */
void test_a_cut_valid_and_a_cut_decided_then_saves_of_another_id_change_the_value_at_most_once(void)
{
    unsigned seed;
    for (seed = 1U; seed <= DIRECT_SEEDS; seed++) {
        unsigned cfg = seed + 3U;                                    /* configure_fake: the unstable mode with this seed */
        uint16_t len = g_lens[seed % 3U];
        unsigned n = valid_step_of_the_save(cfg, len);
        fee_t f;
        fee_result_t r;
        unsigned first;
        unsigned last;
        unsigned flips = 0U;
        unsigned i;
        uint8_t b8[3];
        uint8_t b9[3];
        (void)snprintf(g_ctx, sizeof g_ctx, "seed=%u cut in VALID at step %u len=%u", seed, n, (unsigned)len);
        fill(b8, 3U, 41U);
        fill(b9, 3U, 51U);
        (void)setup_cut(cfg, n, len, &r);                            /* the first cut: in VALID */
        begin();
        new_fee(&f, FEE_READ_WRITE, true);
        wflash_fake_fail_after(0);                                   /* the second cut: the first program of the start, the DECIDED */
        (void)run_start_max(&f, 20000U);
        wflash_fake_power_cycle();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
        first = a_version(&f, len);                                  /* the first read takes one of the two */
        last  = first;
        save_ok(&f, ID_B, 8U, b8, 3U);
        save_ok(&f, ID_B, 9U, b9, 3U);
        assert_hygiene();
        begin();
        for (i = 0U; i < DIRECT_STARTS; i++) {
            unsigned v;
            wflash_fake_power_cycle();
            start_fee(&f, FEE_READ_WRITE, true);
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
            v = a_version(&f, len);
            if (v != last) { flips++; last = v; }
            expect_value(&f, ID_B, 9U, b9, 3U);                      /* nothing saved is lost */
            assert_hygiene();
            begin();                                                 /* the call log is short */
        }
        TEST_ASSERT_TRUE_MESSAGE(flips <= 1U, g_ctx);
        assert_hygiene();
    }
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_five_later_starts_give_the_value_of_the_first_one);
    RUN_TEST(test_the_first_start_after_a_cut_programs_only_the_decided_of_the_last_entry);
    RUN_TEST(test_a_second_cut_at_every_step_of_the_first_start);
    RUN_TEST(test_a_new_save_after_a_cut_is_read_at_five_later_starts);
    RUN_TEST(test_read_only_decides_and_programs_nothing);
    RUN_TEST(test_the_last_entry_gets_yes_when_valid_is_good_and_no_when_it_is_not);
    RUN_TEST(test_read_only_does_not_decide_the_last_entry);
    RUN_TEST(test_an_earlier_entry_with_a_blank_decided_is_left_alone);
    RUN_TEST(test_a_start_without_a_cut_before_it_programs_nothing);
    RUN_TEST(test_a_header_with_active_good_and_decided_blank_gets_yes);
    RUN_TEST(test_an_unfinished_header_gets_no_and_never_becomes_active);
    RUN_TEST(test_a_half_written_active_is_decided_once);
    RUN_TEST(test_the_data_of_an_entry_with_no_does_not_damage_a_later_entry);
    RUN_TEST(test_the_entries_after_an_entry_with_no_are_read_beyond_its_data_place);
    RUN_TEST(test_new_data_ends_below_the_data_of_an_entry_with_no);
    RUN_TEST(test_a_save_over_the_place_of_a_half_written_entry_is_read_at_later_starts);
    RUN_TEST(test_a_last_entry_that_is_not_complete_makes_the_start_switch_before_its_first_answer);
    RUN_TEST(test_a_complete_last_entry_with_settled_marks_switches_nothing);
    RUN_TEST(test_an_unreadable_decided_of_the_last_entry_makes_the_start_switch);
    RUN_TEST(test_a_decided_of_the_last_entry_that_is_neither_yes_nor_no_makes_the_start_switch);
    RUN_TEST(test_a_decided_of_the_last_entry_that_does_not_read_back_makes_the_start_switch);
    RUN_TEST(test_an_unreadable_settled_of_the_active_bank_makes_the_start_switch);
    RUN_TEST(test_a_settled_of_the_active_bank_that_is_neither_yes_nor_no_makes_the_start_switch);
    RUN_TEST(test_a_settled_of_the_active_bank_that_does_not_read_back_makes_the_start_switch);
    RUN_TEST(test_an_unreadable_settled_of_the_other_bank_makes_the_start_switch);
    RUN_TEST(test_a_settled_of_the_other_bank_that_is_neither_yes_nor_no_makes_the_start_switch);
    RUN_TEST(test_a_settled_of_the_other_bank_that_does_not_read_back_makes_the_start_switch);
    RUN_TEST(test_the_switch_of_the_start_needs_no_erase_when_the_other_bank_is_ready);
    RUN_TEST(test_read_only_reads_the_same_values_and_programs_nothing_where_the_writing_mode_switches);
    RUN_TEST(test_a_copy_that_fails_also_at_the_second_try_ends_the_start_in_the_active_bank);
    RUN_TEST(test_a_bank_with_more_than_64_ids_is_not_switched_by_the_start);
    RUN_TEST(test_a_decision_that_cannot_be_programmed_makes_the_start_switch);
    RUN_TEST(test_a_good_valid_makes_an_unreadable_decided_harmless);
    RUN_TEST(test_the_bank_is_chosen_by_decided_and_settled_in_every_mix);
    RUN_TEST(test_the_other_bank_gets_a_no_in_settled_exactly_where_arc_nvm_073_says);
    RUN_TEST(test_a_no_in_settled_settles_an_unreadable_decided_of_the_other_bank);
    RUN_TEST(test_a_cut_valid_and_a_cut_decided_then_saves_of_another_id_change_the_value_at_most_once);
    return UNITY_END();
}
