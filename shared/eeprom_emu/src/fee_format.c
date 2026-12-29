/*
 * fee_format.c — the Fee flash format as pure functions (ADR-0028 D1, D2).
 * See fee_format.h and docs/architecture/nvm.md section 4.1.
 */
#include <stddef.h>

#include "fee_format.h"

#define CRC_POLY_REFLECTED  0xEDB88320U
#define PLACE_MAX           0xFFFFU

/* @impl ARC-NVM-033 : CRC-32 (IEEE 802.3), bitwise, reflected, init and final xor 0xFFFFFFFF */
static uint32_t crc32_step(uint32_t crc, uint8_t byte)
{
    uint32_t c = crc ^ (uint32_t)byte;
    uint32_t bit;
    for (bit = 0U; bit < 8U; bit++) {
        if ((c & 1U) != 0U) {
            c = (c >> 1) ^ CRC_POLY_REFLECTED;
        } else {
            c = c >> 1;
        }
    }
    return c;
}

/* @impl ARC-NVM-033 : the same CRC in pieces, for data that is read in steps of 32 bytes */
uint32_t fee_crc32_update(uint32_t state, const uint8_t *data, uint32_t len)
{
    uint32_t crc = state;
    uint32_t i;
    for (i = 0U; i < len; i++) {
        crc = crc32_step(crc, data[i]);
    }
    return crc;
}

uint32_t fee_crc32(const uint8_t *data, uint32_t len)
{
    return fee_crc32_update(FEE_CRC32_INIT, data, len) ^ FEE_CRC32_INIT;
}

/* @impl ARC-NVM-031 : the data is padded with zeros to full words */
uint32_t fee_padded_length(uint32_t len)
{
    return (len + 3U) & ~(uint32_t)3U;
}

/* CRC-32 of the data followed by zeros up to full words. */
static uint32_t padded_crc(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;
    uint32_t padded = fee_padded_length(len);
    for (i = 0U; i < padded; i++) {
        crc = crc32_step(crc, (i < len) ? data[i] : 0U);
    }
    return crc ^ 0xFFFFFFFFU;
}

/* CRC-32 of `n` words, each taken as 4 little-endian bytes (ARC-NVM-033). */
static uint32_t words_crc(const uint32_t *words, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFU;
    uint32_t i;
    uint32_t b;
    for (i = 0U; i < n; i++) {
        for (b = 0U; b < 4U; b++) {
            crc = crc32_step(crc, (uint8_t)((words[i] >> (8U * b)) & 0xFFU));
        }
    }
    return crc ^ 0xFFFFFFFFU;
}

/* ---- bank header ---- */

/* @impl ARC-NVM-030 : header words 0 to 7 = format, number, size, CRC, and the same again */
bool fee_header_build(uint32_t bank_number, uint32_t bank_size, uint32_t out[FEE_HEADER_CRC_WORDS])
{
    uint32_t i;
    if (out == NULL) {
        return false;
    }
    out[0] = FEE_FORMAT_MAGIC;
    out[1] = bank_number;
    out[2] = bank_size;
    out[3] = words_crc(out, 3U);
    for (i = 0U; i < FEE_HEADER_COPY_WORDS; i++) {
        out[FEE_HEADER_COPY_WORDS + i] = out[i];
    }
    return true;
}

/* @impl ARC-NVM-030 : a copy is good when the format matches and its CRC does */
bool fee_header_copy_valid(const uint32_t copy[FEE_HEADER_COPY_WORDS], fee_header_t *out)
{
    bool ok = false;
    if ((copy != NULL) && (copy[0] == FEE_FORMAT_MAGIC) && (copy[3] == words_crc(copy, 3U))) {
        if (out != NULL) {
            out->bank_number = copy[1];
            out->bank_size   = copy[2];
        }
        ok = true;
    }
    return ok;
}

/* @impl ARC-NVM-030 : the header is usable when either copy is good */
bool fee_header_read(const uint32_t words[FEE_HEADER_CRC_WORDS], fee_header_t *out)
{
    bool ok = false;
    if (words != NULL) {
        ok = fee_header_copy_valid(&words[0], out);
        if (!ok) {
            ok = fee_header_copy_valid(&words[FEE_HEADER_COPY_WORDS], out);
        }
    }
    return ok;
}

/* ---- entry ---- */

static bool kind_is_known(fee_kind_t kind)
{
    return (kind == FEE_KIND_DATA) || (kind == FEE_KIND_LOST) || (kind == FEE_KIND_INVALIDATED);
}

/* @impl ARC-NVM-032 : an entry names the place of its data (word-aligned, in the 16-bit place field) */
/* @impl ARC-NVM-031 : words 0 to 3 of an entry; fails and writes nothing on a bad length or place */
bool fee_entry_build(const fee_entry_t *e, const uint8_t *data, uint32_t out[FEE_ENTRY_HEAD_WORDS])
{
    uint32_t length = 0U;
    uint32_t place  = 0U;
    uint32_t crc    = 0U;
    if ((e == NULL) || (out == NULL) || !kind_is_known(e->kind)) {
        return false;
    }
    if (e->kind == FEE_KIND_DATA) {
        length = e->length;
        place  = e->place;
        if ((data == NULL) || (length == 0U) || (length > FEE_MAX_LENGTH) ||
            ((place & 3U) != 0U) || (place > PLACE_MAX)) {
            return false;
        }
        crc = padded_crc(data, length);
    }
    out[0] = length | ((uint32_t)e->block_id << 16);
    out[1] = place | ((uint32_t)e->version << 16) | ((uint32_t)e->kind << 24);
    out[2] = crc;
    out[3] = words_crc(out, 3U);
    return true;
}

/* @impl ARC-NVM-050 : the head of a copied entry: as fee_entry_build, but the CRC of the data is known (the data is copied in
 * pieces, so it is never whole in RAM). The kinds without data take no CRC. */
bool fee_entry_build_crc(const fee_entry_t *e, uint32_t data_crc, uint32_t out[FEE_ENTRY_HEAD_WORDS])
{
    uint32_t length = 0U;
    uint32_t place  = 0U;
    uint32_t crc    = 0U;
    if ((e == NULL) || (out == NULL) || !kind_is_known(e->kind)) {
        return false;
    }
    if (e->kind == FEE_KIND_DATA) {
        length = e->length;
        place  = e->place;
        if ((length == 0U) || (length > FEE_MAX_LENGTH) || ((place & 3U) != 0U) || (place > PLACE_MAX)) {
            return false;
        }
        crc = data_crc;
    }
    out[0] = length | ((uint32_t)e->block_id << 16);
    out[1] = place | ((uint32_t)e->version << 16) | ((uint32_t)e->kind << 24);
    out[2] = crc;
    out[3] = words_crc(out, 3U);
    return true;
}

/* @impl ARC-NVM-031 : words 0 to 3 are good when their CRC is, and the fields make sense */
bool fee_entry_read(const uint32_t words[FEE_ENTRY_HEAD_WORDS], fee_entry_t *out)
{
    uint32_t kind;
    uint32_t length;
    uint32_t place;
    if ((words == NULL) || (out == NULL) || (words[3] != words_crc(words, 3U))) {
        return false;
    }
    kind   = words[1] >> 24;
    length = words[0] & 0xFFFFU;
    place  = words[1] & 0xFFFFU;
    if (!kind_is_known((fee_kind_t)kind)) {
        return false;
    }
    if (kind == (uint32_t)FEE_KIND_DATA) {
        if ((length == 0U) || (length > FEE_MAX_LENGTH) || ((place & 3U) != 0U)) {
            return false;
        }
    } else if ((length != 0U) || (place != 0U)) {
        return false;
    } else {
        /* no data: nothing more to check */
    }
    out->block_id = (uint16_t)(words[0] >> 16);
    out->version  = (uint8_t)((words[1] >> 16) & 0xFFU);
    out->kind     = (fee_kind_t)kind;
    out->length   = (uint16_t)length;
    out->place    = (uint16_t)place;
    out->data_crc = words[2];
    return true;
}

/* @impl ARC-NVM-031 : VALID = 0xC0DE in the high half, the block ID in the low half */
uint32_t fee_valid_word(uint16_t block_id)
{
    return ((uint32_t)FEE_VALID_HIGH << 16) | (uint32_t)block_id;
}

/* @impl ARC-NVM-031 : the ID in VALID is readable on its own */
bool fee_valid_id(uint32_t word, uint16_t *block_id)
{
    bool ok = ((word >> 16) == FEE_VALID_HIGH);
    if (ok && (block_id != NULL)) {
        *block_id = (uint16_t)(word & 0xFFFFU);
    }
    return ok;
}
