/*
 * fee.h — Fee, the flash EEPROM emulation between NvM and the flash (ADR-0028).
 *
 * The types and functions of docs/architecture/nvm.md section 2.2. In this step the start
 * (section 5.3) and the read job work, and only in FEE_READ_ONLY mode: fee_write, fee_invalidate
 * and fee_clear are refused. Fee reaches the flash only through hal_flash_if_t (ARC-NVM-002) and
 * includes no vendor header.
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
    FEE_READ_WRITE = 1      /* the application (not built yet: starts like FEE_READ_ONLY) */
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
    bool     trace;         /* ACTIVE or DECIDED is not blank, whatever it reads */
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
    FEE_PH_ENTRY_BLANK,         /* the walk through the entries of the active bank */
    FEE_PH_ENTRY_READ,
    FEE_PH_DONE
} fee_phase_t;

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
    uint32_t              low_data;         /* where the lowest data of good entries begins */
    uint8_t               buf[32U];         /* the step buffer: no read is longer */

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
    fee_cand_t            cand;
    fee_entry_t           cand_entry;
    uint32_t              rd_off;           /* bytes of the data passed so far */
    uint32_t              rd_crc;           /* the CRC state over them */
} fee_t;

/* Checks the configuration, touches no flash. On anything but FEE_INIT_OK `f` is not usable. */
fee_init_t   fee_init(fee_t *f, const fee_area_t *area, const hal_flash_if_t *flash, fee_mode_t mode);

/* The requests. Each returns true if accepted, and changes nothing if it is refused.
 *
 * fee_read is accepted in FEE_IDLE with a `dst`: the job runs in fee_main (state FEE_BUSY, result
 * FEE_PENDING) and ends with one of the results of Table 4. `dst` counts only with FEE_OK; it is
 * not written at all for FEE_TOO_SMALL, but it may hold part of the data after FEE_LOST. A `size` of
 * 0 asks for the length of a value without reading it into `dst`.
 * The other three are refused until a later step. */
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
