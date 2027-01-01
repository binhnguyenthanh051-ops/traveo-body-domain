/*
 * fee.c — Fee: the interface, the start, the read job, and in writing mode the first format of a
 * new chip, the decisions after a power cut and the save job (ADR-0028 D2, D3, D4, D6, D10, D11).
 * See fee.h and docs/architecture/nvm.md sections 2.2, 5.1, 5.3 and 6.2.
 *
 * Everything runs in small steps, one flash call per fee_main(): a blank check or a read of at
 * most 32 bytes, or one program or erase call. The start reads both header copies and the marks
 * ACTIVE, DECIDED and SETTLED of each bank, then picks the active bank (the decision is what SETTLED says,
 * else what DECIDED says) and walks its entries (words 0 to 3, VALID and DECIDED of each). Without an active
 * bank the entries decide whether there is data. In writing mode the start then programs yes or no into a
 * blank DECIDED of the last entry and of the bank headers, and SETTLED where ARC-NVM-073 asks for it, each
 * read back; and a chip without data is formatted, after an erase if bank 0 is not blank. If the last entry is
 * not complete, or a decision is not settled, the start then copies everything into a clean bank, with the
 * switch of a save (ARC-NVM-071). The start of the writing mode ends by looking at the other bank: is READY
 * good and all else blank? In read-only mode nothing is decided, erased or programmed.
 *
 * A save that does not fit, or whose data place is not blank, switches the bank first (nvm.md 5.2):
 * the target is erased if it is not ready (and only while erases are allowed), gets its header, a
 * copy of the newest value of every ID of the index (read twice, to check its CRC before it is
 * copied), and last ACTIVE and DECIDED. The old bank is not touched. The save then goes on in the
 * new bank. A step that fails in the switch erases the target and runs the switch once more; if
 * that fails too, the save ends with FEE_FAILED and the old bank stays active. A step that fails
 * in an entry gives it *no* in DECIDED, and the save switches the bank and writes the entry once
 * more in it. Never a third try (ARC-NVM-043, 055).
 */
#include <stddef.h>

#include "fee.h"
#include "fee_format.h"

#define FEE_BANK_SIZE_MAX     0x10000U      /* the place of the data has 16 bits */
#define FEE_BANK_NUMBER_MAX   0xFFFFFFFEU   /* bank numbers go from 1 to this (Table 5, ARC-NVM-063) */

#define HDR_COPY_BYTES        16U
#define HDR_COPY_CRC_BYTES    12U           /* format, number and size */
#define HDR_READY_OFFSET      32U           /* word 8 */
#define HDR_ACTIVE_OFFSET     36U           /* word 9 */
#define HDR_DECIDED_OFFSET    40U           /* word 10 */
#define HDR_SETTLED_OFFSET    44U           /* word 11: the decision of word 10 once more (ARC-NVM-073) */
#define HDR_BYTES             48U           /* 12 words: the first entry follows */
#define ENTRY_BYTES           24U           /* 6 words */
#define ENTRY_HEAD_BYTES      16U           /* words 0 to 3 */
#define MARK_BYTES            4U

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

/* ---- the flash, only through the interface, only as ARC-NVM-020 says ---- */

/* @impl ARC-NVM-002 : the flash is reached through hal_flash_if_t only */
/* @impl ARC-NVM-020 : a blank check first; 1 = blank (nothing to read), 0 = not blank, <0 = error */
static int flash_blank(const fee_t *f, uint32_t addr, uint32_t len)
{
    return f->flash->blank_check(addr, (size_t)len);
}

/* @impl ARC-NVM-020 : the only read is read_checked, and the caller has seen "not blank" first */
static bool flash_read(fee_t *f, uint32_t addr, uint32_t len)
{
    return f->flash->read_checked(addr, f->buf, (size_t)len) == 0;
}

/* @impl ARC-NVM-011 : one program call; its bytes are in wbuf, and the read back is set up for them */
static bool flash_program(fee_t *f, uint32_t addr, uint32_t len)
{
    f->vf_addr = addr;
    f->vf_len  = len;
    f->vf_read = false;
    return f->flash->write(addr, f->wbuf, (size_t)len) == 0;
}

typedef enum
{
    FEE_VF_PENDING = 0,
    FEE_VF_GOOD,
    FEE_VF_BAD,                 /* still blank, can't be read, or reads back different */
    FEE_VF_ERROR                /* the blank check itself failed: nothing is known (ARC-NVM-022) */
} fee_vf_t;

/* @impl ARC-NVM-040 : every program call is read back, blank check first (ARC-NVM-020), then compared with what was written */
static fee_vf_t verify_step(fee_t *f)
{
    fee_vf_t r = FEE_VF_PENDING;

    if (!f->vf_read) {
        int b = flash_blank(f, f->vf_addr, f->vf_len);
        if (b < 0) {
            r = FEE_VF_ERROR;
        } else if (b == 1) {
            r = FEE_VF_BAD;
        } else {
            f->vf_read = true;
        }
    } else {
        uint32_t i;
        bool same = flash_read(f, f->vf_addr, f->vf_len);
        f->vf_read = false;
        for (i = 0U; same && (i < f->vf_len); i++) {
            same = (f->buf[i] == f->wbuf[i]);
        }
        r = same ? FEE_VF_GOOD : FEE_VF_BAD;
    }
    return r;
}

/* ---- fee_init ---- */

/* Everything of the read job at rest. */
static void read_job_reset(fee_t *f)
{
    f->rd_id        = 0U;
    f->rd_dst       = NULL;
    f->rd_size      = 0U;
    f->rd_phase     = FEE_RD_SLOT_BLANK;
    f->rd_slot      = 0U;
    f->rd_low       = f->area.bank_size;
    f->cur_head_ok  = false;
    f->cur_valid    = FEE_BLANK;
    f->cur_decided  = FEE_BLANK;
    f->cur_dec_blank = false;
    f->cur_dec_bad   = false;
    f->cand         = FEE_CAND_NONE;
    f->cand_entry.block_id = 0U;
    f->cand_entry.version  = 0U;
    f->cand_entry.kind     = FEE_KIND_LOST;
    f->cand_entry.length   = 0U;
    f->cand_entry.place    = 0U;
    f->cand_entry.data_crc = 0U;
    f->cur_entry    = f->cand_entry;
    f->rd_off       = 0U;
    f->rd_crc       = FEE_CRC32_INIT;
}

/* ---- the index of IDs (ARC-NVM-053) ---- */

static void index_reset(fee_t *f)
{
    uint32_t i;
    for (i = 0U; i < FEE_INDEX_MAX; i++) {
        f->ix_id[i]   = 0U;
        f->ix_slot[i] = 0U;
        f->ix_len[i]  = 0U;
        f->ix_kind[i] = (uint8_t)FEE_CAND_NONE;
    }
    for (i = 0U; i < FEE_INDEX_MAX; i++) {
        f->ix_conv[i] = false;
    }
    f->ix_count = 0U;
    f->ix_over  = false;
}

/* @impl ARC-NVM-053 : the index holds 64 IDs; a 65th sets ix_over, and no switch starts after that (a read never uses the index) */
/* The entry in slot `slot` of the active bank is the newest complete entry of `id`. */
static void index_note(fee_t *f, uint16_t id, uint32_t slot, fee_cand_t kind, uint32_t padded_len)
{
    uint32_t i;
    uint32_t pos = FEE_INDEX_MAX;
    for (i = 0U; (i < (uint32_t)f->ix_count) && (pos == FEE_INDEX_MAX); i++) {
        if (f->ix_id[i] == id) {
            pos = i;
        }
    }
    if ((pos == FEE_INDEX_MAX) && ((uint32_t)f->ix_count < FEE_INDEX_MAX)) {
        pos = (uint32_t)f->ix_count;
        f->ix_id[pos] = id;
        f->ix_count++;
    }
    /* Full: only IDs with data count (ARC-NVM-053). A new ID takes the place of an invalidated one; an invalidated
     * ID that is new needs none, as a switch does not copy it. */
    for (i = 0U; (i < FEE_INDEX_MAX) && (pos == FEE_INDEX_MAX) && (kind != FEE_CAND_INVALIDATED); i++) {
        if (f->ix_kind[i] == (uint8_t)FEE_CAND_INVALIDATED) {
            pos = i;
            f->ix_id[pos] = id;
        }
    }
    if (pos == FEE_INDEX_MAX) {
        if (kind != FEE_CAND_INVALIDATED) {
            f->ix_over = true;
        }
    } else {
        f->ix_slot[pos] = (uint16_t)slot;
        f->ix_len[pos]  = (uint16_t)padded_len;
        f->ix_kind[pos] = (uint8_t)kind;
    }
}

static fee_cand_t cand_of_kind(fee_kind_t kind)
{
    fee_cand_t c = FEE_CAND_INVALIDATED;
    if (kind == FEE_KIND_DATA) {
        c = FEE_CAND_DATA;
    } else if (kind == FEE_KIND_LOST) {
        c = FEE_CAND_LOST;
    } else {
        /* invalidated */
    }
    return c;
}

static bool flash_complete(const hal_flash_if_t *flash)
{
    return (flash->erase_sector != NULL) && (flash->write != NULL) && (flash->blank_check != NULL) &&
           (flash->read_checked != NULL) && (flash->sector_size != 0U);
}

/* @impl ARC-NVM-003 : a bank size and place that can't work are refused before any flash access */
static fee_init_t check_area(const fee_area_t *area, uint32_t sector)
{
    fee_init_t r = FEE_INIT_OK;
    uint32_t   size = area->bank_size;
    uint32_t   i;

    if ((size == 0U) || (size > FEE_BANK_SIZE_MAX) || ((size % sector) != 0U)) {
        r = FEE_INIT_BAD_SIZE;
    } else {
        for (i = 0U; i < 2U; i++) {
            if (area->bank_addr[i] > ((0xFFFFFFFFU - size) + 1U)) {
                r = FEE_INIT_BAD_SIZE;          /* the bank would run past the address space */
            }
        }
    }
    if (r == FEE_INIT_OK) {
        for (i = 0U; i < 2U; i++) {
            if ((area->bank_addr[i] % sector) != 0U) {
                r = FEE_INIT_UNALIGNED;
            }
        }
    }
    if (r == FEE_INIT_OK) {
        uint32_t a = area->bank_addr[0];
        uint32_t b = area->bank_addr[1];
        uint32_t distance = (a < b) ? (b - a) : (a - b);
        if (distance < size) {
            r = FEE_INIT_OVERLAP;
        }
    }
    return r;
}

/* @impl ARC-NVM-003 : fee_init refuses a configuration that can't work, and touches no flash */
fee_init_t fee_init(fee_t *f, const fee_area_t *area, const hal_flash_if_t *flash, fee_mode_t mode)
{
    fee_init_t r;

    if (f == NULL) {
        r = FEE_INIT_NO_FEE;
    } else if (area == NULL) {
        r = FEE_INIT_NO_AREA;
    } else if (flash == NULL) {
        r = FEE_INIT_NO_FLASH;
    } else if (!flash_complete(flash)) {
        r = FEE_INIT_FLASH_INCOMPLETE;
    } else {
        r = check_area(area, flash->sector_size);
    }

    if (r == FEE_INIT_OK) {
        uint32_t i;
        f->area          = *area;
        f->flash         = flash;
        f->mode          = mode;
        f->state         = FEE_STARTING;
        f->result        = FEE_NONE;
        f->info.version  = 0U;
        f->info.length   = 0U;
        f->erase_allowed = false;       /* Table 3: right after fee_init, erases are not allowed */
        f->active_bank   = -1;
        f->active_number = 0U;
        f->phase         = FEE_PH_HEADER_BLANK;
        f->scan_bank     = 0U;
        f->scan_copy     = 0U;
        for (i = 0U; i < 2U; i++) {
            f->scan[i].valid        = false;
            f->scan[i].other_format = false;
            f->scan[i].active_mark  = false;
            f->scan[i].decided_yes  = false;
            f->scan[i].decided_no   = false;
            f->scan[i].decided_blank = false;
            f->scan[i].decided_bad  = false;
            f->scan[i].settled_yes   = false;
            f->scan[i].settled_no    = false;
            f->scan[i].settled_blank = false;
            f->scan[i].settled_bad   = false;
            f->scan[i].nonblank      = false;
            f->scan[i].trace        = false;
            f->scan[i].number       = 0U;
        }
        f->entry_count   = 0U;
        f->low_data      = area->bank_size;
        f->walk_low      = area->bank_size;
        f->dec_headers   = false;
        f->walk_by_limit = false;
        f->last_dec      = FEE_DEC_NONE;
        f->last_limits   = false;
        f->last_complete = true;
        f->last_unsettled = false;
        f->last_open     = false;
        f->earlier_open  = false;
        f->last_slot     = 0U;
        f->dec_step      = 0U;
        f->dec_pending   = false;
        f->dec_cur       = 0U;
        f->start_unsettled = false;
        f->sw_pending    = false;
        f->sw_start      = false;
        for (i = 0U; i < sizeof f->buf; i++) {
            f->buf[i]  = 0U;
            f->wbuf[i] = 0U;
        }
        f->blank_off = 0U;
        f->er_index  = 0U;
        f->fmt_step  = 0U;
        f->fmt_retry = false;
        f->vf_addr   = 0U;
        f->vf_len    = 0U;
        f->vf_read   = false;
        f->job       = FEE_JOB_NONE;
        f->wr_id      = 0U;
        f->wr_version = 0U;
        f->wr_kind    = FEE_KIND_DATA;
        f->wr_src     = NULL;
        f->wr_length  = 0U;
        f->wr_phase   = FEE_WR_PREPARE;
        f->wr_step    = FEE_WS_HEAD;
        f->wr_slot    = 0U;
        f->wr_place   = 0U;
        f->wr_off     = 0U;
        f->wr_issued  = false;
        for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
            f->wr_head[i] = 0U;
            f->sw_head[i] = 0U;
        }
        f->wr_switched = false;
        f->wr_tries    = 1U;
        f->wr_result   = FEE_PENDING;
        f->wr_must_switch = false;
        f->sw_tries    = 1U;
        index_reset(f);
        f->other_ready  = false;
        f->rs_off       = 0U;
        f->rs_read      = false;
        f->adv_pending  = false;
        f->adv_step     = FEE_ADV_SECTOR;
        f->adv_index    = 0U;
        f->clr_phase    = FEE_CLR_BEGIN;
        f->clr_prev     = FEE_IDLE;
        f->clr_bank     = 1U;
        f->clr_index    = 0U;
        f->clr_step     = 0U;
        f->sw_phase     = FEE_SW_ERASE_DECIDED_BLANK;
        f->sw_step      = FEE_SWS_READY;
        f->sw_target    = 1U;
        f->sw_touched   = false;
        f->sw_i         = 0U;
        f->sw_slots     = 0U;
        f->sw_low       = area->bank_size;
        f->sw_er_index  = 0U;
        f->sw_entry.block_id = 0U;
        f->sw_entry.version  = 0U;
        f->sw_entry.kind     = FEE_KIND_LOST;
        f->sw_entry.length   = 0U;
        f->sw_entry.place    = 0U;
        f->sw_entry.data_crc = 0U;
        f->sw_src_place = 0U;
        f->sw_src_crc   = 0U;
        f->sw_off       = 0U;
        f->sw_crc       = FEE_CRC32_INIT;
        read_job_reset(f);
    }
    return r;
}

/* ---- the start ---- */

/* @impl ARC-NVM-063 : a header copy counts only with a number from 1 to 0xFFFFFFFE, and this area's bank size */
/* @impl ARC-NVM-062 : a copy with a good CRC but another format is noted, whatever else the bank holds */
static void judge_header_copy(fee_t *f)
{
    fee_bank_scan_t *s = &f->scan[f->scan_bank];
    uint32_t         w[FEE_HEADER_COPY_WORDS];
    fee_header_t     h;
    uint32_t         i;

    for (i = 0U; i < FEE_HEADER_COPY_WORDS; i++) {
        w[i] = le32(&f->buf[4U * i]);
    }
    if (fee_header_copy_valid(w, &h)) {
        if ((!s->valid) && (h.bank_number >= 1U) && (h.bank_number <= FEE_BANK_NUMBER_MAX) &&
            (h.bank_size == f->area.bank_size)) {
            s->valid  = true;
            s->number = h.bank_number;
        }
    } else if (w[3] == fee_crc32(f->buf, HDR_COPY_CRC_BYTES)) {
        s->other_format = true;
    } else {
        /* damaged: the other copy may still be good */
    }
}

/* @impl ARC-NVM-060 : the decision of a bank is what SETTLED says; if that is neither yes nor no, what DECIDED says */
static bool bank_decision_is_no(const fee_bank_scan_t *s)
{
    return s->settled_no || ((!s->settled_yes) && s->decided_no);
}

/* @impl ARC-NVM-060 : a bank is active when its header is valid, its decision is not no, and ACTIVE or a yes in DECIDED or SETTLED is good */
static bool bank_is_active(const fee_bank_scan_t *s)
{
    return s->valid && (s->active_mark || s->decided_yes || s->settled_yes) && (!bank_decision_is_no(s));
}

/* The walk through the entries ends here: the start is over. */
static void start_done(fee_t *f, fee_state_t state)
{
    f->state    = state;
    f->phase    = FEE_PH_DONE;
    f->sw_start = false;                /* no switch of the start runs any more */
}

static void start_switch_begin(fee_t *f);
static void start_switch_step(fee_t *f);

/* @impl ARC-NVM-016 : in writing mode the start ends by looking at the bank that is not active: is it ready for a switch?
 * (Read-only never erases, so it never asks.) Until then fee_erase_due is false: nothing is known yet. */
static void start_idle(fee_t *f)
{
    if ((f->mode == FEE_READ_WRITE) && (f->active_bank >= 0)) {
        f->other_ready = false;
        f->rs_off      = 0U;
        f->rs_read     = false;
        f->phase       = FEE_PH_OTHER_READY;
    } else {
        start_done(f, FEE_IDLE);
    }
}

/* One step of a scan of a bank that is not active: READY good, every other word blank (ARC-NVM-054). The header copies
 * and the words before READY first, then READY (blank check, then read), then the rest of the bank, 32 bytes a step.
 * A blank check that fails says nothing (ARC-NVM-022), a word that is not blank or not READY is "not ready". */
/* @impl ARC-NVM-054 : a bank is used as the target without an erase only if READY is good and every other word is blank */
static fee_rs_t ready_scan_step(fee_t *f, uint32_t bank_index)
{
    uint32_t base = f->area.bank_addr[bank_index];
    fee_rs_t res  = FEE_RS_PENDING;

    if (f->rs_off == HDR_READY_OFFSET) {
        if (!f->rs_read) {
            int r = flash_blank(f, base + HDR_READY_OFFSET, MARK_BYTES);
            if (r < 0) {
                res = FEE_RS_ERROR;
            } else if (r == 1) {
                res = FEE_RS_NOT_READY;         /* READY is missing */
            } else {
                f->rs_read = true;
            }
        } else if (flash_read(f, base + HDR_READY_OFFSET, MARK_BYTES) && (le32(f->buf) == FEE_READY)) {
            f->rs_read = false;
            f->rs_off += MARK_BYTES;
        } else {
            res = FEE_RS_NOT_READY;             /* a word that is not READY, or can't be read */
        }
    } else {
        uint32_t end  = (f->rs_off < HDR_READY_OFFSET) ? HDR_READY_OFFSET : f->area.bank_size;
        uint32_t left = end - f->rs_off;
        uint32_t n    = (left < (uint32_t)sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
        int      r    = flash_blank(f, base + f->rs_off, n);
        if (r < 0) {
            res = FEE_RS_ERROR;
        } else if (r == 0) {
            res = FEE_RS_NOT_READY;
        } else {
            f->rs_off += n;
        }
    }
    if ((res == FEE_RS_PENDING) && (f->rs_off >= f->area.bank_size)) {
        res = FEE_RS_READY;
    }
    return res;
}

/* @impl ARC-NVM-016 : the start knows the other bank before its first answer */
/* @impl ARC-NVM-022 : a blank check that fails ends the start in BROKEN, here as everywhere in it */
static void other_ready_step(fee_t *f)
{
    fee_rs_t r = ready_scan_step(f, (uint32_t)(1 - f->active_bank));
    if (r == FEE_RS_ERROR) {
        start_done(f, FEE_BROKEN);
    } else if (r != FEE_RS_PENDING) {
        f->other_ready = (r == FEE_RS_READY);
        if (f->sw_pending) {
            f->sw_pending = false;
            start_switch_begin(f);              /* ARC-NVM-071: the target is ready, or is erased first */
        } else {
            /* @impl ARC-NVM-056 : a start in writing mode that finds the other bank not ready erases it in advance, as after a switch
             * (the first format too). A start whose copy to a clean bank was given up does not come here, and does not try again. */
            f->adv_pending = !f->other_ready;
            f->adv_step    = FEE_ADV_SECTOR;
            f->adv_index   = 0U;
            start_done(f, FEE_IDLE);
        }
    } else {
        /* the scan goes on in the next call */
    }
}

/* ---- what a power cut left open, decided once (ARC-NVM-070, 071, 072) ---- */

#define DEC_STEPS             5U            /* the last entry, DECIDED of bank 0 and 1, SETTLED of bank 0 and 1 */

static bool start_switch_possible(const fee_t *f);

/* Is a mark of this step one that ARC-NVM-071 counts? The DECIDED of the last entry, and a SETTLED that ARC-NVM-073 asks for. */
static bool decide_step_counts(uint32_t step)
{
    return (step == 0U) || (step >= 3U);
}

/* @impl ARC-NVM-070 : yes or no for a blank DECIDED of the last entry, then of both headers (a header gets yes with ACTIVE good, else no) */
/* @impl ARC-NVM-073 : then SETTLED: yes in the active bank, no in the other one where a header word other than READY is not blank and the
 * header is not valid or has a higher number; only if SETTLED is blank. One that is asked for, is not blank, and is not yes or no, is not settled. */
/* What step `step` programs: true with the address and the word, or false if there is nothing to do. */
static bool decide_next(fee_t *f, uint32_t step, uint32_t *addr, uint32_t *word)
{
    bool wants = false;

    if (step == 0U) {
        /* a no that would change which entries the walk reaches can't be settled by this start (only a damaged
         * flash gets here: the next slot after a good entry always fits) */
        bool settle = (f->last_dec == FEE_DEC_YES) ||
                      ((f->last_dec == FEE_DEC_NO) && (!(f->walk_by_limit && f->last_limits)));
        if (settle) {
            *word = (f->last_dec == FEE_DEC_YES) ? FEE_DECIDED_YES : FEE_DECIDED_NO;
            *addr = f->area.bank_addr[f->active_bank] + f->last_slot + ENTRY_HEAD_BYTES + MARK_BYTES;
            wants = true;
        }
    } else if (step <= 2U) {
        const fee_bank_scan_t *s = &f->scan[step - 1U];
        if (f->dec_headers && s->valid && s->decided_blank) {
            *word = s->active_mark ? FEE_DECIDED_YES : FEE_DECIDED_NO;
            *addr = f->area.bank_addr[step - 1U] + HDR_DECIDED_OFFSET;
            wants = true;
        }
    } else {
        uint32_t               b = step - 3U;
        const fee_bank_scan_t *s = &f->scan[b];
        bool                   mine = ((int32_t)b == f->active_bank);
        /* the header of a bank that is active by ARC-NVM-068 is not settled: its marks are not trusted either way */
        bool                   asked = mine ? f->dec_headers : (((!s->valid) || (s->number > f->active_number)) && s->nonblank);
        if (asked) {
            if (s->settled_blank) {
                *word = mine ? FEE_DECIDED_YES : FEE_DECIDED_NO;
                *addr = f->area.bank_addr[b] + HDR_SETTLED_OFFSET;
                wants = true;
            } else if (!(s->settled_yes || s->settled_no)) {
                f->start_unsettled = true;      /* it can't be read, or is neither yes nor no: only a clean bank helps */
            } else {
                /* a decision is there */
            }
        }
    }
    return wants;
}

/* @impl ARC-NVM-071 : the last entry is not complete, or a decision is not settled: copy everything into a clean bank before the first
 * answer. The scan of the other bank (is it ready?) comes first, so that an erase is done only if it is needed. If no copy can be made
 * (more than 64 IDs, the last bank number, no room), Fee goes on in the active bank with the marks as they read. */
static void decide_finish(fee_t *f)
{
    bool need = (!f->last_complete) || f->last_unsettled || f->start_unsettled || f->earlier_open;

    if (need && start_switch_possible(f)) {
        f->sw_pending = true;
        f->other_ready = false;
        f->rs_off      = 0U;
        f->rs_read     = false;
        f->phase       = FEE_PH_OTHER_READY;
    } else {
        start_idle(f);
    }
}

/* @impl ARC-NVM-070 : in writing mode, yes or no into a blank DECIDED of the last entry and of both headers, before the
 * first answer; each is one program call, and is read back (ARC-NVM-040's rule for every program call). A decision that can't
 * be programmed, or does not read back, is not settled for the last entry and for SETTLED (ARC-NVM-071), and nothing else. */
/* @impl ARC-NVM-060 : a header with ACTIVE good gets yes; any other that is valid and undecided gets no, and never becomes active */
/* @impl ARC-NVM-022 : a blank check that fails in the read back ends the start in BROKEN */
static void decide_step(fee_t *f)
{
    if (f->dec_pending) {
        fee_vf_t v = verify_step(f);
        if (v == FEE_VF_ERROR) {
            start_done(f, FEE_BROKEN);
        } else if (v != FEE_VF_PENDING) {
            f->dec_pending = false;
            if ((v == FEE_VF_BAD) && decide_step_counts(f->dec_cur)) {
                f->start_unsettled = true;
            }
        } else {
            /* the read follows in the next call */
        }
    } else {
        bool programmed = false;
        while ((!programmed) && (f->dec_step < DEC_STEPS)) {
            uint32_t step = f->dec_step;
            uint32_t addr = 0U;
            uint32_t word = 0U;
            f->dec_step++;
            if (decide_next(f, step, &addr, &word)) {
                put_le32(f->wbuf, word);
                programmed = true;
                if (flash_program(f, addr, MARK_BYTES)) {
                    f->dec_pending = true;
                    f->dec_cur     = (uint8_t)step;
                } else if (decide_step_counts(step)) {
                    f->start_unsettled = true;
                } else {
                    /* the DECIDED of a header: SETTLED settles the bank */
                }
            }
        }
        if (!programmed) {
            decide_finish(f);
        }
    }
}

/* @impl ARC-NVM-072 : read-only never gets here with anything to program: its start is over at the end of the walk */
static void walk_end(fee_t *f, bool by_limit)
{
    f->walk_by_limit = by_limit;
    if (f->mode != FEE_READ_WRITE) {
        start_done(f, FEE_IDLE);
    } else {
        f->dec_step        = 0U;
        f->dec_pending     = false;
        f->start_unsettled = false;
        f->phase           = FEE_PH_DECIDE;
    }
}

/* The next slot of the walk, if one still fits between the entries and the lowest data that sets a limit. */
static void entry_next(fee_t *f)
{
    uint32_t slot_end = HDR_BYTES + ((f->entry_count + 1U) * ENTRY_BYTES);
    if (slot_end > f->walk_low) {
        walk_end(f, true);
    } else {
        f->phase = FEE_PH_ENTRY_BLANK;
    }
}

/* This bank is the active one: its entries are walked next. `headers`: it is active by ARC-NVM-060, so the
 * headers are decided too; a bank that is active by ARC-NVM-068 has no marks to decide. */
static void activate_bank(fee_t *f, int32_t bank, bool headers)
{
    f->active_bank   = bank;
    f->active_number = f->scan[bank].number;
    f->entry_count   = 0U;
    f->low_data      = f->area.bank_size;
    f->walk_low      = f->area.bank_size;
    f->dec_headers   = headers;
    f->last_dec      = FEE_DEC_NONE;
    f->last_limits   = false;
    f->last_complete = true;
    f->last_unsettled = false;
    f->last_open     = false;
    f->earlier_open  = false;
    f->last_slot     = 0U;
    index_reset(f);
    entry_next(f);
}

static void trace_bank_begin(fee_t *f, uint8_t bank);

/* @impl ARC-NVM-060 : the active bank with the higher number wins; without one, the entries decide (ARC-NVM-061) */
/* @impl ARC-NVM-062 : another format in either bank is BROKEN, before anything else, also when the other bank is active */
static void decide_active_bank(fee_t *f)
{
    const fee_bank_scan_t *s0 = &f->scan[0];
    const fee_bank_scan_t *s1 = &f->scan[1];
    bool a0 = bank_is_active(s0);
    bool a1 = bank_is_active(s1);

    if (s0->other_format || s1->other_format) {
        start_done(f, FEE_BROKEN);
    } else if (a0 && a1) {
        if (s0->number > s1->number) {
            activate_bank(f, 0, true);
        } else if (s1->number > s0->number) {
            activate_bank(f, 1, true);
        } else {
            start_done(f, FEE_BROKEN);  /* the same number twice: they can't be told apart */
        }
    } else if (a0) {
        activate_bank(f, 0, true);
    } else if (a1) {
        activate_bank(f, 1, true);
    } else {
        trace_bank_begin(f, 0U);        /* no active bank: do the entries hold data? */
    }
}

/* One bank is read; go on with the other, or decide. */
static void bank_done(fee_t *f)
{
    if (f->scan_bank == 0U) {
        f->scan_bank = 1U;
        f->scan_copy = 0U;
        f->phase     = FEE_PH_HEADER_BLANK;
    } else {
        decide_active_bank(f);
    }
}

static void header_copy_done(fee_t *f)
{
    if (f->scan_copy == 0U) {
        f->scan_copy = 1U;
        f->phase     = FEE_PH_HEADER_BLANK;
    } else {
        f->phase = FEE_PH_ACTIVE_BLANK;
    }
}

/* @impl ARC-NVM-021 : the data lies after its entry, inside the bank, below the data of all good
 * entries before it that have no *no* in DECIDED (`limit`: it starts as the bank size). A kind without data
 * always fits. */
static bool entry_data_fits(uint32_t limit, const fee_entry_t *e, uint32_t slot)
{
    bool ok = true;
    if (e->kind == FEE_KIND_DATA) {
        uint32_t end = (uint32_t)e->place + fee_padded_length(e->length);
        ok = ((uint32_t)e->place >= (slot + ENTRY_BYTES)) && (end <= limit);
    }
    return ok;
}

/* Words 0 to 3 are in the step buffer: good, and the data lies where ARC-NVM-021 allows. */
static void walk_judge_head(fee_t *f, uint32_t slot)
{
    uint32_t words[FEE_ENTRY_HEAD_WORDS];
    uint32_t i;

    for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
        words[i] = le32(&f->buf[4U * i]);
    }
    f->cur_head_ok = fee_entry_read(words, &f->cur_entry) && entry_data_fits(f->walk_low, &f->cur_entry, slot);
}

/* @impl ARC-NVM-001 : the walk follows kinds, lengths and places, and means nothing by a block ID */
/* @impl ARC-NVM-021 : the data of a good entry lowers the limit for the entries after it, unless its DECIDED is no;
 * `low_data`, where new data ends (ARC-NVM-044), is lowered by every good entry */
/* @impl ARC-NVM-070 : what the last entry needs: yes if VALID is good, no if it is not, when DECIDED is blank */
static void judge_entry(fee_t *f)
{
    uint32_t slot  = HDR_BYTES + (f->entry_count * ENTRY_BYTES);
    uint16_t vid   = 0U;
    bool     valid_format = fee_valid_id(f->cur_valid, &vid);
    bool     valid_good   = valid_format && ((!f->cur_head_ok) || (vid == f->cur_entry.block_id));
    bool     no    = (f->cur_decided == FEE_DECIDED_NO);

    f->last_limits = false;
    if (f->cur_head_ok && (f->cur_entry.kind == FEE_KIND_DATA)) {
        if (f->cur_entry.place < f->low_data) {
            f->low_data = f->cur_entry.place;
        }
        if (!no) {
            f->walk_low    = f->cur_entry.place;
            f->last_limits = true;
        }
    }
    /* @impl ARC-NVM-053 : the index gets the newest complete entry of each ID, by the rule of ARC-NVM-034 */
    if ((valid_good || (f->cur_decided == FEE_DECIDED_YES)) && (!no) && (f->cur_head_ok || valid_format)) {
        if (!f->cur_head_ok) {
            index_note(f, vid, f->entry_count, FEE_CAND_DAMAGED, 0U);
        } else {
            index_note(f, f->cur_entry.block_id, f->entry_count, cand_of_kind(f->cur_entry.kind),
                       (f->cur_entry.kind == FEE_KIND_DATA) ? fee_padded_length(f->cur_entry.length) : 0U);
        }
    }
    f->last_slot = slot;
    if (f->cur_dec_blank) {
        f->last_dec = valid_good ? FEE_DEC_YES : FEE_DEC_NO;
    } else {
        f->last_dec = FEE_DEC_NONE;
    }
    /* @impl ARC-NVM-071 : of the last entry: is it complete (ARC-NVM-034), and is its DECIDED, if not blank, a decision? */
    f->last_complete  = (valid_good || (f->cur_decided == FEE_DECIDED_YES)) && (!no);
    f->last_unsettled = (!f->cur_dec_blank) && (f->cur_decided != FEE_DECIDED_YES) && (!no);
    /* @impl ARC-NVM-071 : an entry that is not the last one is settled only by yes or no; blank, unreadable or anything else is
     * open. The entry walked before this one is not the last any more, so its state is kept in earlier_open. */
    f->earlier_open = f->earlier_open || f->last_open;
    f->last_open    = (f->cur_decided != FEE_DECIDED_YES) && (!no);
    /* a damaged entry is skipped: all entries have the same size, so it hides none after it */
    f->entry_count++;
    entry_next(f);
}

/* ---- no active bank: do the entries hold data? (ARC-NVM-061, 068) ---- */

/* The words 0 to 3 in the step buffer are good, and the data they name lies where ARC-NVM-021 allows. */
static bool head_in_buffer_is_good(const fee_t *f, uint32_t slot)
{
    uint32_t    words[FEE_ENTRY_HEAD_WORDS];
    fee_entry_t e;
    uint32_t    i;

    for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
        words[i] = le32(&f->buf[4U * i]);
    }
    return fee_entry_read(words, &e) && entry_data_fits(f->low_data, &e, slot);
}

/* @impl ARC-NVM-061 : every entry place of the bank is looked at, from the first one */
static void trace_bank_begin(fee_t *f, uint8_t bank)
{
    f->scan_bank   = bank;
    f->entry_count = 0U;
    f->low_data    = f->area.bank_size;
    f->phase       = FEE_PH_TRACE_BLANK;
}

/* @impl ARC-NVM-066 : no other format, no active bank, no data: a chip with nothing in it. Writing mode formats bank 0 */
static void no_data_found(fee_t *f)
{
    if (f->mode == FEE_READ_WRITE) {
        f->blank_off = 0U;
        f->fmt_retry = false;
        f->phase     = FEE_PH_BANK_BLANK;
    } else {
        start_done(f, FEE_IDLE);        /* a new chip: no data. Read-only never formats (ARC-NVM-072) */
    }
}

/* @impl ARC-NVM-061 : a good entry or a good VALID in either bank: there may be data, BROKEN, nothing is erased */
/* @impl ARC-NVM-068 : bank 0 with number 1, its decision (ARC-NVM-060) not no, a trace, and none in bank 1, is active without a mark */
static void trace_scan_done(fee_t *f)
{
    const fee_bank_scan_t *s0 = &f->scan[0];
    const fee_bank_scan_t *s1 = &f->scan[1];

    if ((!s0->trace) && (!s1->trace)) {
        no_data_found(f);
    } else if (s0->trace && (!s1->trace) && s0->valid && (s0->number == 1U) && (!bank_decision_is_no(s0))) {
        activate_bank(f, 0, false);
    } else {
        start_done(f, FEE_BROKEN);
    }
}

static void trace_bank_end(fee_t *f)
{
    if (f->scan_bank == 0U) {
        trace_bank_begin(f, 1U);
    } else {
        trace_scan_done(f);
    }
}

static void trace_slot_next(fee_t *f)
{
    f->entry_count++;
    if ((HDR_BYTES + ((f->entry_count + 1U) * ENTRY_BYTES)) > f->low_data) {
        trace_bank_end(f);
    } else {
        f->phase = FEE_PH_TRACE_BLANK;
    }
}

static void trace_found(fee_t *f)
{
    f->scan[f->scan_bank].trace = true;
    trace_bank_end(f);                  /* one trace is enough for this bank */
}

/* @impl ARC-NVM-022 : a failed blank check says nothing: the start ends in BROKEN */
static void trace_step(fee_t *f)
{
    uint32_t slot_off = HDR_BYTES + (f->entry_count * ENTRY_BYTES);
    uint32_t slot     = f->area.bank_addr[f->scan_bank] + slot_off;
    int      r;

    switch (f->phase) {
    case FEE_PH_TRACE_BLANK:
        r = flash_blank(f, slot, ENTRY_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 1) {
            trace_slot_next(f);         /* nothing here; a later place may still hold an entry */
        } else {
            f->phase = FEE_PH_TRACE_HEAD;
        }
        break;
    case FEE_PH_TRACE_HEAD:
        if (flash_read(f, slot, ENTRY_HEAD_BYTES) && head_in_buffer_is_good(f, slot_off)) {
            trace_found(f);
        } else {
            f->phase = FEE_PH_TRACE_VALID_BLANK;
        }
        break;
    case FEE_PH_TRACE_VALID_BLANK:
        r = flash_blank(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 1) {
            trace_slot_next(f);
        } else {
            f->phase = FEE_PH_TRACE_VALID_READ;
        }
        break;
    default:                            /* FEE_PH_TRACE_VALID_READ */
        if (flash_read(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES) && fee_valid_id(le32(f->buf), NULL)) {
            trace_found(f);
        } else {
            trace_slot_next(f);
        }
        break;
    }
}

/* ---- the first format of a new chip (ARC-NVM-066, 067), writing mode only ---- */

/* @impl ARC-NVM-016 : true while the start waits for, or is in, the erase of bank 0 */
static bool phase_is_erase(fee_phase_t p)
{
    return (p == FEE_PH_ERASE_DECIDED_BLANK) || (p == FEE_PH_ERASE_NO) || (p == FEE_PH_ERASE_SETTLED_BLANK) ||
           (p == FEE_PH_ERASE_NO_SETTLED) || (p == FEE_PH_ERASE_SECTOR);
}

/* A format step failed. One erase of bank 0 and one more try; the second failure is BROKEN. */
static void format_failed(fee_t *f)
{
    if (f->fmt_retry) {
        start_done(f, FEE_BROKEN);
    } else {
        f->fmt_retry = true;
        f->er_index  = 0U;
        f->phase     = FEE_PH_ERASE_DECIDED_BLANK;
    }
}

/* @impl ARC-NVM-066 : bank 0 gets number 1: the header twice, then READY, ACTIVE, DECIDED yes and SETTLED yes, each read back */
/* @impl ARC-NVM-073 : the first format programs SETTLED yes after DECIDED yes was read back */
/* @impl ARC-NVM-030 : the bank header is stored as in Table 5: word 11 is SETTLED */
static void format_write(fee_t *f)
{
    uint32_t addr = f->area.bank_addr[0];
    uint32_t len  = MARK_BYTES;
    uint32_t w[FEE_HEADER_CRC_WORDS];
    uint32_t i;
    bool     ok = true;

    switch (f->fmt_step) {
    case 0U:
        ok = fee_header_build(1U, f->area.bank_size, w);
        for (i = 0U; ok && (i < FEE_HEADER_CRC_WORDS); i++) {
            put_le32(&f->wbuf[4U * i], w[i]);
        }
        len = HDR_COPY_BYTES + HDR_COPY_BYTES;
        break;
    case 1U:
        put_le32(f->wbuf, FEE_READY);
        addr += HDR_READY_OFFSET;
        break;
    case 2U:
        put_le32(f->wbuf, FEE_ACTIVE);
        addr += HDR_ACTIVE_OFFSET;
        break;
    case 3U:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_DECIDED_OFFSET;
        break;
    default:                            /* ARC-NVM-073: SETTLED, after DECIDED was read back */
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_SETTLED_OFFSET;
        break;
    }
    if (!ok) {
        start_done(f, FEE_BROKEN);
    } else if (flash_program(f, addr, len)) {
        f->phase = FEE_PH_FORMAT_VERIFY;
    } else {
        format_failed(f);
    }
}

static void format_verify(fee_t *f)
{
    fee_vf_t v = verify_step(f);

    if (v == FEE_VF_ERROR) {
        start_done(f, FEE_BROKEN);      /* ARC-NVM-022: a failed blank check says nothing */
    } else if (v == FEE_VF_BAD) {
        format_failed(f);
    } else if (v == FEE_VF_GOOD) {
        f->fmt_step++;
        if (f->fmt_step > 4U) {
            f->active_bank   = 0;
            f->active_number = 1U;
            f->entry_count   = 0U;
            f->low_data      = f->area.bank_size;
            f->walk_low      = f->area.bank_size;
            index_reset(f);
            start_idle(f);
        } else {
            f->phase = FEE_PH_FORMAT_WRITE;
        }
    } else {
        /* the read follows in the next call */
    }
}

/* One step toward a bank 0 that is blank, or erased. Erase steps come only while erases are allowed. */
/* @impl ARC-NVM-066 : a bank 0 that is not blank is erased before it is formatted */
/* @impl ARC-NVM-067 : a blank DECIDED and a blank SETTLED get no first (DECIDED, then SETTLED), one that is not blank is left alone,
 * an error of a no does not stop the erase, and the sector with the header is erased last */
static void erase_step(fee_t *f)
{
    uint32_t bank0   = f->area.bank_addr[0];
    uint32_t sectors = f->area.bank_size / f->flash->sector_size;
    int      r;

    switch (f->phase) {
    case FEE_PH_ERASE_DECIDED_BLANK:
        r = flash_blank(f, bank0 + HDR_DECIDED_OFFSET, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else {
            f->er_index = 0U;
            f->phase    = (r == 1) ? FEE_PH_ERASE_NO : FEE_PH_ERASE_SETTLED_BLANK;
        }
        break;
    case FEE_PH_ERASE_NO:
        put_le32(f->wbuf, FEE_DECIDED_NO);
        (void)flash_program(f, bank0 + HDR_DECIDED_OFFSET, MARK_BYTES);   /* an error does not stop the erase */
        f->phase = FEE_PH_ERASE_SETTLED_BLANK;
        break;
    case FEE_PH_ERASE_SETTLED_BLANK:
        r = flash_blank(f, bank0 + HDR_SETTLED_OFFSET, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else {
            f->phase = (r == 1) ? FEE_PH_ERASE_NO_SETTLED : FEE_PH_ERASE_SECTOR;
        }
        break;
    case FEE_PH_ERASE_NO_SETTLED:
        put_le32(f->wbuf, FEE_DECIDED_NO);
        (void)flash_program(f, bank0 + HDR_SETTLED_OFFSET, MARK_BYTES);   /* an error does not stop the erase */
        f->phase = FEE_PH_ERASE_SECTOR;
        break;
    default:                            /* FEE_PH_ERASE_SECTOR */
        {
            uint32_t sector = (f->er_index + 1U) % sectors;               /* 1, 2, ... and sector 0 last */
            if (f->flash->erase_sector(bank0 + (sector * f->flash->sector_size)) != 0) {
                start_done(f, FEE_BROKEN);
            } else {
                f->er_index++;
                if (f->er_index >= sectors) {
                    f->fmt_step = 0U;
                    f->phase    = FEE_PH_FORMAT_WRITE;
                }
            }
        }
        break;
    }
}

/* Is bank 0 blank? The first word that is not blank means an erase; a failed check is BROKEN (ARC-NVM-022). */
static void bank_blank_step(fee_t *f)
{
    uint32_t left = f->area.bank_size - f->blank_off;
    uint32_t n    = (left < (uint32_t)sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
    int      r    = flash_blank(f, f->area.bank_addr[0] + f->blank_off, n);

    if (r < 0) {
        start_done(f, FEE_BROKEN);
    } else if (r == 0) {
        f->er_index = 0U;
        f->phase    = FEE_PH_ERASE_DECIDED_BLANK;
    } else {
        f->blank_off += n;
        if (f->blank_off >= f->area.bank_size) {
            f->fmt_step = 0U;
            f->phase    = FEE_PH_FORMAT_WRITE;
        }
    }
}

/* ---- the start: the marks of both banks, then the walk or the entries ---- */

/* @impl ARC-NVM-022 : a blank check that fails gives BROKEN at once: nothing is taken for blank, nothing more is done */
static void scan_step(fee_t *f)
{
    fee_bank_scan_t *s = &f->scan[f->scan_bank];
    uint32_t         bank = f->area.bank_addr[f->scan_bank];
    int              r;

    switch (f->phase) {
    case FEE_PH_HEADER_BLANK:
        r = flash_blank(f, bank + (f->scan_copy * HDR_COPY_BYTES), HDR_COPY_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 0) {
            s->nonblank = true;
            f->phase = FEE_PH_HEADER_READ;
        } else {
            header_copy_done(f);        /* blank: this copy gives nothing */
        }
        break;
    case FEE_PH_HEADER_READ:
        if (flash_read(f, bank + (f->scan_copy * HDR_COPY_BYTES), HDR_COPY_BYTES)) {
            judge_header_copy(f);
        }
        header_copy_done(f);
        break;
    case FEE_PH_ACTIVE_BLANK:
        r = flash_blank(f, bank + HDR_ACTIVE_OFFSET, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else {
            if (r == 0) {
                s->nonblank = true;
            }
            f->phase = (r == 0) ? FEE_PH_ACTIVE_READ : FEE_PH_DECIDED_BLANK;
        }
        break;
    case FEE_PH_ACTIVE_READ:
        if (flash_read(f, bank + HDR_ACTIVE_OFFSET, MARK_BYTES) && (le32(f->buf) == FEE_ACTIVE)) {
            s->active_mark = true;
        }
        f->phase = FEE_PH_DECIDED_BLANK;
        break;
    case FEE_PH_DECIDED_BLANK:
        r = flash_blank(f, bank + HDR_DECIDED_OFFSET, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 0) {
            s->nonblank = true;
            f->phase = FEE_PH_DECIDED_READ;
        } else {
            s->decided_blank = true;
            f->phase = FEE_PH_SETTLED_BLANK;
        }
        break;
    case FEE_PH_DECIDED_READ:
        if (flash_read(f, bank + HDR_DECIDED_OFFSET, MARK_BYTES)) {
            uint32_t v = le32(f->buf);
            if (v == FEE_DECIDED_YES) {
                s->decided_yes = true;
            } else if (v == FEE_DECIDED_NO) {
                s->decided_no = true;
            } else {
                /* readable, but neither yes nor no */
            }
        } else {
            s->decided_bad = true;
        }
        f->phase = FEE_PH_SETTLED_BLANK;
        break;
    case FEE_PH_SETTLED_BLANK:
        r = flash_blank(f, bank + HDR_SETTLED_OFFSET, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 0) {
            s->nonblank = true;
            f->phase = FEE_PH_SETTLED_READ;
        } else {
            s->settled_blank = true;
            bank_done(f);
        }
        break;
    default:                            /* FEE_PH_SETTLED_READ */
        if (flash_read(f, bank + HDR_SETTLED_OFFSET, MARK_BYTES)) {
            uint32_t v = le32(f->buf);
            if (v == FEE_DECIDED_YES) {
                s->settled_yes = true;
            } else if (v == FEE_DECIDED_NO) {
                s->settled_no = true;
            } else {
                /* readable, but neither yes nor no */
            }
        } else {
            s->settled_bad = true;
        }
        bank_done(f);
        break;
    }
}

/* The walk through the entries of the active bank: words 0 to 3, VALID and DECIDED of each, as the read job reads them. */
/* @impl ARC-NVM-022 : a blank check that fails ends the start in BROKEN, nothing is taken for blank */
static void walk_step(fee_t *f)
{
    uint32_t slot_off = HDR_BYTES + (f->entry_count * ENTRY_BYTES);
    uint32_t slot     = f->area.bank_addr[f->active_bank] + slot_off;
    int      r;

    switch (f->phase) {
    case FEE_PH_ENTRY_BLANK:
        r = flash_blank(f, slot, ENTRY_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 1) {
            walk_end(f, false);         /* the first blank entry ends the entries */
        } else {
            f->phase = FEE_PH_ENTRY_READ;
        }
        break;
    case FEE_PH_ENTRY_READ:
        f->cur_head_ok   = false;
        f->cur_valid     = FEE_BLANK;
        f->cur_decided   = FEE_BLANK;
        f->cur_dec_blank = false;
        f->cur_dec_bad   = false;
        if (flash_read(f, slot, ENTRY_HEAD_BYTES)) {
            walk_judge_head(f, slot_off);
        }                               /* else damaged: its VALID may still say whose it is */
        f->phase = FEE_PH_ENTRY_VALID_BLANK;
        break;
    case FEE_PH_ENTRY_VALID_BLANK:
        r = flash_blank(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else {
            f->phase = (r == 0) ? FEE_PH_ENTRY_VALID_READ : FEE_PH_ENTRY_DECIDED_BLANK;
        }
        break;
    case FEE_PH_ENTRY_VALID_READ:
        if (flash_read(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES)) {
            f->cur_valid = le32(f->buf);
        }
        f->phase = FEE_PH_ENTRY_DECIDED_BLANK;
        break;
    case FEE_PH_ENTRY_DECIDED_BLANK:
        r = flash_blank(f, slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES);
        if (r < 0) {
            start_done(f, FEE_BROKEN);
        } else if (r == 1) {
            f->cur_dec_blank = true;
            judge_entry(f);
        } else {
            f->phase = FEE_PH_ENTRY_DECIDED_READ;
        }
        break;
    default:                            /* FEE_PH_ENTRY_DECIDED_READ */
        if (flash_read(f, slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES)) {
            f->cur_decided = le32(f->buf);
        } else {
            f->cur_dec_bad = true;
        }
        judge_entry(f);
        break;
    }
}

/* @impl ARC-NVM-011 : one flash call per step: a blank check or a read of at most 32 bytes, or one program or erase call */
/* @impl ARC-NVM-014 : an erase, and the no before it, start only while fee_allow_erase is on */
/* @impl ARC-NVM-072 : read-only decides nothing and programs nothing: the marks count as they read now */
static void start_step(fee_t *f)
{
    switch (f->phase) {
    case FEE_PH_HEADER_BLANK:
    case FEE_PH_HEADER_READ:
    case FEE_PH_ACTIVE_BLANK:
    case FEE_PH_ACTIVE_READ:
    case FEE_PH_DECIDED_BLANK:
    case FEE_PH_DECIDED_READ:
    case FEE_PH_SETTLED_BLANK:
    case FEE_PH_SETTLED_READ:
        scan_step(f);
        break;
    case FEE_PH_ENTRY_BLANK:
    case FEE_PH_ENTRY_READ:
    case FEE_PH_ENTRY_VALID_BLANK:
    case FEE_PH_ENTRY_VALID_READ:
    case FEE_PH_ENTRY_DECIDED_BLANK:
    case FEE_PH_ENTRY_DECIDED_READ:
        walk_step(f);
        break;
    case FEE_PH_DECIDE:
        decide_step(f);
        break;
    case FEE_PH_TRACE_BLANK:
    case FEE_PH_TRACE_HEAD:
    case FEE_PH_TRACE_VALID_BLANK:
    case FEE_PH_TRACE_VALID_READ:
        trace_step(f);
        break;
    case FEE_PH_BANK_BLANK:
        bank_blank_step(f);
        break;
    case FEE_PH_ERASE_DECIDED_BLANK:
    case FEE_PH_ERASE_NO:
    case FEE_PH_ERASE_SETTLED_BLANK:
    case FEE_PH_ERASE_NO_SETTLED:
    case FEE_PH_ERASE_SECTOR:
        if (f->erase_allowed) {
            erase_step(f);
        }                               /* else: the start waits, and fee_erase_due says so */
        break;
    case FEE_PH_FORMAT_WRITE:
        format_write(f);
        break;
    case FEE_PH_FORMAT_VERIFY:
        format_verify(f);
        break;
    case FEE_PH_OTHER_READY:
        other_ready_step(f);
        break;
    case FEE_PH_SWITCH:
        start_switch_step(f);
        break;
    default:
        break;
    }
}

/* ---- the read job (nvm.md 4.1, ARC-NVM-034, 035) ---- */

/* The job ends: the result is final, and Fee is idle again. */
static void read_finish(fee_t *f, fee_result_t result)
{
    f->result = result;
    f->state  = FEE_IDLE;
}

/* The data is read to its end and checked: the result is the value, too small a buffer, or lost. */
static void read_data_end(fee_t *f)
{
    if ((f->rd_crc ^ FEE_CRC32_INIT) != f->cand_entry.data_crc) {
        read_finish(f, FEE_LOST);                   /* ARC-NVM-035: never the older value */
    } else {
        f->info.version = f->cand_entry.version;
        f->info.length  = f->cand_entry.length;
        read_finish(f, (f->cand_entry.length <= f->rd_size) ? FEE_OK : FEE_TOO_SMALL);
    }
}

/* One piece of the data (`n` bytes in the step buffer, at offset rd_off) goes into the CRC and, if the
 * value fits, into dst. dst is never touched for a value that is too long. */
static void read_data_piece(fee_t *f, uint32_t n)
{
    f->rd_crc = fee_crc32_update(f->rd_crc, f->buf, n);
    if (f->cand_entry.length <= f->rd_size) {
        uint32_t i;
        for (i = 0U; i < n; i++) {
            if ((f->rd_off + i) < f->cand_entry.length) {
                f->rd_dst[f->rd_off + i] = f->buf[i];
            }
        }
    }
    f->rd_off += n;
    if (f->rd_off >= fee_padded_length(f->cand_entry.length)) {
        read_data_end(f);
    } else {
        f->rd_phase = FEE_RD_DATA_BLANK;
    }
}

/* The walk is over: say what the newest complete entry was. Its data is read and checked only now. */
static void read_walk_end(fee_t *f)
{
    switch (f->cand) {
    case FEE_CAND_DATA:
        f->rd_off   = 0U;
        f->rd_crc   = FEE_CRC32_INIT;
        f->rd_phase = FEE_RD_DATA_BLANK;
        break;
    case FEE_CAND_LOST:
    case FEE_CAND_DAMAGED:
        read_finish(f, FEE_LOST);
        break;
    case FEE_CAND_INVALIDATED:
    case FEE_CAND_NONE:
    default:
        read_finish(f, FEE_NO_DATA);
        break;
    }
}

/* The next entry of the walk, if one still fits between the entries and the lowest data. */
static void read_slot_next(fee_t *f)
{
    f->rd_slot++;
    if ((HDR_BYTES + ((f->rd_slot + 1U) * ENTRY_BYTES)) > f->rd_low) {
        read_walk_end(f);
    } else {
        f->rd_phase = FEE_RD_SLOT_BLANK;
    }
}

/* @impl ARC-NVM-034 : complete = a good VALID or a yes in DECIDED, and DECIDED is not no; the newest one wins */
/* @impl ARC-NVM-035 : a complete entry of the ID that is damaged becomes the candidate as well, so the result is lost */
/* The marks of the entry are known: is it complete, whose is it, and does it replace the candidate? */
static void read_judge_slot(fee_t *f)
{
    uint16_t vid = 0U;
    bool     valid_format = fee_valid_id(f->cur_valid, &vid);
    bool     valid_good   = valid_format && ((!f->cur_head_ok) || (vid == f->cur_entry.block_id));
    bool     yes          = (f->cur_decided == FEE_DECIDED_YES);
    bool     no           = (f->cur_decided == FEE_DECIDED_NO);
    bool     id_known     = f->cur_head_ok || valid_format;
    uint16_t id           = f->cur_head_ok ? f->cur_entry.block_id : vid;

    if ((valid_good || yes) && (!no) && id_known && (id == f->rd_id)) {
        if (!f->cur_head_ok) {
            f->cand = FEE_CAND_DAMAGED;             /* the ID is known from VALID alone */
        } else {
            f->cand_entry = f->cur_entry;
            if (f->cur_entry.kind == FEE_KIND_DATA) {
                f->cand = FEE_CAND_DATA;
            } else if (f->cur_entry.kind == FEE_KIND_LOST) {
                f->cand = FEE_CAND_LOST;
            } else {
                f->cand = FEE_CAND_INVALIDATED;
            }
        }
    }
    /* @impl ARC-NVM-021 : the data of a good entry lowers the limit for the entries after it, unless DECIDED is no */
    if (f->cur_head_ok && (f->cur_entry.kind == FEE_KIND_DATA) && (!no)) {
        f->rd_low = f->cur_entry.place;
    }
    read_slot_next(f);
}

/* Words 0 to 3 are in the step buffer. They count only when their CRC and fields are good and the data
 * lies where ARC-NVM-021 allows; the data lowers the limit for the entries after only once DECIDED is known
 * (read_judge_slot). */
static void read_judge_head(fee_t *f)
{
    uint32_t words[FEE_ENTRY_HEAD_WORDS];
    uint32_t i;
    uint32_t slot = HDR_BYTES + (f->rd_slot * ENTRY_BYTES);

    for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
        words[i] = le32(&f->buf[4U * i]);
    }
    f->cur_head_ok = fee_entry_read(words, &f->cur_entry) && entry_data_fits(f->rd_low, &f->cur_entry, slot);
}

/* One step of the data: blank check, then read, of up to 32 bytes at the place checked in read_judge_head. */
static void read_data_step(fee_t *f, uint32_t bank)
{
    uint32_t left = fee_padded_length(f->cand_entry.length) - f->rd_off;
    uint32_t n    = (left < sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
    uint32_t addr = bank + f->cand_entry.place + f->rd_off;

    if (f->rd_phase == FEE_RD_DATA_BLANK) {
        int r = flash_blank(f, addr, n);
        if (r == 1) {
            uint32_t i;
            for (i = 0U; i < n; i++) {
                f->buf[i] = 0xFFU;                  /* erased flash reads as 0xFF; nothing to read */
            }
            read_data_piece(f, n);
        } else if (r == 0) {
            f->rd_phase = FEE_RD_DATA_READ;
        } else {
            read_finish(f, FEE_FAILED);                 /* ARC-NVM-022: nothing is known about the value */
        }
    } else if (flash_read(f, addr, n)) {
        read_data_piece(f, n);
    } else {
        read_finish(f, FEE_LOST);                   /* a word that can't be read: damaged */
    }
}

/* One flash call per call: a blank check, or a read of at most 32 bytes (ARC-NVM-011). */
/* @impl ARC-NVM-053 : no index of IDs: a read always searches the entries of the active bank, so a bank
 * with more than 64 IDs is read just as well */
/* @impl ARC-NVM-021 : every address comes from the bank, the entry slots, or data checked to lie in the bank */
static void read_step(fee_t *f)
{
    uint32_t bank = f->area.bank_addr[(f->active_bank < 0) ? 0 : f->active_bank];
    uint32_t slot = bank + HDR_BYTES + (f->rd_slot * ENTRY_BYTES);

    if (f->active_bank < 0) {
        read_finish(f, FEE_NO_DATA);                /* a new chip: no entry at all, and no flash call */
    } else {
        switch (f->rd_phase) {
        case FEE_RD_SLOT_BLANK:
            {
                int r = flash_blank(f, slot, ENTRY_BYTES);
                if (r == 1) {
                    read_walk_end(f);               /* the first blank entry ends the entries */
                } else if (r == 0) {
                    f->rd_phase = FEE_RD_HEAD_READ;
                } else {
                    read_finish(f, FEE_FAILED);     /* ARC-NVM-022: never skip the place */
                }
            }
            break;
        case FEE_RD_HEAD_READ:
            f->cur_head_ok = false;
            f->cur_valid   = FEE_BLANK;
            f->cur_decided = FEE_BLANK;
            if (flash_read(f, slot, ENTRY_HEAD_BYTES)) {
                read_judge_head(f);
            }
            f->rd_phase = FEE_RD_VALID_BLANK;
            break;
        case FEE_RD_VALID_BLANK:
            {
                int r = flash_blank(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES);
                if (r < 0) {
                    read_finish(f, FEE_FAILED);
                } else {
                    f->rd_phase = (r == 0) ? FEE_RD_VALID_READ : FEE_RD_DECIDED_BLANK;
                }
            }
            break;
        case FEE_RD_VALID_READ:
            if (flash_read(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES)) {
                f->cur_valid = le32(f->buf);
            }
            f->rd_phase = FEE_RD_DECIDED_BLANK;
            break;
        case FEE_RD_DECIDED_BLANK:
            {
                int r = flash_blank(f, slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES);
                if (r < 0) {
                    read_finish(f, FEE_FAILED);
                } else if (r == 0) {
                    f->rd_phase = FEE_RD_DECIDED_READ;
                } else {
                    read_judge_slot(f);
                }
            }
            break;
        case FEE_RD_DECIDED_READ:
            if (flash_read(f, slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES)) {
                f->cur_decided = le32(f->buf);
            }
            read_judge_slot(f);
            break;
        case FEE_RD_DATA_BLANK:
        case FEE_RD_DATA_READ:
            read_data_step(f, bank);
            break;
        default:
            read_finish(f, FEE_LOST);
            break;
        }
    }
}

/* ---- the save job (nvm.md 5.1, ARC-NVM-040 to 044) ---- */

/* The job ends. An entry of which a program call was made is used up, whatever the result; its data,
 * if it was programmed, lowers the limit for the next one. */
static void save_end(fee_t *f, fee_result_t result)
{
    if (f->wr_issued) {
        if (result == FEE_OK) {
            /* @impl ARC-NVM-053 : a value that was saved is the newest complete entry of its ID */
            index_note(f, f->wr_id, f->entry_count, cand_of_kind(f->wr_kind),
                       (f->wr_kind == FEE_KIND_DATA) ? fee_padded_length(f->wr_length) : 0U);
        }
        f->entry_count++;
        if ((f->wr_kind == FEE_KIND_DATA) && (f->wr_place < f->low_data)) {
            f->low_data = f->wr_place;
        }
    }
    f->result = result;
    f->state  = FEE_IDLE;
}

/* @impl ARC-NVM-043 : a save that ends without FEE_OK, with a program call made for its entry, first looks whether the place of
 * the entry is still blank (a worn sector may have taken nothing, not even the no): then it is not used up, because every search
 * ends at a blank entry and would never see what is saved behind it. The check is a step of its own (ARC-NVM-011). */
static void save_finish(fee_t *f, fee_result_t result)
{
    if (f->wr_issued && (result != FEE_OK)) {
        f->wr_result = result;
        f->wr_phase  = FEE_WR_ENTRY_BLANK;
    } else {
        save_end(f, result);
    }
}

/* @impl ARC-NVM-043 : blank: the entry is not counted, and nothing lowers `low_data`. Not blank: it is used up, as before.
 * @impl ARC-NVM-022 : the check fails: nothing is known about the place, so it is used up, and the next save switches the bank first */
static void save_entry_blank_step(fee_t *f)
{
    uint32_t bank = f->area.bank_addr[f->active_bank];
    int      r    = flash_blank(f, bank + f->wr_slot, ENTRY_BYTES);

    if (r == 1) {
        f->wr_issued = false;
    } else if (r < 0) {
        f->wr_must_switch = true;
    } else {
        /* not blank: used up */
    }
    save_end(f, f->wr_result);
}

/* @impl ARC-NVM-043 : a step failed. Before VALID is good, the entry gets no in DECIDED (save_no_step), and then the save
 * is tried once more in the other bank. After it, the value is durable. */
static void save_failed(fee_t *f)
{
    if (f->wr_step == FEE_WS_DECIDED) {
        save_finish(f, FEE_OK);         /* VALID was read back: the entry is complete without the yes */
    } else if (f->wr_issued) {
        f->wr_phase = FEE_WR_NO;
    } else {
        save_finish(f, FEE_FAILED);     /* nothing of the entry was programmed: nothing to mark */
    }
}

static void switch_begin(fee_t *f);

/* Where do the entry and the data go, and do they fit? ARC-NVM-032: one blank entry stays before the data. */
/* @impl ARC-NVM-032 : entries from the front, data from the back, and at least one blank entry between them */
/* @impl ARC-NVM-044 : new data ends where the lowest data of all good entries begins (`low_data`) */
/* @impl ARC-NVM-042 : if the entry and its data don't fit, the bank is switched first (5.2) */
static void save_prepare(fee_t *f)
{
    uint32_t    padded   = (f->wr_kind == FEE_KIND_DATA) ? fee_padded_length(f->wr_length) : 0U;
    uint32_t    slot     = HDR_BYTES + (f->entry_count * ENTRY_BYTES);
    uint32_t    need_end = slot + (2U * ENTRY_BYTES);               /* this entry, and one blank entry */
    fee_entry_t e;

    if (f->wr_must_switch || (f->low_data < padded) || ((f->low_data - padded) < need_end)) {
        switch_begin(f);
        return;
    }
    f->wr_slot  = slot;
    f->wr_place = (f->wr_kind == FEE_KIND_DATA) ? (f->low_data - padded) : 0U;
    e.block_id = f->wr_id;
    e.version  = f->wr_version;
    e.kind     = f->wr_kind;
    e.length   = (f->wr_kind == FEE_KIND_DATA) ? f->wr_length : 0U;
    e.place    = (uint16_t)f->wr_place;
    e.data_crc = 0U;
    if (!fee_entry_build(&e, f->wr_src, f->wr_head)) {
        save_finish(f, FEE_FAILED);
        return;
    }
    f->wr_off  = 0U;
    f->wr_step = FEE_WS_HEAD;
    f->wr_phase = (f->wr_kind == FEE_KIND_DATA) ? FEE_WR_PLACE_BLANK : FEE_WR_PROGRAM;
}

/* @impl ARC-NVM-044 : the place of the data is blank-checked first; if it is not blank, nothing is programmed there,
 * and nothing else in this bank: Fee switches the bank. A check that fails (ARC-NVM-022) is a failed step: it is
 * never taken for blank, and never for "not blank" either */
static void save_place_step(fee_t *f)
{
    uint32_t bank   = f->area.bank_addr[f->active_bank];
    uint32_t padded = fee_padded_length(f->wr_length);
    uint32_t left   = padded - f->wr_off;
    uint32_t n      = (left < (uint32_t)sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
    int      r      = flash_blank(f, bank + f->wr_place + f->wr_off, n);

    if (r == 1) {
        f->wr_off += n;
        if (f->wr_off >= padded) {
            f->wr_off   = 0U;
            f->wr_phase = FEE_WR_PROGRAM;
        }
    } else if (r == 0) {
        switch_begin(f);                /* not blank: the next free place is no good either */
    } else {
        save_finish(f, FEE_FAILED);
    }
}

/* @impl ARC-NVM-040 : words 0 to 3, the data, VALID and DECIDED, in this order, one program call each */
/* @impl ARC-NVM-042 : a save programs nothing but its own entry and data, and erases nothing */
static void save_program_step(fee_t *f)
{
    uint32_t bank = f->area.bank_addr[f->active_bank];
    uint32_t addr = bank + f->wr_slot;
    uint32_t len  = MARK_BYTES;
    uint32_t i;

    switch (f->wr_step) {
    case FEE_WS_HEAD:
        for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
            put_le32(&f->wbuf[4U * i], f->wr_head[i]);
        }
        len = ENTRY_HEAD_BYTES;
        break;
    case FEE_WS_DATA:
        {
            uint32_t left = fee_padded_length(f->wr_length) - f->wr_off;
            len = (left < (uint32_t)sizeof f->wbuf) ? left : (uint32_t)sizeof f->wbuf;
            for (i = 0U; i < len; i++) {
                f->wbuf[i] = ((f->wr_off + i) < f->wr_length) ? f->wr_src[f->wr_off + i] : 0U;
            }
            addr = bank + f->wr_place + f->wr_off;
        }
        break;
    case FEE_WS_VALID:
        put_le32(f->wbuf, fee_valid_word(f->wr_id));
        addr += ENTRY_HEAD_BYTES;
        break;
    default:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += ENTRY_HEAD_BYTES + MARK_BYTES;
        break;
    }
    f->wr_issued = true;
    if (flash_program(f, addr, len)) {
        f->wr_phase = FEE_WR_VERIFY;
    } else {
        save_failed(f);
    }
}

/* A step was programmed and read back good: go on with the next one. */
/* @impl ARC-NVM-041 : FEE_OK is reported only here, at the last step, so only after VALID was read back */
static void save_step_done(fee_t *f)
{
    f->wr_phase = FEE_WR_PROGRAM;
    switch (f->wr_step) {
    case FEE_WS_HEAD:
        f->wr_step = (f->wr_kind == FEE_KIND_DATA) ? FEE_WS_DATA : FEE_WS_VALID;
        break;
    case FEE_WS_DATA:
        f->wr_off += f->vf_len;
        if (f->wr_off >= fee_padded_length(f->wr_length)) {
            f->wr_step = FEE_WS_VALID;
        }
        break;
    case FEE_WS_VALID:
        f->wr_step = FEE_WS_DECIDED;
        break;
    default:
        save_finish(f, FEE_OK);         /* ARC-NVM-041: VALID was read back before this point */
        break;
    }
}

/* @impl ARC-NVM-040 : each step is read back before the next one is programmed */
/* @impl ARC-NVM-022 : a blank check that fails in the read back is a failed step */
static void save_verify_step(fee_t *f)
{
    fee_vf_t v = verify_step(f);

    if (v == FEE_VF_GOOD) {
        save_step_done(f);
    } else if ((v == FEE_VF_BAD) || (v == FEE_VF_ERROR)) {
        save_failed(f);
    } else {
        /* the read follows in the next call */
    }
}

/* @impl ARC-NVM-043 : the entry gets no in DECIDED (whether that works or not), then Fee switches the bank and tries once
 * more; a second failed try ends the save with FEE_FAILED. The switch for the second try is not "making room": it may follow
 * a switch that did (wr_switched is cleared), and it takes the same rules (erase permission, 64 IDs, last bank, fit). */
static void save_no_step(fee_t *f)
{
    put_le32(f->wbuf, FEE_DECIDED_NO);
    (void)flash_program(f, f->area.bank_addr[f->active_bank] + f->wr_slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES);
    if (f->wr_tries < 2U) {
        f->wr_tries    = 2U;
        f->wr_switched = false;
        switch_begin(f);
    } else {
        save_finish(f, FEE_FAILED);
    }
}

/* ---- the bank switch (nvm.md 5.2, ARC-NVM-050 to 054, 063) ---- */

/* @impl ARC-NVM-053 : a save that would not fit even in an empty bank starts no switch: it ends with FEE_FAILED */
/* A switch with the data of every ID, and one entry more for the save, one blank entry after it: does it fit in an empty
 * bank? If not, no switch can help, and none is started (it would only wear the flash). */
static bool switch_would_help_for(const fee_t *f, uint32_t padded_new, uint32_t extra_entries)
{
    uint32_t live = 0U;
    uint32_t data = 0U;
    uint32_t i;

    for (i = 0U; i < (uint32_t)f->ix_count; i++) {
        if (f->ix_kind[i] != (uint8_t)FEE_CAND_INVALIDATED) {
            live++;
            data += f->ix_len[i];
        }
    }
    return (HDR_BYTES + ((live + extra_entries) * ENTRY_BYTES) + data + padded_new) <= f->area.bank_size;
}

/* A save: the entry of the save, and one blank entry after it. */
static bool switch_would_help(const fee_t *f)
{
    uint32_t padded_new = (f->wr_kind == FEE_KIND_DATA) ? fee_padded_length(f->wr_length) : 0U;
    return switch_would_help_for(f, padded_new, 2U);
}

/* @impl ARC-NVM-071 : the copy of the start is possible: not in the last bank number, not with more than 64 IDs (ARC-NVM-053), and it fits.
 * Else Fee goes on in the active bank with the marks as they read. */
static bool start_switch_possible(const fee_t *f)
{
    return (f->active_number < FEE_BANK_NUMBER_MAX) && (!f->ix_over) && switch_would_help_for(f, 0U, 1U);
}

static void switch_fail(fee_t *f);

/* The target is the bank that is not active. The first try of the switch: ready if READY is good and all else is blank, else erased first. */
static void switch_init(fee_t *f)
{
    uint32_t i;
    for (i = 0U; i < FEE_INDEX_MAX; i++) {
        f->ix_conv[i] = false;
    }
    f->adv_pending = false;             /* the switch itself takes care of the bank: no erase in advance runs next to it */
    f->sw_target   = (uint8_t)(1 - f->active_bank);
    f->sw_tries    = 1U;
    f->sw_touched  = false;
    f->sw_i        = 0U;
    f->sw_slots    = 0U;
    f->sw_low      = f->area.bank_size;
    f->sw_er_index = 0U;
    if (f->other_ready) {
        f->sw_step  = FEE_SWS_HEADER;
        f->sw_phase = FEE_SW_PROGRAM;
    } else {
        f->sw_phase = FEE_SW_ERASE_DECIDED_BLANK;
    }
}

/* @impl ARC-NVM-053 : more than 64 IDs: no switch is started, the save ends with FEE_FAILED, every ID can still be read */
/* @impl ARC-NVM-063 : in the last bank number no switch is started either */
/* @impl ARC-NVM-014 : a switch that needs an erase starts only while fee_allow_erase is on; else FEE_ERASE_NEEDED, nothing is changed */
/* @impl ARC-NVM-054 : a target that is ready is used without an erase */
/* The entry does not fit, or its data place is not blank. */
static void switch_begin(fee_t *f)
{
    if (f->wr_switched || (f->active_number >= FEE_BANK_NUMBER_MAX) || f->ix_over || (!switch_would_help(f))) {
        save_finish(f, FEE_FAILED);
    } else if ((!f->other_ready) && (!f->erase_allowed)) {
        save_finish(f, FEE_ERASE_NEEDED);
    } else {
        f->sw_start = false;
        switch_init(f);
        f->wr_phase = FEE_WR_SWITCH;
    }
}

/* @impl ARC-NVM-071 : the start copies everything into a clean bank, with the same steps as a save. `other_ready` says whether the target
 * needs an erase; if it does and erases are not allowed, the start waits in STARTING (fee_erase_due is true) until they are. */
static void start_switch_begin(fee_t *f)
{
    f->sw_start = true;
    switch_init(f);
    f->phase = FEE_PH_SWITCH;
}

/* The switch ends without a new bank (the second try failed too): the start goes on in the active bank, with the marks as they read. */
static void switch_gave_up(fee_t *f)
{
    if (f->sw_start) {
        f->sw_start = false;
        start_done(f, FEE_IDLE);
    } else {
        save_finish(f, FEE_FAILED);
    }
}

/* A blank check that fails says nothing (ARC-NVM-022): in a save it is a failed step, in the start it ends the start in BROKEN. */
static void switch_blank_error(fee_t *f)
{
    if (f->sw_start) {
        f->sw_start = false;
        start_done(f, FEE_BROKEN);
    } else {
        switch_fail(f);
    }
}

/* @impl ARC-NVM-055 : a step failed in the target bank: the first time, the target is erased and the switch runs once more
 * from its start (whatever the erase needs, the permission too: without it the save ends with FEE_ERASE_NEEDED); the second
 * time, the save ends with FEE_FAILED, and the old bank, never touched, stays active. Never a third try. */
static void switch_failed(fee_t *f)
{
    if (f->sw_tries < 2U) {
        uint32_t i;
        for (i = 0U; i < FEE_INDEX_MAX; i++) {
            f->ix_conv[i] = false;
        }
        f->sw_tries    = 2U;
        f->sw_touched  = false;
        f->sw_i        = 0U;
        f->sw_slots    = 0U;
        f->sw_low      = f->area.bank_size;
        f->sw_er_index = 0U;
        f->other_ready = false;         /* whatever the target held, it is erased now */
        f->sw_phase    = FEE_SW_ERASE_DECIDED_BLANK;
    } else {
        switch_gave_up(f);              /* a save ends with FEE_FAILED, the start goes on in the active bank */
    }
}

/* @impl ARC-NVM-052 : the old bank is never programmed or erased by a switch: every call below goes to the target */
/* A step failed. Once the target has its header, it gets no first, so that a half-written ACTIVE can never make it active. */
static void switch_fail(fee_t *f)
{
    if (f->sw_touched) {
        f->sw_phase = FEE_SW_NO;
    } else {
        switch_failed(f);
    }
}

static void switch_no_step(fee_t *f)
{
    put_le32(f->wbuf, FEE_DECIDED_NO);
    (void)flash_program(f, f->area.bank_addr[f->sw_target] + HDR_DECIDED_OFFSET, MARK_BYTES);
    switch_failed(f);
}

/* The target is the active bank now: everything it holds was copied and read back. The save goes on in it. */
/* @impl ARC-NVM-050 : the newest value of every ID is in the new bank, in the order the IDs were first seen */
/* @impl ARC-NVM-051 : an invalidated ID is not copied: it leaves the index; a damaged or lost one is a lost entry now */
/* @impl ARC-NVM-056 : the switch ends, and the old bank waits for its erase in advance (advance_step) */
static void switch_complete(fee_t *f)
{
    uint32_t i;
    uint32_t j = 0U;

    for (i = 0U; i < (uint32_t)f->ix_count; i++) {
        if (f->ix_kind[i] != (uint8_t)FEE_CAND_INVALIDATED) {
            bool lost = f->ix_conv[i] || (f->ix_kind[i] != (uint8_t)FEE_CAND_DATA);
            f->ix_id[j]   = f->ix_id[i];
            f->ix_slot[j] = (uint16_t)j;
            f->ix_len[j]  = lost ? 0U : f->ix_len[i];
            f->ix_kind[j] = (uint8_t)(lost ? FEE_CAND_LOST : FEE_CAND_DATA);
            j++;
        }
    }
    for (i = j; i < (uint32_t)f->ix_count; i++) {
        f->ix_id[i]   = 0U;
        f->ix_slot[i] = 0U;
        f->ix_len[i]  = 0U;
        f->ix_kind[i] = (uint8_t)FEE_CAND_NONE;
    }
    for (i = 0U; i < FEE_INDEX_MAX; i++) {
        f->ix_conv[i] = false;
    }
    f->ix_count      = (uint8_t)j;
    f->active_bank   = (int32_t)f->sw_target;
    f->active_number = f->active_number + 1U;
    f->entry_count   = f->sw_slots;
    f->low_data      = f->sw_low;
    f->walk_low      = f->sw_low;
    f->other_ready   = false;           /* the old bank is dirty: erased in advance (ARC-NVM-056), or by the next switch that needs it */
    f->adv_pending   = true;
    f->adv_step      = FEE_ADV_SECTOR;
    f->adv_index     = 0U;
    f->wr_must_switch = false;          /* the new bank has no entry of which the place is in doubt */
    f->wr_issued     = false;           /* an entry of the first try stays in the old bank; the entry that follows is a new one */
    if (f->sw_start) {
        f->sw_start = false;
        start_done(f, FEE_IDLE);        /* ARC-NVM-071: the first answer comes from the clean bank */
    } else {
        f->wr_switched = true;
        f->wr_phase    = FEE_WR_PREPARE;
    }
}

/* The next entry that is copied, or ACTIVE when there is none: every copied entry was read back by now. */
/* @impl ARC-NVM-052 : ACTIVE is programmed only after every copied entry was read back */
static void switch_next_entry(fee_t *f)
{
    while ((f->sw_i < (uint32_t)f->ix_count) && (f->ix_kind[f->sw_i] == (uint8_t)FEE_CAND_INVALIDATED)) {
        f->sw_i++;
    }
    if (f->sw_i >= (uint32_t)f->ix_count) {
        f->sw_step  = FEE_SWS_ACTIVE;
        f->sw_phase = FEE_SW_PROGRAM;
    } else {
        f->sw_phase = FEE_SW_HEAD_BLANK;
    }
}

/* The entry to copy is settled (sw_entry, the CRC of its data): where does it go in the target, and what are its words 0 to 3? */
static void switch_build_head(fee_t *f)
{
    uint32_t padded = (f->sw_entry.kind == FEE_KIND_DATA) ? fee_padded_length(f->sw_entry.length) : 0U;
    uint32_t need_end = HDR_BYTES + ((f->sw_slots + 2U) * ENTRY_BYTES);         /* this entry, and one blank entry */
    bool     ok = (f->sw_low >= padded) && ((f->sw_low - padded) >= need_end);

    if (ok) {
        if (f->sw_entry.kind == FEE_KIND_DATA) {
            f->sw_entry.place = (uint16_t)(f->sw_low - padded);
        }
        ok = fee_entry_build_crc(&f->sw_entry, f->sw_src_crc, f->sw_head);
    }
    if (ok) {
        f->sw_step  = FEE_SWS_ENTRY_HEAD;
        f->sw_phase = FEE_SW_PROGRAM;
    } else {
        switch_fail(f);                 /* can't happen: the data of the old bank fits in the new one */
    }
}

/* @impl ARC-NVM-051 : a value that is lost (or whose data turned out damaged) is copied as an entry of kind lost, with its version */
static void switch_entry_lost(fee_t *f, uint8_t version)
{
    f->sw_entry.block_id = f->ix_id[f->sw_i];
    f->sw_entry.version  = version;
    f->sw_entry.kind     = FEE_KIND_LOST;
    f->sw_entry.length   = 0U;
    f->sw_entry.place    = 0U;
    f->sw_entry.data_crc = 0U;
    f->sw_src_crc        = 0U;
    f->ix_conv[f->sw_i]  = true;
    switch_build_head(f);
}

/* Words 0 to 3 of the entry in the old bank are good, and name this ID. */
static bool switch_head_is_sane(const fee_t *f, const fee_entry_t *e, uint32_t slot_off)
{
    bool ok = (e->block_id == f->ix_id[f->sw_i]);
    if (ok && (e->kind == FEE_KIND_DATA)) {
        uint32_t end = (uint32_t)e->place + fee_padded_length(e->length);
        ok = ((uint32_t)e->place >= (slot_off + ENTRY_BYTES)) && (end <= f->area.bank_size);
    }
    return ok;
}

/* @impl ARC-NVM-020 : blank check first, then read_checked; ARC-NVM-022: a blank check that fails fails the switch */
static void switch_head_step(fee_t *f)
{
    uint32_t slot_off = HDR_BYTES + ((uint32_t)f->ix_slot[f->sw_i] * ENTRY_BYTES);
    uint32_t old      = f->area.bank_addr[f->active_bank] + slot_off;

    if (f->sw_phase == FEE_SW_HEAD_BLANK) {
        int r = flash_blank(f, old, ENTRY_HEAD_BYTES);
        if (r < 0) {
            switch_blank_error(f);
        } else if (r == 0) {
            f->sw_phase = FEE_SW_HEAD_READ;
        } else {
            switch_entry_lost(f, 0U);   /* can't be: the entry was complete when it was found */
        }
    } else {
        fee_entry_t e;
        bool        good = false;
        if (flash_read(f, old, ENTRY_HEAD_BYTES)) {
            uint32_t words[FEE_ENTRY_HEAD_WORDS];
            uint32_t i;
            for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
                words[i] = le32(&f->buf[4U * i]);
            }
            good = fee_entry_read(words, &e) && switch_head_is_sane(f, &e, slot_off);
        }
        if (!good) {
            switch_entry_lost(f, 0U);   /* a damaged entry: only its VALID says whose it was */
        } else if ((e.kind == FEE_KIND_DATA) && (f->ix_kind[f->sw_i] == (uint8_t)FEE_CAND_DATA)) {
            f->sw_entry     = e;
            f->sw_src_place = e.place;
            f->sw_src_crc   = e.data_crc;
            f->sw_off       = 0U;
            f->sw_crc       = FEE_CRC32_INIT;
            f->sw_phase     = FEE_SW_DATA_BLANK;
        } else {
            switch_entry_lost(f, e.version);
        }
    }
}

/* First pass over the data: is it whole? It is read as the read job reads it, and checked against its CRC. */
/* @impl ARC-NVM-035 : data that does not match its CRC is lost, and is copied as lost, never as the data it has now */
static void switch_data_step(fee_t *f)
{
    uint32_t padded = fee_padded_length(f->sw_entry.length);
    uint32_t left   = padded - f->sw_off;
    uint32_t n      = (left < (uint32_t)sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
    uint32_t addr   = f->area.bank_addr[f->active_bank] + f->sw_src_place + f->sw_off;
    bool     piece  = false;

    if (f->sw_phase == FEE_SW_DATA_BLANK) {
        int r = flash_blank(f, addr, n);
        if (r < 0) {
            switch_blank_error(f);
        } else if (r == 0) {
            f->sw_phase = FEE_SW_DATA_READ;
        } else {
            uint32_t i;
            for (i = 0U; i < n; i++) {
                f->buf[i] = 0xFFU;      /* erased flash reads as 0xFF; nothing to read */
            }
            piece = true;
        }
    } else if (flash_read(f, addr, n)) {
        piece = true;
    } else {
        switch_entry_lost(f, f->sw_entry.version);      /* a word that can't be read: damaged */
    }
    if (piece) {
        f->sw_crc = fee_crc32_update(f->sw_crc, f->buf, n);
        f->sw_off += n;
        if (f->sw_off < padded) {
            f->sw_phase = FEE_SW_DATA_BLANK;
        } else if ((f->sw_crc ^ FEE_CRC32_INIT) == f->sw_src_crc) {
            switch_build_head(f);       /* whole: the second pass copies it */
        } else {
            switch_entry_lost(f, f->sw_entry.version);
        }
    }
}

/* Second pass: the data is read again, 32 bytes a step, and programmed. Its CRC is checked once more at the end. */
static void switch_copy_step(fee_t *f)
{
    uint32_t padded = fee_padded_length(f->sw_entry.length);
    uint32_t left   = padded - f->sw_off;
    uint32_t n      = (left < (uint32_t)sizeof f->buf) ? left : (uint32_t)sizeof f->buf;
    uint32_t addr   = f->area.bank_addr[f->active_bank] + f->sw_src_place + f->sw_off;
    bool     piece  = false;

    if (f->sw_phase == FEE_SW_COPY_BLANK) {
        int r = flash_blank(f, addr, n);
        if (r < 0) {
            switch_blank_error(f);
        } else if (r == 0) {
            f->sw_phase = FEE_SW_COPY_READ;
        } else {
            uint32_t i;
            for (i = 0U; i < n; i++) {
                f->buf[i] = 0xFFU;
            }
            piece = true;
        }
    } else if (flash_read(f, addr, n)) {
        piece = true;
    } else {
        switch_fail(f);                 /* it was readable a moment ago */
    }
    if (piece) {
        f->sw_crc   = fee_crc32_update(f->sw_crc, f->buf, n);
        f->sw_step  = FEE_SWS_DATA;
        f->sw_phase = FEE_SW_PROGRAM;
    }
}

/* One erase step of the target: its DECIDED first (as ARC-NVM-067), then the sectors, the one with the header last. */
/* @impl ARC-NVM-014 : every step of the erase, also the no before it, waits for the permission: without it the save ends with
 * FEE_ERASE_NEEDED, whatever was erased so far, and the old bank is untouched */
static void switch_erase_step(fee_t *f)
{
    uint32_t tb      = f->area.bank_addr[f->sw_target];
    uint32_t sectors = f->area.bank_size / f->flash->sector_size;

    if (!f->erase_allowed) {
        if (!f->sw_start) {
            save_finish(f, FEE_ERASE_NEEDED);
        }                               /* else: the start waits, in STARTING, and fee_erase_due says so (ARC-NVM-071) */
    } else if (f->sw_phase == FEE_SW_ERASE_DECIDED_BLANK) {
        int r = flash_blank(f, tb + HDR_DECIDED_OFFSET, MARK_BYTES);
        if (r < 0) {
            if (f->sw_start) {
                switch_blank_error(f);
            } else {
                switch_failed(f);
            }
        } else {
            f->sw_er_index = 0U;
            f->sw_phase    = (r == 1) ? FEE_SW_ERASE_NO : FEE_SW_ERASE_SECTOR;
        }
    } else if (f->sw_phase == FEE_SW_ERASE_NO) {
        put_le32(f->wbuf, FEE_DECIDED_NO);
        (void)flash_program(f, tb + HDR_DECIDED_OFFSET, MARK_BYTES);       /* an error does not stop the erase */
        f->sw_phase = FEE_SW_ERASE_SECTOR;
    } else {
        uint32_t sector = (f->sw_er_index + 1U) % sectors;                  /* 1, 2, ... and sector 0 last */
        if (f->flash->erase_sector(tb + (sector * f->flash->sector_size)) != 0) {
            switch_failed(f);
        } else {
            f->sw_er_index++;
            if (f->sw_er_index >= sectors) {
                f->sw_step  = FEE_SWS_READY;
                f->sw_phase = FEE_SW_PROGRAM;
            }
        }
    }
}

/* @impl ARC-NVM-040 : every program call of the switch is read back, as in a save, before the next one */
/* @impl ARC-NVM-073 : the switch programs SETTLED yes after DECIDED yes was read back, and nothing after it */
/* @impl ARC-NVM-030 : the bank header of the target is stored as in Table 5, with SETTLED at word 11 */
/* One program call: what sw_step says, into the target. */
static void switch_program_step(fee_t *f)
{
    uint32_t tb   = f->area.bank_addr[f->sw_target];
    uint32_t slot = tb + HDR_BYTES + (f->sw_slots * ENTRY_BYTES);
    uint32_t addr = tb;
    uint32_t len  = MARK_BYTES;
    uint32_t i;

    switch (f->sw_step) {
    case FEE_SWS_READY:
        put_le32(f->wbuf, FEE_READY);
        addr += HDR_READY_OFFSET;
        break;
    case FEE_SWS_HEADER:
        {
            uint32_t w[FEE_HEADER_CRC_WORDS];
            (void)fee_header_build(f->active_number + 1U, f->area.bank_size, w);
            for (i = 0U; i < FEE_HEADER_CRC_WORDS; i++) {
                put_le32(&f->wbuf[4U * i], w[i]);
            }
            len = HDR_COPY_BYTES + HDR_COPY_BYTES;
            f->sw_touched  = true;      /* from here on the target is not ready, and a failure marks it no */
            f->other_ready = false;
        }
        break;
    case FEE_SWS_ENTRY_HEAD:
        for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
            put_le32(&f->wbuf[4U * i], f->sw_head[i]);
        }
        len  = ENTRY_HEAD_BYTES;
        addr = slot;
        break;
    case FEE_SWS_DATA:
        {
            uint32_t left = fee_padded_length(f->sw_entry.length) - f->sw_off;
            len = (left < (uint32_t)sizeof f->wbuf) ? left : (uint32_t)sizeof f->wbuf;
            for (i = 0U; i < len; i++) {
                f->wbuf[i] = f->buf[i];
            }
            addr = tb + f->sw_entry.place + f->sw_off;
        }
        break;
    case FEE_SWS_VALID:
        put_le32(f->wbuf, fee_valid_word(f->ix_id[f->sw_i]));
        addr = slot + ENTRY_HEAD_BYTES;
        break;
    case FEE_SWS_DECIDED:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr = slot + ENTRY_HEAD_BYTES + MARK_BYTES;
        break;
    case FEE_SWS_ACTIVE:
        put_le32(f->wbuf, FEE_ACTIVE);
        addr += HDR_ACTIVE_OFFSET;
        break;
    case FEE_SWS_BANK_DECIDED:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_DECIDED_OFFSET;
        break;
    default:                            /* FEE_SWS_BANK_SETTLED: after DECIDED was read back (ARC-NVM-073) */
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_SETTLED_OFFSET;
        break;
    }
    if (flash_program(f, addr, len)) {
        f->sw_phase = FEE_SW_VERIFY;
    } else if ((f->sw_step == FEE_SWS_BANK_DECIDED) || (f->sw_step == FEE_SWS_BANK_SETTLED)) {
        switch_complete(f);             /* ACTIVE is good: the bank is active whatever DECIDED and SETTLED hold */
    } else {
        switch_fail(f);
    }
}

/* A step was programmed and read back good: go on with the next one. */
static void switch_step_done(fee_t *f)
{
    switch (f->sw_step) {
    case FEE_SWS_READY:
        f->other_ready = true;          /* erased, and READY is good */
        f->sw_step     = FEE_SWS_HEADER;
        f->sw_phase    = FEE_SW_PROGRAM;
        break;
    case FEE_SWS_HEADER:
        f->sw_i = 0U;
        switch_next_entry(f);
        break;
    case FEE_SWS_ENTRY_HEAD:
        if (f->sw_entry.kind == FEE_KIND_DATA) {
            f->sw_off   = 0U;
            f->sw_crc   = FEE_CRC32_INIT;
            f->sw_phase = FEE_SW_COPY_BLANK;
        } else {
            f->sw_step  = FEE_SWS_VALID;
            f->sw_phase = FEE_SW_PROGRAM;
        }
        break;
    case FEE_SWS_DATA:
        f->sw_off += f->vf_len;
        if (f->sw_off < fee_padded_length(f->sw_entry.length)) {
            f->sw_phase = FEE_SW_COPY_BLANK;
        } else if ((f->sw_crc ^ FEE_CRC32_INIT) == f->sw_src_crc) {
            f->sw_step  = FEE_SWS_VALID;
            f->sw_phase = FEE_SW_PROGRAM;
        } else {
            switch_fail(f);             /* the data changed between the two passes: VALID is never programmed */
        }
        break;
    case FEE_SWS_VALID:
        f->sw_step  = FEE_SWS_DECIDED;
        f->sw_phase = FEE_SW_PROGRAM;
        break;
    case FEE_SWS_DECIDED:
        f->sw_slots++;
        if (f->sw_entry.kind == FEE_KIND_DATA) {
            f->sw_low = f->sw_entry.place;
        }
        f->sw_i++;
        switch_next_entry(f);
        break;
    case FEE_SWS_ACTIVE:
        f->sw_step  = FEE_SWS_BANK_DECIDED;
        f->sw_phase = FEE_SW_PROGRAM;
        break;
    case FEE_SWS_BANK_DECIDED:
        f->sw_step  = FEE_SWS_BANK_SETTLED;     /* ARC-NVM-073: DECIDED was read back, so SETTLED follows */
        f->sw_phase = FEE_SW_PROGRAM;
        break;
    default:                            /* FEE_SWS_BANK_SETTLED */
        switch_complete(f);
        break;
    }
}

/* @impl ARC-NVM-040 : the read back of a step of the switch; a step that fails is tried once more after an erase (ARC-NVM-055) */
static void switch_verify_step(fee_t *f)
{
    fee_vf_t v = verify_step(f);

    if (v == FEE_VF_GOOD) {
        switch_step_done(f);
    } else if (v == FEE_VF_ERROR) {
        if ((!f->sw_start) && ((f->sw_step == FEE_SWS_BANK_DECIDED) || (f->sw_step == FEE_SWS_BANK_SETTLED))) {
            switch_complete(f);         /* ACTIVE is good: the bank is active whatever DECIDED and SETTLED hold */
        } else {
            switch_blank_error(f);      /* a blank check that fails says nothing (ARC-NVM-022) */
        }
    } else if (v == FEE_VF_BAD) {
        if ((f->sw_step == FEE_SWS_BANK_DECIDED) || (f->sw_step == FEE_SWS_BANK_SETTLED)) {
            switch_complete(f);         /* ACTIVE is good: the bank is active whatever DECIDED and SETTLED hold */
        } else {
            switch_fail(f);
        }
    } else {
        /* the read follows in the next call */
    }
}

static void switch_step(fee_t *f)
{
    switch (f->sw_phase) {
    case FEE_SW_ERASE_DECIDED_BLANK:
    case FEE_SW_ERASE_NO:
    case FEE_SW_ERASE_SECTOR:
        switch_erase_step(f);
        break;
    case FEE_SW_PROGRAM:
        switch_program_step(f);
        break;
    case FEE_SW_VERIFY:
        switch_verify_step(f);
        break;
    case FEE_SW_HEAD_BLANK:
    case FEE_SW_HEAD_READ:
        switch_head_step(f);
        break;
    case FEE_SW_DATA_BLANK:
    case FEE_SW_DATA_READ:
        switch_data_step(f);
        break;
    case FEE_SW_COPY_BLANK:
    case FEE_SW_COPY_READ:
        switch_copy_step(f);
        break;
    default:                            /* FEE_SW_NO */
        switch_no_step(f);
        break;
    }
}

/* @impl ARC-NVM-071 : the copy of the start is the switch of a save, one flash call per fee_main */
static void start_switch_step(fee_t *f)
{
    switch_step(f);
}

static void save_step(fee_t *f)
{
    switch (f->wr_phase) {
    case FEE_WR_PREPARE:
        save_prepare(f);
        break;
    case FEE_WR_PLACE_BLANK:
        save_place_step(f);
        break;
    case FEE_WR_PROGRAM:
        save_program_step(f);
        break;
    case FEE_WR_VERIFY:
        save_verify_step(f);
        break;
    case FEE_WR_SWITCH:
        switch_step(f);
        break;
    case FEE_WR_ENTRY_BLANK:
        save_entry_blank_step(f);
        break;
    default:                            /* FEE_WR_NO */
        save_no_step(f);
        break;
    }
}

/* ---- the erase in advance of the old bank (nvm.md 5.2, ARC-NVM-056, 057) ---- */

/* The erase in advance ends, done or not. The state goes back to IDLE; `other_ready` says which. */
static void advance_end(fee_t *f, bool ready)
{
    f->adv_pending = false;
    f->other_ready = ready;
    f->state       = FEE_IDLE;
}

/* The program call of READY, with a buffer of its own: a request between two steps uses the step buffers of Fee. */
static void advance_ready(fee_t *f)
{
    uint8_t w[MARK_BYTES];
    put_le32(w, FEE_READY);
    if (f->flash->write(f->area.bank_addr[1 - f->active_bank] + HDR_READY_OFFSET, w, (size_t)MARK_BYTES) == 0) {
        f->adv_step = FEE_ADV_VERIFY;
    } else {
        advance_end(f, false);          /* ARC-NVM-057: no READY, the next switch erases the bank */
    }
}

/* The read back of READY: blank check, then read, in one call (a request must not come between them: ARC-NVM-020). */
static void advance_verify(fee_t *f)
{
    uint32_t addr = f->area.bank_addr[1 - f->active_bank] + HDR_READY_OFFSET;
    bool     good = false;

    if (flash_blank(f, addr, MARK_BYTES) == 0) {
        uint8_t r[MARK_BYTES];
        good = (f->flash->read_checked(addr, r, (size_t)MARK_BYTES) == 0) && (le32(r) == FEE_READY);
    }
    advance_end(f, good);
}

/* @impl ARC-NVM-056 : after a switch, or a start that finds the other bank not ready, that bank is erased as soon as erases are allowed,
 * one sector a call (the one with the header last), then READY is programmed and read back. It is not a job: the state is BUSY_INTERNAL,
 * a request is accepted between two steps and done first. A step is one erase or program call, or the read back: a blank check and a read
 * in one call (ARC-NVM-011 allows up to 8). fee_erase_due stays true until READY was read back good.
 * @impl ARC-NVM-057 : a step that fails ends the erase in advance: Fee goes on saving in the active bank, and the next switch that needs the
 * bank erases it (switch_init sees no READY).
 * @impl ARC-NVM-014 : a step starts only while fee_allow_erase is on; without it the state is IDLE, and the erase waits */
static void advance_step(fee_t *f)
{
    if (!f->erase_allowed) {
        f->state = FEE_IDLE;
    } else {
        f->state = FEE_BUSY_INTERNAL;
        if (f->adv_step == FEE_ADV_SECTOR) {
            uint32_t sectors = f->area.bank_size / f->flash->sector_size;
            uint32_t sector  = (f->adv_index + 1U) % sectors;                /* 1, 2, ... and sector 0 last */
            if (f->flash->erase_sector(f->area.bank_addr[1 - f->active_bank] + (sector * f->flash->sector_size)) != 0) {
                advance_end(f, false);
            } else {
                f->adv_index++;
                if (f->adv_index >= sectors) {
                    f->adv_step = FEE_ADV_READY;
                }
            }
        } else if (f->adv_step == FEE_ADV_READY) {
            advance_ready(f);
        } else {
            advance_verify(f);
        }
    }
}

/* ---- fee_clear (nvm.md 5.3, ARC-NVM-064) ---- */

/* The job ends. */
static void clear_end(fee_t *f, fee_result_t result, fee_state_t state)
{
    f->job    = FEE_JOB_NONE;
    f->result = result;
    f->state  = state;
}

/* The job ends with the area half erased, or half formatted: nothing is known of it until fee_clear ends with FEE_OK. */
static void clear_broken(fee_t *f, fee_result_t result)
{
    f->active_bank   = -1;
    f->active_number = 0U;
    f->other_ready   = false;
    clear_end(f, result, FEE_BROKEN);
}

/* The last step is read back: the area is a new chip, and the bank that is not active is erased already, so only its READY is left
 * (the erase in advance, ARC-NVM-056, from its last two steps). */
static void clear_done(fee_t *f)
{
    f->active_bank   = 0;
    f->active_number = 1U;
    f->entry_count   = 0U;
    f->low_data      = f->area.bank_size;
    f->walk_low      = f->area.bank_size;
    f->wr_must_switch = false;
    index_reset(f);
    f->other_ready   = false;
    f->adv_pending   = true;
    f->adv_step      = FEE_ADV_READY;
    f->adv_index     = f->area.bank_size / f->flash->sector_size;
    clear_end(f, FEE_OK, FEE_IDLE);
}

/* One sector a call, bank 1 first, then bank 0, the sector with the header last (as ARC-NVM-067). Every sector is erased, whatever it reads:
 * a sector that a cut erase left blank but not programmable is erased again. */
static void clear_erase(fee_t *f)
{
    if (!f->erase_allowed) {
        clear_broken(f, FEE_ERASE_NEEDED);      /* taken away between two sectors: what is erased stays erased */
    } else {
        uint32_t sectors = f->area.bank_size / f->flash->sector_size;
        uint32_t sector  = (f->clr_index + 1U) % sectors;               /* 1, 2, ... and sector 0 last */
        if (f->flash->erase_sector(f->area.bank_addr[f->clr_bank] + (sector * f->flash->sector_size)) != 0) {
            clear_broken(f, FEE_FAILED);
        } else {
            f->clr_index++;
            if (f->clr_index >= sectors) {
                f->clr_index = 0U;
                if (f->clr_bank == 1U) {
                    f->clr_bank = 0U;
                } else {
                    f->clr_step  = 0U;
                    f->clr_phase = FEE_CLR_FORMAT_WRITE;
                }
            }
        }
    }
}

/* Bank 0 gets number 1, as the first format of a new chip does (ARC-NVM-066): the header twice, then READY, ACTIVE, DECIDED yes and
 * SETTLED yes, each read back. A step that fails ends the job with FEE_FAILED: the caller calls fee_clear again. */
static void clear_format_write(fee_t *f)
{
    uint32_t addr = f->area.bank_addr[0];
    uint32_t len  = MARK_BYTES;
    uint32_t w[FEE_HEADER_CRC_WORDS];
    uint32_t i;
    bool     ok = true;

    switch (f->clr_step) {
    case 0U:
        ok = fee_header_build(1U, f->area.bank_size, w);
        for (i = 0U; ok && (i < FEE_HEADER_CRC_WORDS); i++) {
            put_le32(&f->wbuf[4U * i], w[i]);
        }
        len = HDR_COPY_BYTES + HDR_COPY_BYTES;
        break;
    case 1U:
        put_le32(f->wbuf, FEE_READY);
        addr += HDR_READY_OFFSET;
        break;
    case 2U:
        put_le32(f->wbuf, FEE_ACTIVE);
        addr += HDR_ACTIVE_OFFSET;
        break;
    case 3U:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_DECIDED_OFFSET;
        break;
    default:
        put_le32(f->wbuf, FEE_DECIDED_YES);
        addr += HDR_SETTLED_OFFSET;
        break;
    }
    if (ok && flash_program(f, addr, len)) {
        f->clr_phase = FEE_CLR_FORMAT_VERIFY;
    } else {
        clear_broken(f, FEE_FAILED);
    }
}

static void clear_format_verify(fee_t *f)
{
    fee_vf_t v = verify_step(f);

    if ((v == FEE_VF_ERROR) || (v == FEE_VF_BAD)) {
        clear_broken(f, FEE_FAILED);
    } else if (v == FEE_VF_GOOD) {
        f->clr_step++;
        if (f->clr_step > 4U) {
            clear_done(f);
        } else {
            f->clr_phase = FEE_CLR_FORMAT_WRITE;
        }
    } else {
        /* the read follows in the next call */
    }
}

/* @impl ARC-NVM-064 : both banks are erased, every sector, the one with the header last, then bank 0 is formatted with number 1 like a new chip.
 * The job is one flash call per fee_main. Without the permission to erase it ends with FEE_ERASE_NEEDED before any call, and the state is
 * as it was; a permission taken away later, or an error, ends it in BROKEN: the area is half erased, fee_clear is called again.
 * @impl ARC-NVM-014 : an erase starts only while fee_allow_erase is on
 * @impl ARC-NVM-065 : this is the only code that erases the bank that holds data, or formats over it, and only a request starts it */
static void clear_step(fee_t *f)
{
    if (f->clr_phase == FEE_CLR_BEGIN) {
        if (!f->erase_allowed) {
            clear_end(f, FEE_ERASE_NEEDED, f->clr_prev);
        } else {
            f->adv_pending   = false;           /* the erase in advance is part of the job now */
            f->active_bank   = -1;
            f->active_number = 0U;
            f->other_ready   = false;
            f->clr_bank      = 1U;
            f->clr_index     = 0U;
            f->clr_phase     = FEE_CLR_ERASE;
            clear_erase(f);
        }
    } else if (f->clr_phase == FEE_CLR_ERASE) {
        clear_erase(f);
    } else if (f->clr_phase == FEE_CLR_FORMAT_WRITE) {
        clear_format_write(f);
    } else {
        clear_format_verify(f);
    }
}

/* @impl ARC-NVM-011 : at most one flash call per call: a blank check or a read of 32 bytes at most, or one program or erase call */
/* @impl ARC-NVM-013 : FEE_READ_ONLY never erases or programs: no request can start a job that does, and the start does not in this mode */
void fee_main(fee_t *f)
{
    if (f != NULL) {
        if (f->state == FEE_STARTING) {
            start_step(f);
        } else if (f->state == FEE_BUSY) {
            if (f->job == FEE_JOB_SAVE) {
                save_step(f);
            } else if (f->job == FEE_JOB_CLEAR) {
                clear_step(f);
            } else {
                read_step(f);
            }
        } else if ((f->state == FEE_IDLE) || (f->state == FEE_BUSY_INTERNAL)) {
            if (f->adv_pending) {
                advance_step(f);        /* no job runs: the erase in advance goes on (ARC-NVM-056) */
            } else {
                f->state = FEE_IDLE;
            }
        } else {
            /* BROKEN: nothing to do */
        }
    }
}

/* ---- the requests ---- */

/* @impl ARC-NVM-010 : one job at a time: a read is accepted only in IDLE (not while starting, not while a job runs, not in BROKEN) */
/* @impl ARC-NVM-012 : the job ends with a result of Table 4; PENDING until then */
/* @impl ARC-NVM-015 : fee_info is cleared here and set only by a read that gave a value (or its length) */
bool fee_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    bool accepted = (f != NULL) && (dst != NULL) && ((f->state == FEE_IDLE) || (f->state == FEE_BUSY_INTERNAL));
    if (accepted) {
        read_job_reset(f);
        f->job          = FEE_JOB_READ;
        f->rd_id        = id;
        f->rd_dst       = dst;
        f->rd_size      = size;
        f->info.version = 0U;
        f->info.length  = 0U;
        f->result       = FEE_PENDING;
        f->state        = FEE_BUSY;
    }
    return accepted;
}

/* A save or an invalidation is accepted: the entry is built in the first steps of fee_main. */
static void save_job_begin(fee_t *f, uint16_t id, uint8_t version, fee_kind_t kind, const uint8_t *src, uint16_t length)
{
    f->job        = FEE_JOB_SAVE;
    f->wr_id      = id;
    f->wr_version = version;
    f->wr_kind    = kind;
    f->wr_src     = src;
    f->wr_length  = length;
    f->wr_phase   = FEE_WR_PREPARE;
    f->wr_step    = FEE_WS_HEAD;
    f->wr_slot    = 0U;
    f->wr_place   = 0U;
    f->wr_off     = 0U;
    f->wr_issued  = false;
    f->wr_switched = false;
    f->wr_tries   = 1U;
    f->result     = FEE_PENDING;
    f->state      = FEE_BUSY;
}

/* Only the writing mode, only in IDLE (ARC-NVM-010), and only with a started area. */
static bool can_write(const fee_t *f)
{
    return (f != NULL) && (f->mode == FEE_READ_WRITE) && ((f->state == FEE_IDLE) || (f->state == FEE_BUSY_INTERNAL)) &&
           (f->active_bank >= 0);
}

/* @impl ARC-NVM-010 : a request during a job, before the start has finished, or in read-only mode is refused and changes nothing */
/* @impl ARC-NVM-015 : the length is 1 to 2048 bytes, and is stored with the version */
bool fee_write(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t length)
{
    bool accepted = can_write(f) && (src != NULL) && (length >= 1U) && (length <= FEE_MAX_LENGTH);
    if (accepted) {
        save_job_begin(f, id, version, FEE_KIND_DATA, src, length);
    }
    return accepted;
}

/* @impl ARC-NVM-010 : the same rules as fee_write; the entry has the kind "invalidated" and no data */
bool fee_invalidate(fee_t *f, uint16_t id)
{
    bool accepted = can_write(f);
    if (accepted) {
        save_job_begin(f, id, 0U, FEE_KIND_INVALIDATED, NULL, 0U);
    }
    return accepted;
}

/* @impl ARC-NVM-064 : accepted in writing mode, in IDLE and BROKEN (and in the erase in advance, which is no job); the job runs in fee_main
 * @impl ARC-NVM-010 : refused, and nothing changes, in read-only mode, while the start runs and during a job
 * @impl ARC-NVM-013 : read-only never erases or programs: the request is refused there */
bool fee_clear(fee_t *f)
{
    bool accepted = (f != NULL) && (f->mode == FEE_READ_WRITE) &&
                    ((f->state == FEE_IDLE) || (f->state == FEE_BUSY_INTERNAL) || (f->state == FEE_BROKEN));
    if (accepted) {
        f->clr_prev     = f->state;
        f->clr_phase    = FEE_CLR_BEGIN;
        f->job          = FEE_JOB_CLEAR;
        f->info.version = 0U;
        f->info.length  = 0U;
        f->result       = FEE_PENDING;
        f->state        = FEE_BUSY;
    }
    return accepted;
}

/* ---- the small accessors ---- */

fee_state_t fee_state(const fee_t *f)
{
    fee_state_t s = FEE_BROKEN;         /* no Fee: nothing to ask of it */
    if (f != NULL) {
        s = f->state;
    }
    return s;
}

fee_result_t fee_result(const fee_t *f)
{
    fee_result_t r = FEE_NONE;
    if (f != NULL) {
        r = f->result;
    }
    return r;
}

fee_info_t fee_info(const fee_t *f)
{
    fee_info_t i = { 0U, 0U };
    if (f != NULL) {
        i = f->info;
    }
    return i;
}

void fee_allow_erase(fee_t *f, bool allowed)
{
    if (f != NULL) {
        f->erase_allowed = allowed;
    }
}

/* @impl ARC-NVM-016 : true while the start has an erase of bank 0 to do, and, once it has ended, as long as the bank
 * that is not active has no good READY or is not blank otherwise. Read-only never has an erase to do; while the start
 * has not looked at the other bank yet, nothing is known and the answer is false. */
bool fee_erase_due(const fee_t *f)
{
    bool due = false;
    if (f != NULL) {
        if (f->state == FEE_STARTING) {
            /* the erase of bank 0 before the first format, or the erase of the target of the copy to a clean bank (ARC-NVM-071) */
            due = phase_is_erase(f->phase) ||
                  ((f->phase == FEE_PH_SWITCH) && ((f->sw_phase == FEE_SW_ERASE_DECIDED_BLANK) ||
                                                   (f->sw_phase == FEE_SW_ERASE_NO) || (f->sw_phase == FEE_SW_ERASE_SECTOR)));
        } else if ((f->mode == FEE_READ_WRITE) && (f->state != FEE_BROKEN) && (f->active_bank >= 0)) {
            due = !f->other_ready;
        } else {
            /* read-only, broken, or no area yet */
        }
    }
    return due;
}
