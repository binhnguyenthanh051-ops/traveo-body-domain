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

/* A good entry (words 0 to 3), the data of which lies inside the bank where nobody else's data is. */
static bool entry_data_fits(const fee_t *f, const fee_entry_t *e, uint32_t slot)
{
    bool ok = true;
    if (e->kind == FEE_KIND_DATA) {
        uint32_t end = (uint32_t)e->place + fee_padded_length(e->length);
        ok = ((uint32_t)e->place >= (slot + ENTRY_BYTES)) && (end <= f->low_data);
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
    if (fee_entry_read(words, &e) && entry_data_fits(f, &e, slot)) {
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

/* @impl ARC-NVM-011 : at most one flash call per call (a blank check or a read of 32 bytes at most), never an erase or program */
/* @impl ARC-NVM-013 : FEE_READ_ONLY never erases or programs: fee_main has no such call in this step */
void fee_main(fee_t *f)
{
    if ((f != NULL) && (f->state == FEE_STARTING)) {
        start_step(f);
    }
}

/* ---- the requests: all refused in this step (a request during the start, or in BROKEN, always is) ---- */

/* @impl ARC-NVM-013 : a request is refused and changes nothing */
bool fee_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size)
{
    (void)f;
    (void)id;
    (void)dst;
    (void)size;
    return false;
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
