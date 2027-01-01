/*
 * test_fee_long.c — one long random run over all of the Fee (docs/architecture/nvm.md section 6;
 * ADR-0028 D8, D10; REQ-NVM-002, REQ-NVM-003, REQ-NVM-013).
 *
 * What the run does. Random saves and invalidations of random IDs, lengths and versions, with power cuts
 * at random calls of fee_main, on the work-flash fake in its unstable mode (a torn word looks different at
 * each start). The erase permission is taken away and given back at random. A plain model of the values
 * (model_t) is what every read is compared with. Fee is never trusted: no call of the test reads the
 * flash by itself.
 *
 * The model. An ID that was saved with a result has one value. After a cut save it has two candidates, the last
 * saved value and the interrupted one (ADR-0028 D10): the first read takes one of them, and until the ID is saved
 * again the value may change once to the other one (the accepted limit). Any other answer is a fault of Fee.
 *
 * The cuts. They are chosen per call of fee_main, by the kind of call (classify): a save, the bank switch of a save,
 * a start after a cut, the erase in advance. A cut that fell in a start is counted only where a cut came before it.
 * A small controller (behind) raises the chance of a kind whose count is behind its quota, so that each kind has at
 * least MIN_CUTS cuts at the end; the test fails if one has fewer.
 *
 * A failure prints the seed and the step (the number of the request in that seed): run the seed again and it is
 * the same run. The fake, and the random numbers, start from the seed.
 *
 * Not random (second test): a start without a cut before it, with the other bank already prepared, makes no erase
 * and no program call.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "unity.h"
#include "fee.h"
#include "fee_format.h"
#include "wflash_fake.h"

#define BSIZE           0x2000U
#define BANK0           WF_BASE
#define BANK1           (WF_BASE + BSIZE)

#define NIDS            8U          /* the IDs of the run */
#define MAXLEN          800U        /* 8 IDs of this length and a new entry still fit in a bank */
#define MAXCAND         16U         /* candidates of one ID (after cut saves of it, one after the other) */

#define SEEDS           100U
#define OPS_PER_SEED    2500U
#define OPS_TOTAL       (SEEDS * OPS_PER_SEED)      /* 250 000 saves and invalidations (the CR asks for 20 000; the owner raised it) */
#define MIN_CUTS        2500U       /* per kind of cut (the CR asks for 200; the owner raised it with the seeds) */
#define QUOTA           3250U       /* what the controller aims at, so that MIN_CUTS is reached with room */
#define CLEAR_ATTEMPTS_CUT 3U       /* the first attempts of a clear may be cut; later ones are not, so the loop ends */
#define TIME_LIMIT_S    30.0

#define F_CUT           1U          /* main_once: this call may be cut */
#define F_TOGGLE        2U          /* main_once: the permission to erase may change */

static const fee_area_t g_area = { { BANK0, BANK1 }, BSIZE };
static const uint16_t   g_ids[NIDS] = { 1U, 2U, 3U, 17U, 100U, 101U, 1000U, 4000U };

/* ---- random numbers ---- */

static uint32_t g_rng;

static uint32_t rnd(void)
{
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static uint32_t below(uint32_t n)
{
    return rnd() % n;
}

static bool one_in(uint32_t n)
{
    return below(n) == 0U;
}

/* ---- a failure says where ---- */

static uint32_t g_seed;
static uint32_t g_step;
static char     g_msg[200];

/* The last events of the run, printed with a failure (a ring). */
#define TRACE_N 80U
static char     g_trace[TRACE_N][120];
static unsigned g_trace_n;

static void trace_add(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(g_trace[g_trace_n % TRACE_N], sizeof g_trace[0], fmt, ap);
    va_end(ap);
    g_trace_n++;
}

static void fail(const char *what)
{
    unsigned i;
    (void)snprintf(g_msg, sizeof g_msg, "seed=%u step=%u: %s", (unsigned)g_seed, (unsigned)g_step, what);
    (void)printf("FAILED %s\n", g_msg);
    for (i = (g_trace_n > TRACE_N) ? (g_trace_n - TRACE_N) : 0U; i < g_trace_n; i++) {
        (void)printf("  trace: %s\n", g_trace[i % TRACE_N]);
    }
    TEST_FAIL_MESSAGE(g_msg);
}

/* ---- the model ---- */

typedef struct {
    bool     present;
    uint8_t  version;
    uint16_t len;
    uint8_t  data[MAXLEN];
} val_t;

typedef struct {
    val_t    v[MAXCAND];
    unsigned n;             /* 1: the value is known. More: the last saved one and the interrupted ones */
    int      cur;           /* the candidate the first read took, -1 before it */
    unsigned flips_left;    /* 1: the value may still change once to another candidate */
} model_t;

static model_t g_model[NIDS];
static val_t   g_nv;        /* the value of the request that runs */

static void model_reset(void)
{
    unsigned i;
    memset(g_model, 0, sizeof g_model);
    for (i = 0U; i < NIDS; i++) {
        g_model[i].n = 1U;
        g_model[i].cur = -1;
    }
}

static void model_saved(model_t *m, const val_t *nv)
{
    m->v[0] = *nv;
    m->n = 1U;
    m->cur = -1;
    m->flips_left = 0U;
}

/* A cut save: the value is the old one or the new one. What is still possible from before stays possible. */
static void model_cut(model_t *m, const val_t *nv)
{
    val_t    keep[MAXCAND];
    unsigned n = 0U;
    unsigned k;
    for (k = 0U; k < m->n; k++) {
        if ((m->cur < 0) || ((int)k == m->cur) || (m->flips_left > 0U)) {
            keep[n] = m->v[k];
            n++;
        }
    }
    if (n >= (MAXCAND - 1U)) {
        fail("the model has too many candidates for one ID");
    }
    keep[n] = *nv;
    n++;
    for (k = 0U; k < n; k++) {
        m->v[k] = keep[k];
    }
    m->n = n;
    m->cur = -1;
    m->flips_left = 1U;
}

static bool val_matches(const val_t *v, fee_result_t res, const fee_info_t *info, const uint8_t *data)
{
    bool ok;
    if (!v->present) {
        ok = (res == FEE_NO_DATA);
    } else {
        ok = (res == FEE_OK) && (info->version == v->version) && (info->length == v->len) &&
             (memcmp(data, v->data, v->len) == 0);
    }
    return ok;
}

/* ---- the run ---- */

typedef enum { K_NONE = 0, K_SAVE, K_SWITCH, K_START, K_ADV } kind_t;

#define COVER_N     10U     /* 0: a sector of the erase of a switch, 1 to 9: what a switch programs (fee_sw_step_t) */

static bool     g_allowed;
static bool     g_denied_seen;      /* the permission was off at some call of the running request */
static uint32_t g_ops_done;         /* requests so far, over all seeds */
static unsigned g_cuts[5];          /* by kind_t */
static unsigned g_cover[COVER_N];
static unsigned g_saves_ok;
static unsigned g_saves_erase_needed;
static unsigned g_saves_switched;
static unsigned g_invalidations;
static unsigned g_restarts;

static unsigned g_clears;           /* clears that ended with FEE_OK */
static unsigned g_clears_cut;       /* attempts of a clear that a power cut ended */
static unsigned g_clears_denied;    /* clears called without the permission: FEE_ERASE_NEEDED */
static bool     g_broken_ok;        /* a start may end in FEE_BROKEN (after a cut clear) */

static uint8_t g_rbuf[1024];

/* A spy between Fee and the fake: it counts the calls that change the flash, and the erase calls made while
 * the permission to erase (g_allowed) was off: Fee must make none. */
static unsigned g_spy_writes;
static unsigned g_spy_erases;
static unsigned g_spy_unpermitted;

static int spy_read(uint32_t addr, uint8_t *dst, size_t len)
{
    return g_wflash_fake.read(addr, dst, len);
}

static int spy_write(uint32_t addr, const uint8_t *src, size_t len)
{
    g_spy_writes++;
    return g_wflash_fake.write(addr, src, len);
}

static int spy_erase(uint32_t addr)
{
    g_spy_erases++;
    if (!g_allowed) {
        g_spy_unpermitted++;
    }
    return g_wflash_fake.erase_sector(addr);
}

static int spy_blank(uint32_t addr, size_t len)
{
    return g_wflash_fake.blank_check(addr, len);
}

static int spy_read_checked(uint32_t addr, uint8_t *dst, size_t len)
{
    return g_wflash_fake.read_checked(addr, dst, len);
}

static const hal_flash_if_t g_spy_if = {
    .read = spy_read,
    .write = spy_write,
    .erase_sector = spy_erase,
    .erase_range = NULL,
    .sector_size = WF_SECTOR_SIZE,
    .program_row_size = 4U,
    .blank_check = spy_blank,
    .read_checked = spy_read_checked,
};

static void check_permission_kept(void)
{
    if (g_spy_unpermitted != 0U) {
        fail("Fee made an erase call while the permission to erase was off");
    }
}

static bool sw_is_mark(const fee_t *f)
{
    bool r = false;
    if (f->sw_phase == FEE_SW_PROGRAM) {
        r = (f->sw_step == FEE_SWS_READY) || (f->sw_step == FEE_SWS_HEADER) || (f->sw_step == FEE_SWS_ACTIVE) ||
            (f->sw_step == FEE_SWS_BANK_DECIDED) || (f->sw_step == FEE_SWS_BANK_SETTLED);
    }
    return r;
}

/* What the next call of fee_main is, as far as a cut goes. `heavy`: a mark that the design relies on. */
static kind_t classify(const fee_t *f, bool *heavy)
{
    kind_t k = K_NONE;
    *heavy = false;
    if (f->state == FEE_STARTING) {
        k = K_START;
        if (f->phase == FEE_PH_SWITCH) {
            *heavy = sw_is_mark(f);
        } else if (f->phase == FEE_PH_DECIDE) {
            *heavy = true;
        } else {
            /* the other phases of a start are reads */
        }
    } else if ((f->state == FEE_BUSY) && (f->job == FEE_JOB_SAVE)) {
        if (f->wr_phase == FEE_WR_SWITCH) {
            k = K_SWITCH;
            *heavy = sw_is_mark(f);
        } else {
            k = K_SAVE;
        }
    } else if (((f->state == FEE_IDLE) || (f->state == FEE_BUSY_INTERNAL)) && f->adv_pending && f->erase_allowed) {
        k = K_ADV;
    } else {
        /* a read, or nothing to do */
    }
    return k;
}

/* Which part of a switch a call is (-1: none), for the table of what was cut. */
static int cover_index(const fee_t *f, kind_t k)
{
    int r = -1;
    if ((k == K_SWITCH) || ((k == K_START) && (f->phase == FEE_PH_SWITCH))) {
        if (f->sw_phase == FEE_SW_ERASE_SECTOR) {
            r = 0;
        } else if (f->sw_phase == FEE_SW_PROGRAM) {
            r = 1 + (int)f->sw_step;
        } else {
            /* reads */
        }
    }
    return r;
}

static bool behind(kind_t k)
{
    return ((uint64_t)g_cuts[k] * OPS_TOTAL) < ((uint64_t)QUOTA * (g_ops_done + 1U));
}

static bool cut_chosen(kind_t k, bool heavy)
{
    static const uint32_t base[5] = { 0U, 600U, 250U, 250U, 100U };
    uint32_t den = heavy ? 20U : base[k];
    if (behind(k)) {
        den = heavy ? 3U : (den / 8U);
    }
    return one_in(den);
}

static void set_allowed(fee_t *f, bool allowed)
{
    g_allowed = allowed;
    fee_allow_erase(f, allowed);
}

/* One call of fee_main. Returns true if the power was cut in it: nothing may be called on `f` any more, but a restart. */
static bool main_once(fee_t *f, unsigned flags)
{
    bool     fired = false;
    bool     armed = false;
    kind_t   k = K_NONE;
    int      cov = -1;
    unsigned before = wflash_fake_steps();

    if ((flags & F_TOGGLE) != 0U) {
        if (g_allowed) {
            if (one_in(1500U)) { set_allowed(f, false); }
        } else if (one_in(60U)) {
            set_allowed(f, true);
        } else {
            /* stays off */
        }
    }
    if (!g_allowed) {
        g_denied_seen = true;
    }
    if ((flags & F_CUT) != 0U) {
        bool heavy = false;
        k = classify(f, &heavy);
        if ((k != K_NONE) && cut_chosen(k, heavy)) {
            cov = cover_index(f, k);
            armed = true;
            wflash_fake_fail_after(0);      /* the first erase or program step of this call is cut */
        }
    }
    fee_main(f);
    if (armed) {
        if (wflash_fake_steps() != before) {
            fired = true;
            g_cuts[k]++;
            if (cov >= 0) { g_cover[cov]++; }
            trace_add("power cut: kind=%u part=%d", (unsigned)k, cov);
        } else {
            wflash_fake_fail_after(-1);     /* a read: there was nothing to cut */
        }
    }
    check_permission_kept();
    return fired;
}

static void read_id(fee_t *f, unsigned idx, fee_result_t *res, fee_info_t *info)
{
    unsigned n = 0U;
    memset(g_rbuf, 0xEE, sizeof g_rbuf);
    if (!fee_read(f, g_ids[idx], g_rbuf, (uint16_t)sizeof g_rbuf)) {
        fail("a read was refused");
    }
    while (fee_state(f) == FEE_BUSY) {
        (void)main_once(f, 0U);
        n++;
        if (n > 1000000U) { fail("a read does not end"); }
    }
    *res = fee_result(f);
    *info = fee_info(f);
}

/* Every read matches the model. */
static void verify_id(fee_t *f, unsigned idx)
{
    fee_result_t res;
    fee_info_t   info;
    model_t     *m = &g_model[idx];
    char         what[120];

    read_id(f, idx, &res, &info);
    trace_add("read id=%u res=%d ver=%u len=%u | model n=%u cur=%d flips=%u", (unsigned)g_ids[idx], (int)res,
              (unsigned)info.version, (unsigned)info.length, m->n, m->cur, m->flips_left);
    if (m->n == 1U) {
        if (!val_matches(&m->v[0], res, &info, g_rbuf)) {
            (void)snprintf(what, sizeof what, "id %u read gives result %d version %u length %u, the model has %s (ver %u len %u)",
                           (unsigned)g_ids[idx], (int)res, (unsigned)info.version, (unsigned)info.length,
                           m->v[0].present ? "a value" : "no value", (unsigned)m->v[0].version, (unsigned)m->v[0].len);
            fail(what);
        }
    } else if ((m->cur >= 0) && val_matches(&m->v[m->cur], res, &info, g_rbuf)) {
        /* the same as the first read */
    } else {
        int      j = -1;
        unsigned k;
        for (k = 0U; (k < m->n) && (j < 0); k++) {
            if (val_matches(&m->v[k], res, &info, g_rbuf)) { j = (int)k; }
        }
        if (j < 0) {
            (void)snprintf(what, sizeof what, "id %u read gives result %d version %u length %u: neither the last saved nor the interrupted value",
                           (unsigned)g_ids[idx], (int)res, (unsigned)info.version, (unsigned)info.length);
            fail(what);
        } else if (m->cur < 0) {
            m->cur = j;                 /* the first read after a cut save */
        } else if (m->flips_left == 0U) {
            for (k = 0U; k < m->n; k++) {
                trace_add("candidate %u: present=%d ver=%u len=%u", k, (int)m->v[k].present, (unsigned)m->v[k].version, (unsigned)m->v[k].len);
            }
            (void)snprintf(what, sizeof what, "id %u changed more than once between the last saved and the interrupted value", (unsigned)g_ids[idx]);
            fail(what);
        } else {
            m->cur = j;
            m->flips_left = 0U;         /* the accepted limit of ADR-0028 D10: once */
        }
    }
}

/* The first read of a cut ID comes first, then every ID. */
static void sweep(fee_t *f)
{
    unsigned i;
    for (i = 0U; i < NIDS; i++) {
        if ((g_model[i].n > 1U) && (g_model[i].cur < 0)) { verify_id(f, i); }
    }
    for (i = 0U; i < NIDS; i++) {
        verify_id(f, i);
    }
}

/* Power comes back and Fee starts. `cuts`: the start may be cut (it follows a cut). A cut start is followed by another start. */
static void restart(fee_t *f, bool cuts)
{
    unsigned n = 0U;
    bool     again = true;
    while (again) {
        again = false;
        wflash_fake_power_cycle();
        trace_add("power back, start (cuts allowed: %d)", (int)cuts);
        if (fee_init(f, &g_area, &g_spy_if, FEE_READ_WRITE) != FEE_INIT_OK) {
            fail("fee_init refused");
        }
        g_allowed = (below(4U) != 0U);
        fee_allow_erase(f, g_allowed);
        g_restarts++;
        while ((fee_state(f) == FEE_STARTING) && !again) {
            if (main_once(f, F_TOGGLE | (cuts ? F_CUT : 0U))) {
                again = true;
            }
            n++;
            if (n > 3000000U) { fail("the start does not end"); }
        }
    }
    if ((fee_state(f) != FEE_IDLE) && (fee_state(f) != FEE_BUSY_INTERNAL) && !(g_broken_ok && (fee_state(f) == FEE_BROKEN))) {
        fail("the start did not end in IDLE");
    }
}

/* One attempt of fee_clear, with the permission on. The first attempts are cut at a random step of the clear; a cut shows
 * as a result other than FEE_OK (every flash call after it fails). Returns true if it was cut: the caller restarts. */
static bool clear_attempt(fee_t *f, unsigned attempt)
{
    unsigned     n = 0U;
    bool         cut_armed = (attempt < CLEAR_ATTEMPTS_CUT) && !one_in(4U);
    fee_result_t r;

    set_allowed(f, true);
    if (!fee_clear(f)) {
        fail("fee_clear was refused");
    }
    if (cut_armed) {
        wflash_fake_fail_after((int)below(150U));   /* a clear is 128 erases and 5 programs */
    }
    while (fee_state(f) == FEE_BUSY) {
        (void)main_once(f, 0U);
        n++;
        if (n > 100000U) { fail("a clear does not end"); }
    }
    r = fee_result(f);
    if (r == FEE_OK) {
        wflash_fake_fail_after(-1);                 /* the cut was set after the last step: no cut */
        if (fee_state(f) != FEE_IDLE) {
            fail("a clear ended with FEE_OK, and the state is not IDLE");
        }
    } else if (cut_armed && (r == FEE_FAILED) && (fee_state(f) == FEE_BROKEN)) {
        g_clears_cut++;
    } else {
        fail("a clear ended with a result other than FEE_OK, and no cut was set");
    }
    return r != FEE_OK;
}

/* fee_clear now and then. Without the permission: FEE_ERASE_NEEDED, and nothing changes. With it: after a cut, call it again until it ends with
 * FEE_OK (in between the state may be BROKEN), and then no ID has data. */
static void clear_op(fee_t *f)
{
    trace_add("fee_clear");
    if (one_in(4U)) {
        fee_state_t before = fee_state(f);
        unsigned    n = 0U;
        set_allowed(f, false);
        if (!fee_clear(f)) {
            fail("fee_clear was refused without the permission to erase");
        }
        while (fee_state(f) == FEE_BUSY) {
            (void)main_once(f, 0U);
            n++;
            if (n > 100000U) { fail("a clear without the permission does not end"); }
        }
        if ((fee_result(f) != FEE_ERASE_NEEDED) || (fee_state(f) != before)) {
            fail("a clear without the permission did not end with FEE_ERASE_NEEDED and the state as it was");
        }
        g_clears_denied++;
        verify_id(f, below(NIDS));
    } else {
        unsigned attempt = 0U;
        while (clear_attempt(f, attempt)) {
            attempt++;
            g_broken_ok = true;
            restart(f, true);
            g_broken_ok = false;
            if ((fee_state(f) != FEE_IDLE) && (fee_state(f) != FEE_BUSY_INTERNAL) && (fee_state(f) != FEE_BROKEN)) {
                fail("the start after a cut clear ended in an unexpected state");
            }
        }
        g_clears++;
        model_reset();
        sweep(f);
    }
}

static void after_cut(fee_t *f)
{
    restart(f, true);
    sweep(f);
}

static void make_value(val_t *v, bool inval)
{
    uint32_t r = below(10U);
    uint32_t i;
    memset(v, 0, sizeof *v);
    if (!inval) {
        v->present = true;
        v->version = (uint8_t)below(256U);
        if (r < 5U) {
            v->len = (uint16_t)(1U + below(40U));
        } else if (r < 9U) {
            v->len = (uint16_t)(1U + below(300U));
        } else {
            v->len = (uint16_t)(1U + below(MAXLEN));
        }
        for (i = 0U; i < v->len; i++) {
            v->data[i] = (uint8_t)rnd();
        }
    }
}

/* Calls of fee_main with no request: the erase in advance goes on, and may be cut. */
static void idle(fee_t *f, uint32_t calls)
{
    uint32_t i;
    for (i = 0U; i < calls; i++) {
        if (main_once(f, F_CUT | F_TOGGLE)) {
            after_cut(f);
            return;
        }
    }
}

/* One save or invalidation of a random ID. */
static void do_op(fee_t *f)
{
    unsigned     idx = below(NIDS);
    bool         inval = one_in(6U);
    bool         cut = false;
    bool         accepted;
    unsigned     n = 0U;
    fee_result_t r;
    char         what[100];

    make_value(&g_nv, inval);
    g_denied_seen = !g_allowed;
    if (inval) {
        accepted = fee_invalidate(f, g_ids[idx]);
        g_invalidations++;
    } else {
        accepted = fee_write(f, g_ids[idx], g_nv.version, g_nv.data, g_nv.len);
    }
    if (!accepted) {
        fail("a request was refused");
    }
    while (fee_state(f) == FEE_BUSY) {
        if (main_once(f, F_CUT | F_TOGGLE)) {
            cut = true;
            break;
        }
        n++;
        if (n > 3000000U) { fail("a save does not end"); }
    }
    g_ops_done++;
    trace_add("request: id=%u %s ver=%u len=%u, %s, result=%d", (unsigned)g_ids[idx], inval ? "invalidate" : "save",
              (unsigned)g_nv.version, (unsigned)g_nv.len, cut ? "CUT" : "ended", (int)fee_result(f));
    if (cut) {
        model_cut(&g_model[idx], &g_nv);
        after_cut(f);
    } else {
        r = fee_result(f);
        if (fee_state(f) != FEE_IDLE) {
            fail("a save ended, and the state is not IDLE");
        }
        if (f->wr_switched) { g_saves_switched++; }
        if (r == FEE_OK) {
            model_saved(&g_model[idx], &g_nv);
            g_saves_ok++;
        } else if (r == FEE_ERASE_NEEDED) {
            if (!g_denied_seen) {
                fail("FEE_ERASE_NEEDED, but the erase was allowed during the whole save");
            }
            g_saves_erase_needed++;
        } else {
            (void)snprintf(what, sizeof what, "a save of id %u ended with result %d, not FEE_OK or FEE_ERASE_NEEDED", (unsigned)g_ids[idx], (int)r);
            fail(what);
        }
        verify_id(f, idx);
        verify_id(f, below(NIDS));
    }
}

static void run_seed(uint32_t seed)
{
    fee_t    f;
    uint32_t op;

    g_seed = seed;
    g_step = 0U;
    g_rng = (seed * 2654435761U) | 1U;
    wflash_fake_reset();
    wflash_fake_set_torn_mode(WF_TORN_UNSTABLE);
    wflash_fake_set_seed(seed);
    model_reset();
    restart(&f, false);                         /* a new chip is formatted */
    sweep(&f);

    for (op = 0U; op < OPS_PER_SEED; op++) {
        g_step = op;
        if (one_in(8U)) {
            set_allowed(&f, below(3U) != 0U);
        }
        if (!one_in(4U)) {
            idle(&f, below(260U));
        }
        if (one_in(60U)) {
            restart(&f, false);                 /* a power cycle without a cut */
            sweep(&f);
        }
        if (one_in(300U)) {
            clear_op(&f);
        }
        do_op(&f);
        if ((op % 250U) == 249U) {
            sweep(&f);
        }
    }
    g_step = OPS_PER_SEED;
    set_allowed(&f, true);
    restart(&f, false);
    sweep(&f);
    if ((wflash_fake_cpu_reads() != 0U) || (wflash_fake_reprogram_violations() != 0U) || (wflash_fake_out_of_range() != 0U)) {
        fail("the flash was read by the CPU, a word was programmed twice, or a call was out of range");
    }
}

void setUp(void) { wflash_fake_reset(); }

void tearDown(void) {}

/* @test ARC-NVM-034 : over 20 000 saves and invalidations with random power cuts, in the unstable mode, every read matches the model: a value is complete or it is not, and the answer is the last saved or the interrupted one */
/* @test ARC-NVM-070 : the same run: after every cut the start decides what the cut left open, and all starts after it give one answer (at most one change between the two values) */
/* @test ARC-NVM-071 : the same run: a cut save is followed by a copy into a clean bank, and cuts in that start, in the bank switch of a save and in the erase in advance lose no saved value */
/* @test ARC-NVM-073 : the same run: the cuts fall in every mark of a switch, SETTLED included, and in the starts after a cut */
void test_long_random_run_with_power_cuts_matches_the_model(void)
{
    clock_t      t0 = clock();
    double       secs;
    uint32_t     s;
    unsigned     k;
    char         what[120];

    memset(g_cuts, 0, sizeof g_cuts);
    memset(g_cover, 0, sizeof g_cover);
    g_ops_done = 0U;
    g_spy_erases = 0U;
    g_spy_unpermitted = 0U;
    for (s = 1U; s <= SEEDS; s++) {
        run_seed(s);
    }
    secs = (double)(clock() - t0) / (double)CLOCKS_PER_SEC;
    (void)printf("fee long run: %u requests, %u saved, %u erase needed, %u invalidations, %u saves switched, %u starts\n",
                 (unsigned)g_ops_done, g_saves_ok, g_saves_erase_needed, g_invalidations, g_saves_switched, g_restarts);
    (void)printf("fee long run: cuts in a save %u, in a bank switch %u, in a start after a cut %u, in the erase in advance %u; %.1f s\n",
                 g_cuts[K_SAVE], g_cuts[K_SWITCH], g_cuts[K_START], g_cuts[K_ADV], secs);
    (void)printf("fee long run: cuts by part of a switch (sector, READY, header, entry head, data, VALID, DECIDED, ACTIVE, bank DECIDED, SETTLED):");
    for (k = 0U; k < COVER_N; k++) { (void)printf(" %u", g_cover[k]); }
    (void)printf("\n");
    (void)printf("fee long run: clears %u ended with FEE_OK, %u attempts cut, %u without the permission; %u erase calls, %u without the permission\n",
                 g_clears, g_clears_cut, g_clears_denied, g_spy_erases, g_spy_unpermitted);

    g_step = OPS_PER_SEED;
    TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy_unpermitted, "an erase call while the permission to erase was off");
    TEST_ASSERT_TRUE_MESSAGE(g_spy_erases > 0U, "the spy saw no erase call");
    TEST_ASSERT_TRUE_MESSAGE(g_clears > 0U, "no clear ended with FEE_OK");
    TEST_ASSERT_TRUE_MESSAGE(g_clears_cut > 0U, "no clear was cut");
    TEST_ASSERT_TRUE_MESSAGE(g_clears_denied > 0U, "no clear was called without the permission");
    TEST_ASSERT_EQUAL_UINT32(OPS_TOTAL, g_ops_done);
    for (k = (unsigned)K_SAVE; k <= (unsigned)K_ADV; k++) {
        if (g_cuts[k] < MIN_CUTS) {
            (void)snprintf(what, sizeof what, "only %u cuts of kind %u (1 save, 2 bank switch, 3 start after a cut, 4 erase in advance), at least %u are needed",
                           g_cuts[k], k, MIN_CUTS);
            TEST_FAIL_MESSAGE(what);
        }
    }
    for (k = 0U; k < COVER_N; k++) {
        TEST_ASSERT_TRUE_MESSAGE(g_cover[k] > 0U, "a part of the bank switch was never cut");
    }
    TEST_ASSERT_TRUE_MESSAGE(g_saves_ok > 0U, "no save ended with FEE_OK");
    TEST_ASSERT_TRUE_MESSAGE(g_saves_erase_needed > 0U, "no save ended with FEE_ERASE_NEEDED: the permission was never missing");
    TEST_ASSERT_TRUE_MESSAGE(g_saves_switched > 0U, "no save switched the bank");
    TEST_ASSERT_TRUE_MESSAGE(secs < TIME_LIMIT_S, "the run took 30 s or more");
}

/* ======================= not random ======================= */

static void fill_value(uint8_t *p, uint16_t len, uint8_t seed)
{
    uint16_t i;
    for (i = 0U; i < len; i++) { p[i] = (uint8_t)(seed + (13U * i) + 1U); }
}

static void quiet_save(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t  d[256];
    unsigned n = 0U;
    fill_value(d, len, (uint8_t)(id + version));
    TEST_ASSERT_TRUE(fee_write(f, id, version, d, len));
    while (fee_state(f) == FEE_BUSY) {
        fee_main(f);
        n++;
        TEST_ASSERT_TRUE(n < 100000U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(f));
}

static void quiet_expect(fee_t *f, uint16_t id, uint8_t version, uint16_t len)
{
    uint8_t  d[256];
    uint8_t  buf[256];
    unsigned n = 0U;
    fill_value(d, len, (uint8_t)(id + version));
    TEST_ASSERT_TRUE(fee_read(f, id, buf, (uint16_t)sizeof buf));
    while (fee_state(f) == FEE_BUSY) {
        fee_main(f);
        n++;
        TEST_ASSERT_TRUE(n < 100000U);
    }
    TEST_ASSERT_EQUAL_INT(FEE_OK, fee_result(f));
    TEST_ASSERT_EQUAL_UINT8(version, fee_info(f).version);
    TEST_ASSERT_EQUAL_UINT16(len, fee_info(f).length);
    TEST_ASSERT_EQUAL_MEMORY(d, buf, len);
}

/* @test ARC-NVM-071 : a start with no cut before it, and with the other bank already prepared, copies nothing: no erase and no program call, in 10 starts in a row, and 200 calls of fee_main after each */
/* @test ARC-NVM-070 : the same: nothing is decided at such a start, because nothing is open */
/* @test ARC-NVM-073 : the same: SETTLED is programmed only where ARC-NVM-073 asks for it, and it is not asked for here */
void test_a_start_without_a_cut_and_with_the_other_bank_prepared_makes_no_erase_and_no_program_call(void)
{
    fee_t    f;
    unsigned i;
    unsigned n;
    uint8_t  round;

    wflash_fake_reset();
    g_spy_writes = 0U;
    g_spy_erases = 0U;
    TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_WRITE));
    fee_allow_erase(&f, true);
    n = 0U;
    while ((fee_state(&f) == FEE_STARTING) && (n < 100000U)) { fee_main(&f); n++; }
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));

    /* values, until a switch made the second bank active (the number is then 2 or more) */
    for (round = 1U; (f.active_number < 2U) && (round < 250U); round++) {
        quiet_save(&f, 10U, round, 200U);
        quiet_save(&f, 11U, round, 60U);
    }
    TEST_ASSERT_TRUE(f.active_number >= 2U);
    quiet_save(&f, 12U, 7U, 5U);
    round--;

    /* the erase in advance of the old bank ends */
    n = 0U;
    while ((fee_erase_due(&f) || (fee_state(&f) != FEE_IDLE)) && (n < 10000U)) { fee_main(&f); n++; }
    TEST_ASSERT_FALSE(fee_erase_due(&f));
    TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));

    for (i = 0U; i < 10U; i++) {
        wflash_fake_power_cycle();              /* no cut: power goes off between two calls */
        g_spy_writes = 0U;
        g_spy_erases = 0U;
        TEST_ASSERT_EQUAL_INT(FEE_INIT_OK, fee_init(&f, &g_area, &g_spy_if, FEE_READ_WRITE));
        fee_allow_erase(&f, true);
        n = 0U;
        while ((fee_state(&f) == FEE_STARTING) && (n < 100000U)) { fee_main(&f); n++; }
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        for (n = 0U; n < 200U; n++) { fee_main(&f); }
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy_erases, "an erase call in a start without a cut");
        TEST_ASSERT_EQUAL_UINT_MESSAGE(0U, g_spy_writes, "a program call in a start without a cut");
        TEST_ASSERT_FALSE(fee_erase_due(&f));
        TEST_ASSERT_EQUAL_INT(FEE_IDLE, fee_state(&f));
        quiet_expect(&f, 10U, round, 200U);
        quiet_expect(&f, 11U, round, 60U);
        quiet_expect(&f, 12U, 7U, 5U);
    }
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_reprogram_violations());
    TEST_ASSERT_EQUAL_UINT(0U, wflash_fake_cpu_reads());
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_a_start_without_a_cut_and_with_the_other_bank_prepared_makes_no_erase_and_no_program_call);
    RUN_TEST(test_long_random_run_with_power_cuts_matches_the_model);
    return UNITY_END();
}
