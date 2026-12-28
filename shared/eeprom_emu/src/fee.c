/*
 * fee.c — Fee: the interface, and the start in read-only mode (ADR-0028 D2, D3, D6, D11).
 * See fee.h and docs/architecture/nvm.md sections 2.2 and 5.3.
 *
 * The start is a small state machine, one flash call per fee_main(): a blank check or a read of
 * at most 32 bytes. For each bank it reads both header copies and the marks ACTIVE and DECIDED,
 * then picks the active bank and walks the entries of that bank. It never erases or programs.
 */
#include <stddef.h>

#include "fee.h"
#include "fee_format.h"

#define FEE_BANK_SIZE_MAX     0x10000U      /* the place of the data has 16 bits */
#define FEE_BANK_NUMBER_MAX   0xFFFFFFFEU   /* bank numbers go from 1 to this (Table 5, ARC-NVM-063) */

#define HDR_COPY_BYTES        16U
#define HDR_COPY_CRC_BYTES    12U           /* format, number and size */
#define HDR_ACTIVE_OFFSET     36U           /* word 9 */
#define HDR_DECIDED_OFFSET    40U           /* word 10 */
#define HDR_BYTES             48U           /* 12 words: the first entry follows */
#define ENTRY_BYTES           24U           /* 6 words */
#define ENTRY_HEAD_BYTES      16U           /* words 0 to 3 */
#define MARK_BYTES            4U

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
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
            f->scan[i].trace        = false;
            f->scan[i].number       = 0U;
        }
        f->entry_count   = 0U;
        f->low_data      = area->bank_size;
        for (i = 0U; i < sizeof f->buf; i++) {
            f->buf[i] = 0U;
        }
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

/* @impl ARC-NVM-060 : a bank is active when its header is valid, ACTIVE or a yes in DECIDED is good, and DECIDED is not no */
static bool bank_is_active(const fee_bank_scan_t *s)
{
    return s->valid && (s->active_mark || s->decided_yes) && (!s->decided_no);
}

/* The walk through the entries ends here: the start is over. */
static void start_done(fee_t *f, fee_state_t state)
{
    f->state = state;
    f->phase = FEE_PH_DONE;
}

/* The next slot of the walk, if one still fits between the entries and the lowest data. */
static void entry_next(fee_t *f)
{
    uint32_t slot_end = HDR_BYTES + ((f->entry_count + 1U) * ENTRY_BYTES);
    if (slot_end > f->low_data) {
        start_done(f, FEE_IDLE);
    } else {
        f->phase = FEE_PH_ENTRY_BLANK;
    }
}

/* @impl ARC-NVM-060 : the active bank with the higher number wins; without one, see ARC-NVM-061 */
/* @impl ARC-NVM-061 : no active bank and a trace of ACTIVE or a yes: BROKEN. A new chip has no trace: IDLE */
/* @impl ARC-NVM-062 : another format in either bank is BROKEN, also when the other bank is active */
static void decide_active_bank(fee_t *f)
{
    const fee_bank_scan_t *s0 = &f->scan[0];
    const fee_bank_scan_t *s1 = &f->scan[1];
    bool a0 = bank_is_active(s0);
    bool a1 = bank_is_active(s1);
    int32_t chosen = -1;
    bool broken = false;

    if (s0->other_format || s1->other_format) {
        broken = true;
    } else if (a0 && a1) {
        if (s0->number > s1->number) {
            chosen = 0;
        } else if (s1->number > s0->number) {
            chosen = 1;
        } else {
            broken = true;              /* the same number twice: they can't be told apart */
        }
    } else if (a0) {
        chosen = 0;
    } else if (a1) {
        chosen = 1;
    } else {
        broken = (s0->trace || s1->trace);
    }

    if (broken) {
        start_done(f, FEE_BROKEN);
    } else if (chosen < 0) {
        start_done(f, FEE_IDLE);        /* a new chip: no data. Read-only never formats (ARC-NVM-072) */
    } else {
        f->active_bank   = chosen;
        f->active_number = f->scan[chosen].number;
        f->entry_count   = 0U;
        f->low_data      = f->area.bank_size;
        entry_next(f);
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
 * entries before it (`low_data`; it starts as the bank size). A kind without data always fits. */
static bool entry_data_fits(uint32_t low_data, const fee_entry_t *e, uint32_t slot)
{
    bool ok = true;
    if (e->kind == FEE_KIND_DATA) {
        uint32_t end = (uint32_t)e->place + fee_padded_length(e->length);
        ok = ((uint32_t)e->place >= (slot + ENTRY_BYTES)) && (end <= low_data);
    }
    return ok;
}

/* @impl ARC-NVM-001 : the walk follows kinds, lengths and places, and means nothing by a block ID */
static void judge_entry(fee_t *f)
{
    uint32_t    words[FEE_ENTRY_HEAD_WORDS];
    fee_entry_t e;
    uint32_t    i;
    uint32_t    slot = HDR_BYTES + (f->entry_count * ENTRY_BYTES);

    for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
        words[i] = le32(&f->buf[4U * i]);
    }
    if (fee_entry_read(words, &e) && entry_data_fits(f->low_data, &e, slot)) {
        if (e.kind == FEE_KIND_DATA) {
            f->low_data = e.place;
        }
    }
    /* a damaged entry is skipped: all entries have the same size, so it hides none after it */
    f->entry_count++;
    entry_next(f);
}

/* @impl ARC-NVM-011 : one flash call of at most 32 bytes per step, a blank check or a read */
/* @impl ARC-NVM-072 : the start decides nothing and programs nothing: the marks count as they read now */
static void start_step(fee_t *f)
{
    fee_bank_scan_t *s = &f->scan[f->scan_bank];
    uint32_t         bank = f->area.bank_addr[f->scan_bank];
    int              r;

    switch (f->phase) {
    case FEE_PH_HEADER_BLANK:
        r = flash_blank(f, bank + (f->scan_copy * HDR_COPY_BYTES), HDR_COPY_BYTES);
        if (r == 0) {
            f->phase = FEE_PH_HEADER_READ;
        } else {
            header_copy_done(f);        /* blank, or an error: this copy gives nothing */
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
        if (r == 0) {
            f->phase = FEE_PH_ACTIVE_READ;
        } else {
            s->trace = s->trace || (r < 0);
            f->phase = FEE_PH_DECIDED_BLANK;
        }
        break;
    case FEE_PH_ACTIVE_READ:
        s->trace = true;                /* not blank: a trace, also if it can't be read */
        if (flash_read(f, bank + HDR_ACTIVE_OFFSET, MARK_BYTES) && (le32(f->buf) == FEE_ACTIVE)) {
            s->active_mark = true;
        }
        f->phase = FEE_PH_DECIDED_BLANK;
        break;
    case FEE_PH_DECIDED_BLANK:
        r = flash_blank(f, bank + HDR_DECIDED_OFFSET, MARK_BYTES);
        if (r == 0) {
            f->phase = FEE_PH_DECIDED_READ;
        } else {
            s->trace = s->trace || (r < 0);
            bank_done(f);
        }
        break;
    case FEE_PH_DECIDED_READ:
        if (flash_read(f, bank + HDR_DECIDED_OFFSET, MARK_BYTES)) {
            uint32_t v = le32(f->buf);
            if (v == FEE_DECIDED_YES) {
                s->decided_yes = true;
                s->trace = true;
            } else if (v == FEE_DECIDED_NO) {
                s->decided_no = true;
            } else {
                s->trace = true;        /* readable, but neither yes nor no */
            }
        } else {
            s->trace = true;            /* not blank and not readable */
        }
        bank_done(f);
        break;
    case FEE_PH_ENTRY_BLANK:
        bank = f->area.bank_addr[f->active_bank] + HDR_BYTES + (f->entry_count * ENTRY_BYTES);
        r = flash_blank(f, bank, ENTRY_BYTES);
        if (r == 1) {
            start_done(f, FEE_IDLE);    /* the first blank entry ends the entries */
        } else if (r == 0) {
            f->phase = FEE_PH_ENTRY_READ;
        } else {
            f->entry_count++;           /* the call failed: skip this slot */
            entry_next(f);
        }
        break;
    case FEE_PH_ENTRY_READ:
        bank = f->area.bank_addr[f->active_bank] + HDR_BYTES + (f->entry_count * ENTRY_BYTES);
        if (flash_read(f, bank, ENTRY_HEAD_BYTES)) {
            judge_entry(f);
        } else {
            f->entry_count++;           /* damaged: skip this slot */
            entry_next(f);
        }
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
    read_slot_next(f);
}

/* Words 0 to 3 are in the step buffer. They count only when their CRC and fields are good and the data
 * lies where ARC-NVM-021 allows; then (and only then) the data lowers the limit for the entries after. */
static void read_judge_head(fee_t *f)
{
    uint32_t words[FEE_ENTRY_HEAD_WORDS];
    uint32_t i;
    uint32_t slot = HDR_BYTES + (f->rd_slot * ENTRY_BYTES);

    for (i = 0U; i < FEE_ENTRY_HEAD_WORDS; i++) {
        words[i] = le32(&f->buf[4U * i]);
    }
    f->cur_head_ok = fee_entry_read(words, &f->cur_entry) && entry_data_fits(f->rd_low, &f->cur_entry, slot);
    if (f->cur_head_ok && (f->cur_entry.kind == FEE_KIND_DATA)) {
        f->rd_low = f->cur_entry.place;
    }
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
            read_finish(f, FEE_LOST);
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
                    read_slot_next(f);              /* the call failed: this slot gives nothing */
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
            f->rd_phase = (flash_blank(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES) == 0) ?
                          FEE_RD_VALID_READ : FEE_RD_DECIDED_BLANK;
            break;
        case FEE_RD_VALID_READ:
            if (flash_read(f, slot + ENTRY_HEAD_BYTES, MARK_BYTES)) {
                f->cur_valid = le32(f->buf);
            }
            f->rd_phase = FEE_RD_DECIDED_BLANK;
            break;
        case FEE_RD_DECIDED_BLANK:
            if (flash_blank(f, slot + ENTRY_HEAD_BYTES + MARK_BYTES, MARK_BYTES) == 0) {
                f->rd_phase = FEE_RD_DECIDED_READ;
            } else {
                read_judge_slot(f);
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

/* @impl ARC-NVM-011 : at most one flash call per call (a blank check or a read of 32 bytes at most), never an erase or program */
/* @impl ARC-NVM-013 : FEE_READ_ONLY never erases or programs: fee_main has no such call in this step */
void fee_main(fee_t *f)
{
    if (f != NULL) {
        if (f->state == FEE_STARTING) {
            start_step(f);
        } else if (f->state == FEE_BUSY) {
            read_step(f);
        } else {
            /* IDLE, or BROKEN: nothing to do */
        }
    }
}

/* ---- the requests ---- */

/* @impl ARC-NVM-010 : one job at a time: a read is accepted only in IDLE (not while starting, not while a job runs, not in BROKEN) */
/* @impl ARC-NVM-012 : the job ends with a result of Table 4; PENDING until then */
/* @impl ARC-NVM-015 : fee_info is cleared here and set only by a read that gave a value (or its length) */
bool fee_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    bool accepted = (f != NULL) && (dst != NULL) && (f->state == FEE_IDLE);
    if (accepted) {
        read_job_reset(f);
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

/* @impl ARC-NVM-013 : a request is refused and changes nothing */
bool fee_write(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t length)
{
    (void)f;
    (void)id;
    (void)version;
    (void)src;
    (void)length;
    return false;
}

/* @impl ARC-NVM-013 : a request is refused and changes nothing */
bool fee_invalidate(fee_t *f, uint16_t id)
{
    (void)f;
    (void)id;
    return false;
}

/* @impl ARC-NVM-013 : a request is refused and changes nothing */
bool fee_clear(fee_t *f)
{
    (void)f;
    return false;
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

bool fee_erase_due(const fee_t *f)
{
    (void)f;
    return false;                       /* read-only never switches banks */
}
