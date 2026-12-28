/*
 * wflash_fake.h — host fake of TRAVEO T2G work flash, for the freshness store
 * (ADR-0024) and the NVM (ADR-0028). Models what their power-loss arguments
 * depend on:
 *
 *   - word states: ERASED, PROGRAMMED, TORN (32-bit program unit, TRM §9)
 *   - no reprogramming a word without erasing its sector (counted as a violation)
 *   - blank_check: 1 only if every word in range is ERASED
 *   - read_checked (the DMA read): fails on an ERASED word (reading erased
 *     work flash raises an ECC error, TRM §9.3.1) and on a TORN word in
 *     TORN_ECC mode; the other modes are below
 *   - a torn word may look blank, complete or broken, and in TORN_UNSTABLE mode
 *     differently after each power_cycle() (ADR-0028 D8, D10)
 *   - read (a CPU read) is never expected: every call is counted
 *   - power loss: after N erase/program steps the next one is interrupted
 *     (its sector or word becomes TORN) and everything after fails until
 *     power_cycle()
 *   - a broken sector: its erase or its programming reports an error with the
 *     power on, and its content stays as it was
 *
 * Test harness — exempt from MISRA.
 */
#ifndef WFLASH_FAKE_H
#define WFLASH_FAKE_H

#include "hal.h"

#define WF_BASE         0x14018000U     /* Node B small-sector region (cyt4bf8cds.h) */
#define WF_SECTOR_SIZE  128U
#define WF_SECTORS      136U            /* two banks of 8 KB, and 1 KB nobody may touch */

typedef enum {
    WF_TORN_ECC     = 0,    /* a torn word fails the checked read (uncorrectable ECC) */
    WF_TORN_GARBAGE = 1,    /* a torn word reads back as wrong bits, no ECC error */
    WF_TORN_BLANK = 2,      /* a torn word looks blank, but can't be programmed */
    WF_TORN_COMPLETE = 3,   /* a torn word looks as if the program step had finished; after a
                             * cut-off erase, as if the erase had not begun */
    WF_TORN_UNSTABLE = 4    /* one of the four above, drawn per word at each start */
} wf_torn_mode_t;

extern const hal_flash_if_t g_wflash_fake;

void     wflash_fake_reset(void);                  /* all erased, powered, no limits */
void     wflash_fake_set_torn_mode(wf_torn_mode_t mode);
void     wflash_fake_set_seed(uint32_t seed);      /* of TORN_UNSTABLE; reset() sets 1 */
void     wflash_fake_fail_after(int steps);        /* steps complete, the next is interrupted */
void     wflash_fake_power_cycle(void);            /* power back, no limit; contents persist */
void     wflash_fake_decay_word(uint32_t addr);    /* a programmed word goes TORN (retention) */
unsigned wflash_fake_steps(void);                  /* erase/program steps attempted */
unsigned wflash_fake_erase_count(uint32_t sector_addr);
unsigned wflash_fake_cpu_reads(void);              /* must stay 0 */
unsigned wflash_fake_reprogram_violations(void);   /* must stay 0 */

/* A sector that is broken for good (kept over a power cycle, cleared by reset). */
void     wflash_fake_break_erase(uint32_t sector_addr, int broken);
void     wflash_fake_break_program(uint32_t sector_addr, int broken);

/* Calls of any kind (erase, write, read, checked read, blank check) since reset. */
unsigned wflash_fake_calls(void);
unsigned wflash_fake_sector_calls(uint32_t sector_addr);
unsigned wflash_fake_out_of_range(void);           /* calls outside the flash; must stay 0 */

#endif /* WFLASH_FAKE_H */
