/*
 * fee_format.h — the Fee flash format: bank header and entry as words (ADR-0028 D1, D2).
 *
 * Pure functions, no flash access. They turn a bank header or an entry into the
 * words of docs/architecture/nvm.md (Tables 5 and 6, section 4.1) and back. Values
 * are 32-bit words; the flash stores them little-endian (ARC-NVM-033).
 *
 * Hardware-independent (ADR rule 1): no vendor header, no stdio.
 */
#ifndef FEE_FORMAT_H
#define FEE_FORMAT_H

#include <stdbool.h>
#include <stdint.h>

/* Marks (Table 5, Table 6). BLANK is what erased flash reads. */
#define FEE_BLANK         0xFFFFFFFFU
#define FEE_FORMAT_MAGIC  0x46454531U
#define FEE_READY         0x52454459U
#define FEE_ACTIVE        0xAC71AC71U
#define FEE_DECIDED_YES   0x5E771ED0U
#define FEE_DECIDED_NO    0xABA2D02EU
#define FEE_VALID_HIGH    0xC0DEU

/* The longest data of one entry, in bytes. */
#define FEE_MAX_LENGTH    2048U

/* Words 0 to 7 of the bank header (two copies of four words) and words 0 to 3 of an entry. */
#define FEE_HEADER_COPY_WORDS  4U
#define FEE_HEADER_CRC_WORDS   (2U * FEE_HEADER_COPY_WORDS)
#define FEE_ENTRY_HEAD_WORDS   4U

typedef enum
{
    FEE_KIND_DATA        = 1,
    FEE_KIND_LOST        = 2,
    FEE_KIND_INVALIDATED = 3
} fee_kind_t;

typedef struct
{
    uint32_t bank_number;
    uint32_t bank_size;     /* bytes */
} fee_header_t;

/* Words 0 to 3 of an entry as values.
 *   length, place : only kind DATA has them (1..FEE_MAX_LENGTH; a multiple of 4 from
 *                   the start of the bank). For LOST and INVALIDATED they are ignored
 *                   when building and 0 when read.
 *   data_crc      : read only; CRC-32 of the data with its padding, 0 without data. */
typedef struct
{
    uint16_t   block_id;
    uint8_t    version;
    fee_kind_t kind;
    uint16_t   length;
    uint16_t   place;
    uint32_t   data_crc;
} fee_entry_t;

/* CRC-32 (IEEE 802.3, as zlib), ARC-NVM-033. Empty input gives 0. */
uint32_t fee_crc32(const uint8_t *data, uint32_t len);

/* The same CRC in pieces: start with FEE_CRC32_INIT, feed the pieces in order, and xor the last
 * state with FEE_CRC32_INIT to get the CRC. */
#define FEE_CRC32_INIT    0xFFFFFFFFU
uint32_t fee_crc32_update(uint32_t state, const uint8_t *data, uint32_t len);

/* Length rounded up to full words. */
uint32_t fee_padded_length(uint32_t len);

/* Words 0 to 7 of the bank header. false (and nothing written) if `out` is NULL. */
bool fee_header_build(uint32_t bank_number, uint32_t bank_size, uint32_t out[FEE_HEADER_CRC_WORDS]);

/* One copy (4 words): true if it is a good header, then *out holds its values. */
bool fee_header_copy_valid(const uint32_t copy[FEE_HEADER_COPY_WORDS], fee_header_t *out);

/* Words 0 to 7: true if either copy is good (the first one is preferred). */
bool fee_header_read(const uint32_t words[FEE_HEADER_CRC_WORDS], fee_header_t *out);

/* Words 0 to 3 of an entry. `data` (e->length bytes) is needed for kind DATA only.
 * false, and nothing written, for: NULL, an unknown kind, a length of 0 or above
 * FEE_MAX_LENGTH (DATA), a place that is not a multiple of 4 or above 0xFFFF (DATA). */
bool fee_entry_build(const fee_entry_t *e, const uint8_t *data, uint32_t out[FEE_ENTRY_HEAD_WORDS]);

/* The same words, for an entry whose data is copied in pieces: `data_crc` is the CRC of the data with its padding
 * (as read from the entry it is copied from). It is ignored for the kinds without data. The same rules as
 * fee_entry_build otherwise. */
bool fee_entry_build_crc(const fee_entry_t *e, uint32_t data_crc, uint32_t out[FEE_ENTRY_HEAD_WORDS]);

/* Words 0 to 3 of an entry: true if their CRC and fields are good. */
bool fee_entry_read(const uint32_t words[FEE_ENTRY_HEAD_WORDS], fee_entry_t *out);

/* The VALID word of a block, and its ID. The ID can be read without words 0 to 3. */
uint32_t fee_valid_word(uint16_t block_id);
bool fee_valid_id(uint32_t word, uint16_t *block_id);

#endif /* FEE_FORMAT_H */
