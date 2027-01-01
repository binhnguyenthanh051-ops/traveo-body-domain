/*
 * fee.h — Fee, the flash EEPROM emulation between NvM and the flash (ADR-0028).
 *
 * The types and functions of docs/architecture/nvm.md section 2.2. In this step the start
 * (section 5.3), the read job, and in FEE_READ_WRITE mode the first format of a new chip, the
 * decisions after a power cut (section 6.2), the save and invalidate jobs (section 5.1) and the
 * bank switch (section 5.2) work. A save that does not fit, or whose data place is not blank,
 * switches to the other bank; erases wait for fee_allow_erase (ARC-NVM-014), and fee_erase_due says
 * whether the other bank is ready (ARC-NVM-016).
 * A step that fails with the power on is tried once more (ARC-NVM-043, 055): a failed step of an entry
 * gives it *no*, and the save goes on in the other bank; a failed step of a switch erases the target and
 * runs the switch once more. Never a third try: then the save ends with FEE_FAILED, or with
 * FEE_ERASE_NEEDED if the second try needs an erase and none is allowed.
 * Where the last entry is not complete, or a decision is not settled (ARC-NVM-071), the start of the writing mode
 * copies everything into a clean bank before it accepts a request: the same switch as in a save, run in the state
 * FEE_STARTING. Word 11 of a bank header, SETTLED, repeats the decision of the bank (ARC-NVM-073).
 * After a switch, and after a start in writing mode that finds the other bank not ready, fee_main erases that
 * bank in advance, one sector a call, while erases are allowed and no
 * job runs, then programs READY and reads it back (ARC-NVM-056); fee_erase_due is true until the read back; the state is FEE_BUSY_INTERNAL meanwhile, and a request in that
 * state is accepted and done before the next step. If a step fails, the next switch erases the bank (ARC-NVM-057).
 * fee_clear (ARC-NVM-064) is the only way out of FEE_BROKEN. Fee reaches the flash only
 * through hal_flash_if_t (ARC-NVM-002) and includes no vendor header.
 *
 * Calling: one task calls fee_main(); the other functions are called from that task too, there is
 * no lock inside. fee_init() touches no flash: the start runs inside fee_main(), in small steps.
 */
#ifndef FEE_H
#define FEE_H

#include <stdbool.h>
#include <stdint.h>

#include "hal.h"
#include "fee_format.h"

typedef enum
{
    FEE_READ_ONLY  = 0,     /* the bootloader: never erases or programs */
    FEE_READ_WRITE = 1      /* the application: formats a new chip, saves and invalidates */
} fee_mode_t;

/* Why fee_init refused. Nothing was read or written in any of these cases. */
typedef enum
{
    FEE_INIT_OK = 0,
    FEE_INIT_NO_FEE,                /* no fee_t */
    FEE_INIT_NO_AREA,
    FEE_INIT_NO_FLASH,
    FEE_INIT_FLASH_INCOMPLETE,      /* erase_sector, write, blank_check or read_checked missing, or no sector size */
    FEE_INIT_BAD_SIZE,              /* 0, not a multiple of the sector size, above 64 KB, or past the address space */
    FEE_INIT_UNALIGNED,             /* a bank does not start on a sector */
    FEE_INIT_OVERLAP                /* the banks share a byte */
} fee_init_t;

typedef enum
{
    FEE_STARTING = 0,
    FEE_IDLE,
    FEE_BUSY,
    FEE_BUSY_INTERNAL,
    FEE_BROKEN
} fee_state_t;

/* Table 4 of the page. */
typedef enum
{
    FEE_NONE = 0,
    FEE_PENDING,
    FEE_OK,
    FEE_NO_DATA,
    FEE_LOST,
    FEE_TOO_SMALL,
    FEE_FAILED,
    FEE_ERASE_NEEDED
} fee_result_t;

/* Version and length found by the last read. */
typedef struct
{
    uint8_t  version;
    uint16_t length;
} fee_info_t;

/* The two banks of an area: same size, whole sectors, at most 64 KB. */
typedef struct
{
    uint32_t bank_addr[2U];
    uint32_t bank_size;     /* bytes */
} fee_area_t;

/* What the start learns about one bank. */
typedef struct
{
    bool     valid;         /* a good header with a number from 1 to 0xFFFFFFFE and this area's bank size */
    bool     other_format;  /* a header copy with a good CRC but another format */
    bool     active_mark;   /* ACTIVE was read and good */
    bool     decided_yes;
    bool     decided_no;
    bool     decided_blank; /* DECIDED is blank: the writing mode may decide it (ARC-NVM-070) */
    bool     decided_bad;   /* DECIDED is not blank, but can't be read */
    bool     settled_yes;   /* SETTLED, word 11: the decision once more (ARC-NVM-073) */
    bool     settled_no;
    bool     settled_blank; /* SETTLED is blank: the writing mode may settle it */
    bool     settled_bad;   /* SETTLED is not blank, but can't be read */
    bool     nonblank;      /* a header word other than READY is not blank (ARC-NVM-073) */
    bool     trace;         /* an entry place has good words 0 to 3 or a good VALID (ARC-NVM-061) */
    uint32_t number;
} fee_bank_scan_t;

typedef enum
{
    FEE_PH_HEADER_BLANK = 0,    /* blank check of one header copy */
    FEE_PH_HEADER_READ,
    FEE_PH_ACTIVE_BLANK,
    FEE_PH_ACTIVE_READ,
    FEE_PH_DECIDED_BLANK,
    FEE_PH_DECIDED_READ,
    FEE_PH_SETTLED_BLANK,
    FEE_PH_SETTLED_READ,
    FEE_PH_ENTRY_BLANK,         /* the walk through the entries of the active bank: a whole entry ... */
    FEE_PH_ENTRY_READ,          /* ... words 0 to 3 ... */
    FEE_PH_ENTRY_VALID_BLANK,   /* ... VALID ... */
    FEE_PH_ENTRY_VALID_READ,
    FEE_PH_ENTRY_DECIDED_BLANK, /* ... and DECIDED */
    FEE_PH_ENTRY_DECIDED_READ,
    FEE_PH_DECIDE,              /* writing mode: yes or no into the DECIDED of the last entry and the headers, SETTLED, each read back */
    FEE_PH_TRACE_BLANK,         /* no active bank: every entry place of both banks, for a trace of data */
    FEE_PH_TRACE_HEAD,
    FEE_PH_TRACE_VALID_BLANK,
    FEE_PH_TRACE_VALID_READ,
    FEE_PH_BANK_BLANK,          /* writing mode, no data: is bank 0 blank? 32 bytes a step */
    FEE_PH_ERASE_DECIDED_BLANK, /* bank 0 is erased: first, is DECIDED blank? */
    FEE_PH_ERASE_NO,            /* the no of DECIDED */
    FEE_PH_ERASE_SETTLED_BLANK, /* is SETTLED blank? */
    FEE_PH_ERASE_NO_SETTLED,    /* the no of SETTLED */
    FEE_PH_ERASE_SECTOR,        /* one sector a step, the one with the header last */
    FEE_PH_FORMAT_WRITE,        /* bank 0 gets number 1: one program call a step ... */
    FEE_PH_FORMAT_VERIFY,       /* ... and its read back */
    FEE_PH_OTHER_READY,         /* writing mode, the end of the start: is the bank that is not active ready? 32 bytes a step */
    FEE_PH_SWITCH,              /* writing mode: the copy to a clean bank (ARC-NVM-071), the steps of fee_sw_phase_t */
    FEE_PH_DONE
} fee_phase_t;

/* The index of IDs (ARC-NVM-053): the newest complete entry of each ID of the active bank. */
#define FEE_INDEX_MAX   64U

/* What the job in FEE_BUSY is. */
typedef enum
{
    FEE_JOB_NONE = 0,
    FEE_JOB_READ,
    FEE_JOB_SAVE,               /* a save, or an invalidation: an entry of another kind */
    FEE_JOB_CLEAR               /* fee_clear: both banks erased, bank 0 formatted (ARC-NVM-064) */
} fee_job_t;

/* The steps of fee_clear (nvm.md 5.3). One flash call each. */
typedef enum
{
    FEE_CLR_BEGIN = 0,          /* is the erase allowed? No flash call */
    FEE_CLR_ERASE,              /* one sector a call: bank 1 first, then bank 0, the sector with the header last */
    FEE_CLR_FORMAT_WRITE,       /* bank 0 gets number 1: one program call a step ... */
    FEE_CLR_FORMAT_VERIFY       /* ... and its read back */
} fee_clr_phase_t;

/* The steps of a save (nvm.md 5.1). */
typedef enum
{
    FEE_WR_PREPARE = 0,         /* where do the entry and the data go, do they fit? No flash call */
    FEE_WR_PLACE_BLANK,         /* is the place of the data blank? */
    FEE_WR_PROGRAM,             /* one program call of the current step ... */
    FEE_WR_VERIFY,              /* ... and its read back */
    FEE_WR_NO,                  /* a step failed before VALID was good: the entry gets no */
    FEE_WR_ENTRY_BLANK,         /* the save ends without a good entry: is its place still blank? (ARC-NVM-043) */
    FEE_WR_SWITCH               /* the entry does not fit, or its place is not blank: the bank switch runs first (5.2) */
} fee_wr_phase_t;

/* The steps of a bank switch (nvm.md 5.2), inside a save job. One flash call each. */
typedef enum
{
    FEE_SW_ERASE_DECIDED_BLANK = 0, /* the target is not ready: is its DECIDED blank? */
    FEE_SW_ERASE_NO,                /* the no, before the erase (as ARC-NVM-067) */
    FEE_SW_ERASE_SECTOR,            /* one sector a step, the one with the header last */
    FEE_SW_PROGRAM,                 /* one program call of the current step (fee_sw_step_t) ... */
    FEE_SW_VERIFY,                  /* ... and its read back */
    FEE_SW_HEAD_BLANK,              /* an entry of the old bank is copied: its words 0 to 3 ... */
    FEE_SW_HEAD_READ,
    FEE_SW_DATA_BLANK,              /* ... its data is read and checked against its CRC (first pass) ... */
    FEE_SW_DATA_READ,
    FEE_SW_COPY_BLANK,              /* ... and read again, 32 bytes a step, to be programmed (second pass) */
    FEE_SW_COPY_READ,
    FEE_SW_NO                       /* a step failed after the target got its header: no into its DECIDED */
} fee_sw_phase_t;

/* What FEE_SW_PROGRAM programs. */
typedef enum
{
    FEE_SWS_READY = 0,              /* the erase is done: READY of the target */
    FEE_SWS_HEADER,                 /* the header, twice */
    FEE_SWS_ENTRY_HEAD,             /* words 0 to 3 of a copied entry */
    FEE_SWS_DATA,                   /* a piece of its data */
    FEE_SWS_VALID,
    FEE_SWS_DECIDED,                /* yes of the entry */
    FEE_SWS_ACTIVE,                 /* every copied entry was read back */
    FEE_SWS_BANK_DECIDED,           /* yes of the bank */
    FEE_SWS_BANK_SETTLED            /* yes of the bank once more, after DECIDED was read back (ARC-NVM-073) */
} fee_sw_step_t;

/* The steps of the erase in advance of the old bank (nvm.md 5.2, ARC-NVM-056). One flash call each, in BUSY_INTERNAL. */
typedef enum
{
    FEE_ADV_SECTOR = 0,             /* one sector a call, the one with the header last */
    FEE_ADV_READY,                  /* the program call of READY */
    FEE_ADV_VERIFY                  /* its blank check and read back, in one call */
} fee_adv_t;

/* Why a scan of the bank that is not active ended. */
typedef enum
{
    FEE_RS_PENDING = 0,
    FEE_RS_READY,                   /* READY is good, and every other word is blank */
    FEE_RS_NOT_READY,
    FEE_RS_ERROR                    /* a blank check failed: nothing is known (ARC-NVM-022) */
} fee_rs_t;

typedef enum
{
    FEE_WS_HEAD = 0,            /* words 0 to 3 */
    FEE_WS_DATA,
    FEE_WS_VALID,
    FEE_WS_DECIDED
} fee_wr_step_t;

/* The steps of a read: the walk through the entries of the active bank, then the data. */
typedef enum
{
    FEE_RD_SLOT_BLANK = 0,      /* blank check of a whole entry */
    FEE_RD_HEAD_READ,           /* words 0 to 3 */
    FEE_RD_VALID_BLANK,         /* word 4 */
    FEE_RD_VALID_READ,
    FEE_RD_DECIDED_BLANK,       /* word 5 */
    FEE_RD_DECIDED_READ,
    FEE_RD_DATA_BLANK,          /* the data of the current value, up to 32 bytes per step */
    FEE_RD_DATA_READ
} fee_rd_phase_t;

/* What the newest complete entry of the ID is, as far as the walk has seen. */
typedef enum
{
    FEE_CAND_NONE = 0,          /* no complete entry of this ID */
    FEE_CAND_DATA,
    FEE_CAND_LOST,
    FEE_CAND_INVALIDATED,
    FEE_CAND_DAMAGED            /* complete, but words 0 to 3 are damaged or impossible */
} fee_cand_t;

/* What the start has to program into the DECIDED of the last entry (ARC-NVM-070). */
typedef enum
{
    FEE_DEC_NONE = 0,           /* nothing: DECIDED is not blank, or there is no entry */
    FEE_DEC_YES,                /* DECIDED is blank and VALID is good */
    FEE_DEC_NO                  /* DECIDED is blank and VALID is not good */
} fee_dec_t;

/* The state of one Fee. Treat it as private; `active_bank` and `active_number` may be read
 * (tests, diagnostics). */
typedef struct
{
    fee_area_t            area;
    const hal_flash_if_t *flash;
    fee_mode_t            mode;
    fee_state_t           state;
    fee_result_t          result;
    fee_info_t            info;
    bool                  erase_allowed;

    int32_t               active_bank;      /* -1 none, else 0 or 1 */
    uint32_t              active_number;

    /* the start */
    fee_phase_t           phase;
    uint8_t               scan_bank;        /* the bank being read, 0 or 1 */
    uint8_t               scan_copy;        /* the header copy being read, 0 or 1 */
    fee_bank_scan_t       scan[2U];
    uint32_t              entry_count;      /* slots of the active bank passed so far */
    uint32_t              low_data;         /* where the lowest data of all good entries begins: new data ends here (ARC-NVM-044) */
    uint32_t              walk_low;         /* the same without the entries with no: the limit for later entries (ARC-NVM-021) */
    bool                  dec_headers;      /* the headers are decided too: the bank is active by ARC-NVM-060 */
    bool                  walk_by_limit;    /* the walk ended because no slot fits any more, not at a blank slot */
    fee_dec_t             last_dec;         /* what the last entry needs */
    bool                  last_limits;      /* the last entry lowered walk_low */
    bool                  last_complete;    /* the last entry is complete (ARC-NVM-034), or there is none */
    bool                  last_unsettled;   /* its DECIDED is not blank, and can't be read or is neither yes nor no (ARC-NVM-071) */
    bool                  last_open;        /* the last entry walked has no yes and no no in DECIDED (blank, unreadable or other) */
    bool                  earlier_open;     /* an entry before the last one was open: not settled (ARC-NVM-071) */
    uint32_t              last_slot;        /* bytes from the start of the bank to the last entry */
    uint8_t               dec_step;         /* 0 the last entry, 1 and 2 the DECIDED of the headers, 3 and 4 their SETTLED */
    bool                  dec_pending;      /* a mark was programmed, its read back is next (dec_cur) */
    uint8_t               dec_cur;          /* the step of that mark */
    bool                  start_unsettled;  /* a decision of this start is not settled: the copy to a clean bank follows (ARC-NVM-071) */
    bool                  sw_pending;       /* the scan of the other bank ends in the copy to a clean bank, not in IDLE */
    bool                  sw_start;         /* the switch that runs is the one of the start, not of a save */
    uint8_t               buf[32U];         /* the step buffer: no read is longer */
    uint8_t               wbuf[32U];        /* what a program call writes; its read back is compared with it */

    /* the first format of a new chip (writing mode) */
    uint32_t              blank_off;        /* bytes of bank 0 found blank so far */
    uint32_t              er_index;         /* sectors erased so far */
    uint8_t               fmt_step;         /* 0 header, 1 READY, 2 ACTIVE, 3 DECIDED yes */
    bool                  fmt_retry;        /* a failed format was already followed by one erase */

    /* the read back of one program call */
    uint32_t              vf_addr;
    uint32_t              vf_len;
    bool                  vf_read;          /* the blank check is done, the read is next */

    /* the jobs */
    fee_job_t             job;

    /* the read job */
    uint16_t              rd_id;
    uint8_t              *rd_dst;
    uint16_t              rd_size;
    fee_rd_phase_t        rd_phase;
    uint32_t              rd_slot;          /* index of the entry being looked at */
    uint32_t              rd_low;           /* where the lowest data of good entries before it begins */
    bool                  cur_head_ok;      /* words 0 to 3 of this entry are good and possible */
    fee_entry_t           cur_entry;
    uint32_t              cur_valid;        /* word 4 as read, FEE_BLANK if blank or unreadable */
    uint32_t              cur_decided;      /* word 5 as read, FEE_BLANK if blank or unreadable */
    bool                  cur_dec_blank;    /* word 5 is blank (the start only) */
    bool                  cur_dec_bad;      /* word 5 is not blank, but can't be read (the start only) */
    fee_cand_t            cand;
    fee_entry_t           cand_entry;
    uint32_t              rd_off;           /* bytes of the data passed so far */
    uint32_t              rd_crc;           /* the CRC state over them */

    /* the save job */
    uint16_t              wr_id;
    uint8_t               wr_version;
    fee_kind_t            wr_kind;
    const uint8_t        *wr_src;
    uint16_t              wr_length;
    fee_wr_phase_t        wr_phase;
    fee_wr_step_t         wr_step;
    uint32_t              wr_slot;          /* bytes from the start of the bank to the entry */
    uint32_t              wr_place;         /* ... to the data */
    uint32_t              wr_off;           /* bytes of the data programmed so far */
    uint32_t              wr_head[FEE_ENTRY_HEAD_WORDS];
    bool                  wr_issued;        /* a program call of this entry was made: its place is used up */
    bool                  wr_switched;      /* the bank was switched for this save (to make room): it does not switch twice for that */
    uint8_t               wr_tries;         /* 1 the first try of the entry, 2 the second one after a failed step (ARC-NVM-043) */
    fee_result_t          wr_result;        /* what the save ends with, while the place of its entry is checked (FEE_WR_ENTRY_BLANK) */
    bool                  wr_must_switch;   /* the place after the last entry is not known to be blank: the next save switches first (ARC-NVM-022) */

    /* fee_clear (ARC-NVM-064) */
    fee_clr_phase_t       clr_phase;
    fee_state_t           clr_prev;         /* the state before the request: IDLE, BUSY_INTERNAL or BROKEN */
    uint8_t               clr_bank;         /* the bank being erased, 1 then 0 */
    uint32_t              clr_index;        /* sectors of it erased so far */
    uint8_t               clr_step;         /* 0 header, 1 READY, 2 ACTIVE, 3 DECIDED yes, 4 SETTLED yes */

    /* the index of IDs of the active bank (ARC-NVM-053): the newest complete entry of each ID, in the order
     * the IDs were first seen. About 0.5 KB. Without room for one more ID, ix_over stops every switch. */
    uint16_t              ix_id[FEE_INDEX_MAX];
    uint16_t              ix_slot[FEE_INDEX_MAX];   /* index of that entry in the active bank */
    uint16_t              ix_len[FEE_INDEX_MAX];    /* bytes of its data with the padding, 0 without data */
    uint8_t               ix_kind[FEE_INDEX_MAX];   /* fee_cand_t: DATA, LOST, INVALIDATED or DAMAGED */
    bool                  ix_conv[FEE_INDEX_MAX];   /* during a switch: copied as lost, though the old bank has data */
    uint8_t               ix_count;
    bool                  ix_over;

    /* the bank that is not active (ARC-NVM-016, 054) */
    bool                  other_ready;      /* READY is good, and every other word is blank: no erase before a switch */
    uint32_t              rs_off;           /* bytes of the scan so far */
    bool                  rs_read;          /* the blank check of READY is done, its read is next */

    /* the erase in advance of the old bank after a switch (ARC-NVM-056, 057) */
    bool                  adv_pending;      /* a switch ended, and the old bank is not erased and ready yet */
    fee_adv_t             adv_step;
    uint32_t              adv_index;        /* sectors erased so far */

    /* the bank switch, inside a save job */
    fee_sw_phase_t        sw_phase;
    fee_sw_step_t         sw_step;
    uint8_t               sw_target;        /* the bank that becomes active, 0 or 1 */
    bool                  sw_touched;       /* the target got its header: a failed switch marks it no */
    uint8_t               sw_tries;         /* 1 the first try of the switch, 2 after a failed step: erased once more (ARC-NVM-055) */
    uint32_t              sw_i;             /* index position of the entry being copied */
    uint32_t              sw_slots;         /* entries written to the target so far */
    uint32_t              sw_low;           /* where the lowest data of the target begins */
    uint32_t              sw_er_index;      /* sectors of the target erased so far */
    fee_entry_t           sw_entry;         /* the entry being copied, as it goes into the target */
    uint32_t              sw_src_place;     /* where its data is in the old bank */
    uint32_t              sw_src_crc;       /* CRC of its data, as the old bank holds it */
    uint32_t              sw_head[FEE_ENTRY_HEAD_WORDS];
    uint32_t              sw_off;           /* bytes of its data passed so far */
    uint32_t              sw_crc;           /* the CRC state over them */
} fee_t;

/* Checks the configuration, touches no flash. On anything but FEE_INIT_OK `f` is not usable. */
fee_init_t   fee_init(fee_t *f, const fee_area_t *area, const hal_flash_if_t *flash, fee_mode_t mode);

/* The requests. Each returns true if accepted, and changes nothing if it is refused.
 *
 * fee_read is accepted in FEE_IDLE with a `dst`: the job runs in fee_main (state FEE_BUSY, result
 * FEE_PENDING) and ends with one of the results of Table 4. `dst` counts only with FEE_OK; it is
 * not written at all for FEE_TOO_SMALL, but it may hold part of the data after FEE_LOST. A `size` of
 * 0 asks for the length of a value without reading it into `dst`.
 *
 * fee_write and fee_invalidate are accepted in FEE_READ_WRITE mode in FEE_IDLE, with 1 to 2048 bytes
 * and a `src` (fee_write). The result is FEE_OK only after the value is durable, or FEE_FAILED: the old
 * value is still the answer.
 *
 * fee_clear is accepted in FEE_READ_WRITE mode in FEE_IDLE and FEE_BROKEN (and FEE_BUSY_INTERNAL, the erase
 * in advance, which it cancels). It is a job: it erases both banks, formats bank 0 with number 1, and ends with
 * FEE_OK (state FEE_IDLE, every ID gives FEE_NO_DATA). Without the permission to erase it ends with
 * FEE_ERASE_NEEDED at once, changes nothing and leaves the state as it was. If the permission is taken away
 * between two sectors, or a flash call fails (FEE_FAILED), the area is half erased: the state is FEE_BROKEN,
 * and fee_clear may be called again. Fee never calls it by itself (ARC-NVM-065). */
bool         fee_read(fee_t *f, uint16_t id, uint8_t *dst, uint16_t size);
bool         fee_write(fee_t *f, uint16_t id, uint8_t version, const uint8_t *src, uint16_t length);
bool         fee_invalidate(fee_t *f, uint16_t id);
bool         fee_clear(fee_t *f);              /* erases everything: workshop or factory only */

void         fee_main(fee_t *f);               /* at most 8 reads and blank checks of 32 bytes, or one erase or program */
fee_state_t  fee_state(const fee_t *f);
fee_result_t fee_result(const fee_t *f);
fee_info_t   fee_info(const fee_t *f);
void         fee_allow_erase(fee_t *f, bool allowed);
bool         fee_erase_due(const fee_t *f);    /* the other bank is not ready yet */

#endif /* FEE_H */
