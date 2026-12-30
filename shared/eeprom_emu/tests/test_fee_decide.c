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
 * Tests whose name starts with test_interim_ describe what the start does until the bank switch is built:
 * where a decision cannot be made and a clean bank would be needed (ARC-NVM-071), the state is BROKEN.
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
#define ID_A        3U
#define ID_B        4U
#define ID_C        7U
#define CFG_ALL_MODES 28U                        /* 4 modes, then the seeds 1 to 24 of the unstable one */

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
    unsigned fail_write_at;     /* the nth write returns -1 and programs nothing */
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

static void bank_with(uint32_t addr, uint32_t number, uint32_t ready, uint32_t active, uint32_t decided)
{
    uint32_t w[8];
    TEST_ASSERT_TRUE(fee_header_build(number, BSIZE, w));
    put_words(addr, w, 8U);
    if (ready != FEE_BLANK)   { put_word(addr + 32U, ready); }
    if (active != FEE_BLANK)  { put_word(addr + 36U, active); }
    if (decided != FEE_BLANK) { put_word(addr + 40U, decided); }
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

/* One cut, then the first start: it programs yes or no into the DECIDED of the last entry, and nothing else. */
static bool first_start_case(unsigned cfg, unsigned n, uint16_t len)
{
    fee_t f;
    fee_result_t r;
    bool whole;
    uint32_t w;
    bool valid_ok;
    const call_t *c;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy.erase_calls, g_ctx);
    TEST_ASSERT_TRUE_MESSAGE(writes_n() <= 1U, g_ctx);
    c = nth_write(0U);
    if (c != NULL) {
        valid_ok = peek_ok(slot_of(BANK0, CUT_ENTRY) + 16U, &w) && (w == fee_valid_word(ID_A));
        TEST_ASSERT_EQUAL_HEX32_MESSAGE(slot_of(BANK0, CUT_ENTRY) + 20U, c->addr, g_ctx);
        TEST_ASSERT_EQUAL_UINT_MESSAGE(4U, c->len, g_ctx);
        TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) || (c->word0 == FEE_DECIDED_NO), g_ctx);
        TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) == valid_ok, g_ctx);   /* yes if VALID is good, else no */
        if (c->word0 == FEE_DECIDED_YES) { g_yes_n++; } else { g_no_n++; }
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-070 : after a cut, the first start programs yes or no into the blank DECIDED of the last entry, and nothing else */
void test_the_first_start_after_a_cut_programs_only_the_decided_of_the_last_entry(void)
{
    unsigned cfg;
    g_yes_n = 0U;
    g_no_n = 0U;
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
}

static bool     g_save_whole;                                         /* the first cut did not reach the save */
static unsigned g_second_cuts;                                        /* second cuts that hit a step of the start */

/* A second cut at step m of that first start. The starts after it give the old value or the new one, whole;
 * an earlier value is never lost. true if the first start was not cut at all. */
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
    for (i = 0U; i < 4U; i++) {
        unsigned m0 = mutations_n();
        start_fee(&f, FEE_READ_WRITE, true);
        if (fee_state(&f) == FEE_BROKEN) {
            /* only where a clean bank would be needed (ARC-NVM-071): the DECIDED can't be read */
            TEST_ASSERT_TRUE_MESSAGE(unreadable(slot_of(BANK0, CUT_ENTRY) + 20U) || unreadable(BANK0 + 40U) ||
                                     unreadable(BANK1 + 40U), g_ctx);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(m0, mutations_n(), g_ctx);  /* and nothing is programmed then */
        } else {
            TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
            (void)a_version(&f, len);                                 /* the old or the new one, never a mix */
            expect_value(&f, ID_B, 7U, g_oldb, 3U);                   /* a value that was saved is never lost */
        }
        wflash_fake_power_cycle();
    }
    assert_hygiene();
    return second_whole;
}

/* @test ARC-NVM-070 : a second cut at every step of the first start after a cut: the old or the new value, never a mix, nothing lost */
void test_a_second_cut_at_every_step_of_the_first_start(void)
{
    unsigned cfg;
    g_second_cuts = 0U;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            do {
                unsigned m = 0U;
                while (!second_cut_case(cfg, n, m, g_lens[k])) {
                    m++;
                    TEST_ASSERT_TRUE(m < 100U);
                }
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            } while (!g_save_whole);                                  /* ends on a save that was not cut */
        }
    }
    TEST_ASSERT_TRUE(g_second_cuts > 100U);                           /* the first start does program, and was cut */
}

/* A cut, the first start, a new save of the same ID, and five later starts. true if the cut did not reach the save. */
static bool new_save_case(unsigned cfg, unsigned n, uint16_t len, unsigned *ok_runs)
{
    fee_t f;
    fee_result_t r;
    bool whole;
    unsigned i;
    (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u cut n=%u len=%u", cfg, n, (unsigned)len);
    whole = setup_cut(cfg, n, len, &r);
    start_fee(&f, FEE_READ_WRITE, true);
    if (fee_state(&f) == FEE_IDLE) {
        fill(g_newer, 40U, 55U);
        if (do_save(&f, ID_A, 3U, g_newer, 40U) == FEE_OK) {
            (*ok_runs)++;
            for (i = 0U; i < 5U; i++) {
                wflash_fake_power_cycle();
                start_fee(&f, FEE_READ_WRITE, true);
                TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
                expect_value(&f, ID_A, 3U, g_newer, 40U);
                expect_value(&f, ID_B, 7U, g_oldb, 3U);
            }
        }
    }
    assert_hygiene();
    return whole;
}

/* @test ARC-NVM-070 : a cut at every step of a save, in every mode and with the seeds 1 to 24: if the next start is IDLE and a new save is OK, five later starts give it */
/* @test ARC-NVM-021 : the entry of the cut save has no, or its value was decided: it never damages the new entry */
void test_a_new_save_after_a_cut_is_read_at_five_later_starts(void)
{
    unsigned cfg;
    unsigned ok_runs = 0U;
    for (cfg = 0U; cfg < CFG_ALL_MODES; cfg++) {
        unsigned k;
        for (k = 0U; k < 3U; k++) {
            unsigned n = 0U;
            while (!new_save_case(cfg, n, g_lens[k], &ok_runs)) {
                n++;
                TEST_ASSERT_TRUE(n < 400U);
            }
        }
    }
    TEST_ASSERT_TRUE(ok_runs > 100U);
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
        TEST_ASSERT_EQUAL_UINT(1U, writes_n());
        TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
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

/* @test ARC-NVM-070 : only the last entry is decided: an earlier one with a blank DECIDED stays as it is */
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
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        expect_value(&f, ID_B, 1U, D0, 8U);
        expect_value(&f, ID_A, 2U, D1, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : a start without a cut before it programs nothing, also after saves, an invalidation and a failed save */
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
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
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
            TEST_ASSERT_EQUAL_UINT(1U, writes_n());
            TEST_ASSERT_EQUAL_UINT(0U, g_spy.erase_calls);
            c = nth_write(0U);
            TEST_ASSERT_NOT_NULL(c);
            TEST_ASSERT_EQUAL_HEX32(BANK1 + 40U, c->addr);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, c->word0);
            TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(BANK1 + 40U));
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
    TEST_ASSERT_EQUAL_UINT(1U, writes_n());
    c = nth_write(0U);
    TEST_ASSERT_NOT_NULL(c);
    TEST_ASSERT_EQUAL_HEX32(BANK1 + 40U, c->addr);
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
            bank_at_first = f.active_bank;
            TEST_ASSERT_NOT_NULL_MESSAGE(c, g_ctx);
            TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, writes_n(), g_ctx);
            TEST_ASSERT_EQUAL_HEX32_MESSAGE(BANK1 + 40U, c->addr, g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) == (bank_at_first == 1), g_ctx);
            TEST_ASSERT_TRUE_MESSAGE((c->word0 == FEE_DECIDED_YES) || (c->word0 == FEE_DECIDED_NO), g_ctx);
        }
        TEST_ASSERT_EQUAL_INT32_MESSAGE(bank_at_first, f.active_bank, g_ctx);   /* decided once */
        if (bank_at_first == 0) {
            expect_value(&f, ID_B, 1U, D0, 8U);
        } else {
            expect_result(&f, ID_B, FEE_NO_DATA);
        }
        wflash_fake_power_cycle();
    }
    TEST_ASSERT_EQUAL_UINT_MESSAGE(1U, writes_n(), g_ctx);            /* only the first start programmed */
    assert_hygiene();
}

/* @test ARC-NVM-070 : a half-written ACTIVE that reads differently at each start: the header is decided once, at the first */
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
/* @test ARC-NVM-021 : without the no it counts as damaged, as before */
void test_the_data_of_an_entry_with_no_does_not_damage_a_later_entry(void)
{
    unsigned m;
    unsigned with_no;
    for (m = 0U; m < 2U; m++) {
        for (with_no = 0U; with_no < 2U; with_no++) {
            fee_t f;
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
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        const uint8_t v[5] = { 9U, 8U, 7U, 6U, 5U };
        unsigned i;
        bool data_write = false;
        wflash_fake_reset();
        bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
        add_data_entry(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U);
        add_head(BANK0, 1U, ID_C, 1U, D0, 8U, 0x1FE8U, false);        /* a cut save ... */
        if (m == 1U) {
            put_decided(BANK0, 1U, FEE_DECIDED_NO);                   /* ... that has its no already, or gets it now */
        }
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_NO, peek(slot_of(BANK0, 1U) + 20U));
        begin();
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
        assert_hygiene();
    }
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
        bank_with(BANK0, 1U, FEE_READY, FEE_ACTIVE, FEE_DECIDED_YES);
        add_head(BANK0, 0U, ID_B, 1U, D0, 8U, 0x1FF8U, false);        /* a cut save: its head, no data, no VALID */
        put_decided(BANK0, 0U, FEE_DECIDED_NO);
        wflash_fake_decay_word(slot_of(BANK0, 0U) + 4U);              /* its word 1 reads differently at each start */
        (void)snprintf(g_ctx, sizeof g_ctx, "cfg=%u", cfg);
        begin();
        start_fee(&f, FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT_MESSAGE(FEE_IDLE, fee_state(&f), g_ctx);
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

/* ================ where a clean bank would be needed: BROKEN until the bank switch is built ================ */

/* The entry 1: head, data and no VALID, and its DECIDED is a word that can't be read. */
static void unreadable_decided_last_entry(bool valid_good)
{
    active_bank_0();
    add_head(BANK0, 1U, ID_A, 2U, D1, 8U, 0x1FF0U, true);
    if (valid_good) { put_valid(BANK0, 1U, ID_A); }
    wflash_fake_decay_word(slot_of(BANK0, 1U) + 20U);
    TEST_ASSERT_TRUE(unreadable(slot_of(BANK0, 1U) + 20U));
}

/* @test ARC-NVM-070 : the DECIDED of the last entry can't be read and VALID is not good: the outcome is open, so BROKEN, nothing programmed */
/* @test ARC-NVM-072 : read-only has nothing to decide: it reads the entry as incomplete */
void test_interim_an_unreadable_decided_of_the_last_entry_is_broken_in_writing_mode(void)
{
    fee_t f;
    wflash_fake_reset();
    unreadable_decided_last_entry(false);
    begin();
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
    TEST_ASSERT_FALSE(fee_write(&f, ID_A, 1U, D0, 4U));
    TEST_ASSERT_FALSE(fee_read(&f, ID_A, (uint8_t[4]){ 0U }, 4U));
    start_fee(&f, FEE_READ_ONLY, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
    expect_result(&f, ID_A, FEE_NO_DATA);
    expect_value(&f, ID_B, 1U, D0, 8U);
    assert_hygiene();
}

/* @test ARC-NVM-034 : with a good VALID the entry is complete whatever DECIDED reads (it can't be no): no decision, no BROKEN */
void test_a_good_valid_makes_an_unreadable_decided_harmless(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        wflash_fake_reset();
        unreadable_decided_last_entry(true);
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        expect_value(&f, ID_A, 2U, D1, 8U);
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : the DECIDED of a bank header can't be read and the bank is not active by ACTIVE: BROKEN, nothing programmed */
void test_interim_an_unreadable_decided_of_a_header_is_broken_in_writing_mode(void)
{
    unsigned m;
    for (m = 0U; m < 2U; m++) {
        fee_t f;
        wflash_fake_reset();
        active_bank_0();
        bank_with(BANK1, 2U, FEE_READY, FEE_BLANK, FEE_DECIDED_YES);
        wflash_fake_decay_word(BANK1 + 40U);
        TEST_ASSERT_TRUE(unreadable(BANK1 + 40U));
        begin();
        start_fee(&f, (m == 0U) ? FEE_READ_ONLY : FEE_READ_WRITE, true);
        TEST_ASSERT_EQUAL_UINT(0U, mutations_n());
        if (m == 0U) {
            TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));           /* read-only: the marks as they read now */
            TEST_ASSERT_EQUAL_INT32(0, f.active_bank);
        } else {
            TEST_ASSERT_EQUAL_INT(FEE_BROKEN, fee_state(&f));
        }
        assert_hygiene();
    }
}

/* @test ARC-NVM-070 : a decision that can't be programmed does not stop the start: the entry is read as the marks say now */
void test_a_decision_that_cannot_be_programmed_does_not_stop_the_start(void)
{
    fee_t f;
    wflash_fake_reset();
    active_bank_0();
    last_entry(0U);                                                   /* VALID good, DECIDED blank: yes would be programmed */
    begin();
    g_spy.fail_write_at = 1U;
    start_fee(&f, FEE_READ_WRITE, true);
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
    TEST_ASSERT_EQUAL_UINT(1U, writes_n());
    expect_value(&f, ID_A, 2U, D1, 8U);
    g_spy.fail_write_at = 0U;
    wflash_fake_power_cycle();
    start_fee(&f, FEE_READ_WRITE, true);                              /* the next start decides it */
    TEST_ASSERT_EQUAL_HEX32(FEE_DECIDED_YES, peek(slot_of(BANK0, 1U) + 20U));
    expect_value(&f, ID_A, 2U, D1, 8U);
    assert_hygiene();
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
    RUN_TEST(test_interim_an_unreadable_decided_of_the_last_entry_is_broken_in_writing_mode);
    RUN_TEST(test_a_good_valid_makes_an_unreadable_decided_harmless);
    RUN_TEST(test_interim_an_unreadable_decided_of_a_header_is_broken_in_writing_mode);
    RUN_TEST(test_a_decision_that_cannot_be_programmed_does_not_stop_the_start);
    return UNITY_END();
}
