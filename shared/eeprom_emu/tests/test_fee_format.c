/*
 * test_fee_format.c — host tests for the Fee flash format (docs/architecture/nvm.md 4.1).
 *
 * The expected bytes are those of the worked example on the page, written out here
 * as bytes (not computed with the code under test). A second test file in
 * host_tools/tests/test_nvm_example.py checks that the page itself is right.
 */
#include <stdint.h>
#include <string.h>

#include "unity.h"
#include "fee_format.h"

/* The example: bank number 7, 8 KB. */
static const uint8_t EX_HEADER[48] = {
    0x31U, 0x45U, 0x45U, 0x46U, 0x07U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x20U, 0x00U, 0x00U, 0x39U, 0xF0U, 0xD5U, 0xB4U,
    0x31U, 0x45U, 0x45U, 0x46U, 0x07U, 0x00U, 0x00U, 0x00U,
    0x00U, 0x20U, 0x00U, 0x00U, 0x39U, 0xF0U, 0xD5U, 0xB4U,
    0x59U, 0x44U, 0x45U, 0x52U, 0x71U, 0xACU, 0x71U, 0xACU,
    0xD0U, 0x1EU, 0x77U, 0x5EU, 0xD0U, 0x1EU, 0x77U, 0x5EU     /* word 10 DECIDED yes, word 11 SETTLED yes */
};

/* Block 3, version 2, five bytes 01..05, place 0x1FF8. Words 0..3, then VALID, DECIDED. */
static const uint8_t EX_ENTRY_DATA[24] = {
    0x05U, 0x00U, 0x03U, 0x00U, 0xF8U, 0x1FU, 0x02U, 0x01U,
    0x82U, 0xEAU, 0xDDU, 0x7AU, 0xA9U, 0x69U, 0x92U, 0xA2U,
    0x03U, 0x00U, 0xDEU, 0xC0U, 0xD0U, 0x1EU, 0x77U, 0x5EU
};

/* Block 4, version 1, lost. */
static const uint8_t EX_ENTRY_LOST[24] = {
    0x00U, 0x00U, 0x04U, 0x00U, 0x00U, 0x00U, 0x01U, 0x02U,
    0x00U, 0x00U, 0x00U, 0x00U, 0xD0U, 0xE6U, 0xA2U, 0xC3U,
    0x04U, 0x00U, 0xDEU, 0xC0U, 0xD0U, 0x1EU, 0x77U, 0x5EU
};

static const uint8_t EX_DATA[5] = { 1U, 2U, 3U, 4U, 5U };

/* Little-endian word n of a byte array. */
static uint32_t le_word(const uint8_t *bytes, uint32_t n)
{
    const uint8_t *p = &bytes[n * 4U];
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void setUp(void) {}
void tearDown(void) {}

/* ---- ARC-NVM-033: CRC-32 (IEEE 802.3) ---- */

/* @test ARC-NVM-033 : CRC-32 of "123456789" is the standard check value 0xCBF43926 */
void test_crc32_check_value(void)
{
    const uint8_t text[9] = { '1', '2', '3', '4', '5', '6', '7', '8', '9' };
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926U, fee_crc32(text, 9U));
    TEST_ASSERT_EQUAL_HEX32(0U, fee_crc32(text, 0U));
}

/* ---- ARC-NVM-030: the bank header ---- */

/* @test ARC-NVM-030 : the header for bank 7, 8 KB is the bytes of the example */
/* @test ARC-NVM-033 : words are little-endian, CRC is CRC-32 */
void test_header_is_the_example(void)
{
    uint32_t w[8];
    uint32_t i;
    TEST_ASSERT_TRUE(fee_header_build(7U, 0x2000U, w));
    for (i = 0U; i < 8U; i++) {
        TEST_ASSERT_EQUAL_HEX32(le_word(EX_HEADER, i), w[i]);
    }
}

/* @test ARC-NVM-030 : the marks READY, ACTIVE, DECIDED yes/no and blank are the example's */
void test_header_marks(void)
{
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_HEADER, 8U), FEE_READY);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_HEADER, 9U), FEE_ACTIVE);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_HEADER, 10U), FEE_DECIDED_YES);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_HEADER, 11U), FEE_DECIDED_YES);     /* SETTLED repeats the decision of word 10 */
    TEST_ASSERT_EQUAL_HEX32(0xABA2D02EU, FEE_DECIDED_NO);
    TEST_ASSERT_EQUAL_HEX32(0xFFFFFFFFU, FEE_BLANK);
}

/* @test ARC-NVM-030 : reading back a built header gives the same values */
void test_header_round_trip(void)
{
    uint32_t w[8];
    fee_header_t h;
    TEST_ASSERT_TRUE(fee_header_build(0x01020304U, 0x2000U, w));
    TEST_ASSERT_TRUE(fee_header_read(w, &h));
    TEST_ASSERT_EQUAL_UINT32(0x01020304U, h.bank_number);
    TEST_ASSERT_EQUAL_UINT32(0x2000U, h.bank_size);
}

/* @test ARC-NVM-030 : flipping any single bit of either copy makes that copy invalid */
void test_header_single_bit_flip(void)
{
    uint32_t w[8];
    uint32_t copy;
    uint32_t bit;
    fee_header_t h;
    TEST_ASSERT_TRUE(fee_header_build(7U, 0x2000U, w));
    for (copy = 0U; copy < 2U; copy++) {
        for (bit = 0U; bit < 128U; bit++) {
            uint32_t bad[8];
            (void)memcpy(bad, w, sizeof(bad));
            bad[(copy * 4U) + (bit / 32U)] ^= (uint32_t)1U << (bit % 32U);
            TEST_ASSERT_FALSE(fee_header_copy_valid(&bad[copy * 4U], &h));
            TEST_ASSERT_TRUE(fee_header_copy_valid(&bad[(1U - copy) * 4U], &h));
        }
    }
}

/* @test ARC-NVM-030 : a header is usable when either copy is valid, and not when both are bad */
void test_header_usable_with_either_copy(void)
{
    uint32_t w[8];
    uint32_t bad[8];
    fee_header_t h;
    TEST_ASSERT_TRUE(fee_header_build(7U, 0x2000U, w));

    (void)memcpy(bad, w, sizeof(bad));
    bad[1] ^= 1U;                                   /* first copy bad */
    TEST_ASSERT_TRUE(fee_header_read(bad, &h));
    TEST_ASSERT_EQUAL_UINT32(7U, h.bank_number);
    TEST_ASSERT_EQUAL_UINT32(0x2000U, h.bank_size);

    (void)memcpy(bad, w, sizeof(bad));
    bad[6] ^= 0x80000000U;                          /* second copy bad */
    TEST_ASSERT_TRUE(fee_header_read(bad, &h));
    TEST_ASSERT_EQUAL_UINT32(7U, h.bank_number);

    bad[1] ^= 1U;                                   /* both bad */
    TEST_ASSERT_FALSE(fee_header_read(bad, &h));
}

/* @test ARC-NVM-030 : a blank or foreign bank is not a header */
void test_header_blank_is_invalid(void)
{
    uint32_t blank[8];
    fee_header_t h;
    (void)memset(blank, 0xFF, sizeof(blank));
    TEST_ASSERT_FALSE(fee_header_read(blank, &h));
}

/* ---- ARC-NVM-031: the entry ---- */

/* @test ARC-NVM-031 : an entry with data is the bytes of the example */
/* @test ARC-NVM-033 : words are little-endian, CRC is CRC-32 */
void test_entry_with_data_is_the_example(void)
{
    uint32_t w[4];
    uint32_t i;
    fee_entry_t e;
    e.block_id = 3U;
    e.version  = 2U;
    e.kind     = FEE_KIND_DATA;
    e.length   = 5U;
    e.place    = 0x1FF8U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, w));
    for (i = 0U; i < 4U; i++) {
        TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_DATA, i), w[i]);
    }
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_DATA, 4U), fee_valid_word(3U));
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_DATA, 5U), FEE_DECIDED_YES);
}

/* @test ARC-NVM-031 : an entry of a lost value has no data, no place, CRC 0 */
void test_entry_lost_is_the_example(void)
{
    uint32_t w[4];
    uint32_t i;
    fee_entry_t e;
    e.block_id = 4U;
    e.version  = 1U;
    e.kind     = FEE_KIND_LOST;
    e.length   = 0U;
    e.place    = 0U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, NULL, w));
    for (i = 0U; i < 4U; i++) {
        TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_LOST, i), w[i]);
    }
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_LOST, 4U), fee_valid_word(4U));
}

/* @test ARC-NVM-031 : the data is padded with zeros to full words, and the CRC covers the padding */
void test_padded_length(void)
{
    TEST_ASSERT_EQUAL_UINT32(4U, fee_padded_length(1U));
    TEST_ASSERT_EQUAL_UINT32(4U, fee_padded_length(3U));
    TEST_ASSERT_EQUAL_UINT32(4U, fee_padded_length(4U));
    TEST_ASSERT_EQUAL_UINT32(8U, fee_padded_length(5U));
    TEST_ASSERT_EQUAL_UINT32(2048U, fee_padded_length(2048U));
    /* the example data with its padding, from the page: 01 02 03 04 05 00 00 00 */
    {
        const uint8_t padded[8] = { 1U, 2U, 3U, 4U, 5U, 0U, 0U, 0U };
        uint32_t w[4];
        fee_entry_t e;
        e.block_id = 3U; e.version = 2U; e.kind = FEE_KIND_DATA; e.length = 5U; e.place = 0x1FF8U;
        TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, w));
        TEST_ASSERT_EQUAL_HEX32(fee_crc32(padded, 8U), w[2]);
    }
}

/* @test ARC-NVM-031 : reading back a built entry gives the same values, for the lengths and kinds */
void test_entry_round_trip(void)
{
    static const uint16_t lengths[5] = { 1U, 3U, 4U, 5U, 2048U };
    static uint8_t data[2048];
    uint32_t i;
    uint32_t k;
    for (i = 0U; i < 2048U; i++) {
        data[i] = (uint8_t)(i * 7U + 1U);
    }
    for (i = 0U; i < 5U; i++) {
        for (k = 1U; k <= 3U; k++) {
            fee_entry_t in;
            fee_entry_t out;
            uint32_t w[4];
            in.block_id = 0xBEEFU;
            in.version  = 0xA5U;
            in.kind     = (fee_kind_t)k;
            in.length   = lengths[i];
            in.place    = 0x1000U;
            TEST_ASSERT_TRUE(fee_entry_build(&in, data, w));
            TEST_ASSERT_TRUE(fee_entry_read(w, &out));
            TEST_ASSERT_EQUAL_UINT16(0xBEEFU, out.block_id);
            TEST_ASSERT_EQUAL_UINT8(0xA5U, out.version);
            TEST_ASSERT_EQUAL_UINT32(k, (uint32_t)out.kind);
            if (k == 1U) {
                TEST_ASSERT_EQUAL_UINT16(lengths[i], out.length);
                TEST_ASSERT_EQUAL_UINT16(0x1000U, out.place);
                TEST_ASSERT_EQUAL_HEX32(w[2], out.data_crc);
            } else {
                TEST_ASSERT_EQUAL_UINT16(0U, out.length);
                TEST_ASSERT_EQUAL_UINT16(0U, out.place);
                TEST_ASSERT_EQUAL_HEX32(0U, out.data_crc);
            }
        }
    }
}

/* @test ARC-NVM-031 : the data CRC read back is that of the padded data */
void test_entry_read_gives_data_crc(void)
{
    uint32_t w[4];
    fee_entry_t e;
    fee_entry_t out;
    e.block_id = 3U; e.version = 2U; e.kind = FEE_KIND_DATA; e.length = 5U; e.place = 0x1FF8U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, w));
    TEST_ASSERT_TRUE(fee_entry_read(w, &out));
    TEST_ASSERT_EQUAL_HEX32(0x7ADDEA82U, out.data_crc);
}

/* @test ARC-NVM-031 : flipping any single bit of words 0 to 3 makes the entry invalid */
void test_entry_single_bit_flip(void)
{
    uint32_t w[4];
    uint32_t bit;
    uint32_t kind;
    fee_entry_t e;
    fee_entry_t out;
    for (kind = 1U; kind <= 3U; kind++) {
        e.block_id = 3U; e.version = 2U; e.kind = (fee_kind_t)kind; e.length = 5U; e.place = 0x1FF8U;
        TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, w));
        for (bit = 0U; bit < 128U; bit++) {
            uint32_t bad[4];
            (void)memcpy(bad, w, sizeof(bad));
            bad[bit / 32U] ^= (uint32_t)1U << (bit % 32U);
            TEST_ASSERT_FALSE(fee_entry_read(bad, &out));
        }
    }
}

/* @test ARC-NVM-031 : a blank entry is not valid */
void test_entry_blank_is_invalid(void)
{
    const uint32_t blank[4] = { 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU, 0xFFFFFFFFU };
    fee_entry_t out;
    TEST_ASSERT_FALSE(fee_entry_read(blank, &out));
}

/* @test ARC-NVM-031 : the ID in VALID can be read when words 0 to 3 are invalid */
void test_valid_id_without_the_head(void)
{
    uint32_t w[4];
    fee_entry_t e;
    fee_entry_t out;
    uint16_t id = 0U;
    e.block_id = 3U; e.version = 2U; e.kind = FEE_KIND_DATA; e.length = 5U; e.place = 0x1FF8U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, w));
    w[0] ^= 0x100U;                                  /* the head is damaged */
    TEST_ASSERT_FALSE(fee_entry_read(w, &out));
    TEST_ASSERT_TRUE(fee_valid_id(le_word(EX_ENTRY_DATA, 4U), &id));
    TEST_ASSERT_EQUAL_UINT16(3U, id);
}

/* @test ARC-NVM-031 : VALID is 0xC0DE in the high half and the ID in the low half; blank is not VALID */
void test_valid_word(void)
{
    uint16_t id = 0U;
    TEST_ASSERT_EQUAL_HEX32(0xC0DE0003U, fee_valid_word(3U));
    TEST_ASSERT_EQUAL_HEX32(0xC0DEFFFFU, fee_valid_word(0xFFFFU));
    TEST_ASSERT_FALSE(fee_valid_id(0xFFFFFFFFU, &id));
    TEST_ASSERT_FALSE(fee_valid_id(0xC0DF0003U, &id));
    TEST_ASSERT_TRUE(fee_valid_id(0xC0DE1234U, &id));
    TEST_ASSERT_EQUAL_UINT16(0x1234U, id);
}

/* ---- building fails, and writes nothing ---- */

static uint32_t build_with(uint16_t length, uint16_t place, fee_kind_t kind, const uint8_t *data)
{
    uint32_t w[4] = { 0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U };
    fee_entry_t e;
    e.block_id = 1U; e.version = 1U; e.kind = kind; e.length = length; e.place = place;
    if (fee_entry_build(&e, data, w)) {
        return 1U;
    }
    TEST_ASSERT_EQUAL_HEX32(0x11111111U, w[0]);
    TEST_ASSERT_EQUAL_HEX32(0x22222222U, w[1]);
    TEST_ASSERT_EQUAL_HEX32(0x33333333U, w[2]);
    TEST_ASSERT_EQUAL_HEX32(0x44444444U, w[3]);
    return 0U;
}

/* @test ARC-NVM-031 : building fails and writes nothing for a length of 0 or above 2048 */
void test_build_rejects_bad_length(void)
{
    static uint8_t data[4096];
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(0U, 0x1000U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(2049U, 0x1000U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(0xFFFFU, 0x1000U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(1U, build_with(2048U, 0x1000U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(1U, build_with(1U, 0x1000U, FEE_KIND_DATA, data));
}

/* @test ARC-NVM-032 : the place of the data is a multiple of 4 and fits the 16-bit field */
/* @test ARC-NVM-031 : building fails and writes nothing for a place that is not a multiple of 4 */
void test_build_rejects_bad_place(void)
{
    static uint8_t data[8];
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(4U, 0x1001U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(4U, 0x1002U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(4U, 0x1003U, FEE_KIND_DATA, data));
    TEST_ASSERT_EQUAL_UINT32(1U, build_with(4U, 0x1004U, FEE_KIND_DATA, data));
}

/* @test ARC-NVM-031 : building fails and writes nothing for a missing data pointer, a missing output, a bad kind */
void test_build_rejects_bad_arguments(void)
{
    uint32_t w[4] = { 0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U };
    fee_entry_t e;
    e.block_id = 1U; e.version = 1U; e.kind = FEE_KIND_DATA; e.length = 4U; e.place = 0x1000U;
    TEST_ASSERT_EQUAL_UINT32(0U, build_with(4U, 0x1000U, FEE_KIND_DATA, NULL));
    TEST_ASSERT_FALSE(fee_entry_build(&e, EX_DATA, NULL));
    TEST_ASSERT_FALSE(fee_entry_build(NULL, EX_DATA, w));
    e.kind = (fee_kind_t)0;
    TEST_ASSERT_FALSE(fee_entry_build(&e, EX_DATA, w));
    e.kind = (fee_kind_t)4;
    TEST_ASSERT_FALSE(fee_entry_build(&e, EX_DATA, w));
    TEST_ASSERT_EQUAL_HEX32(0x11111111U, w[0]);
    TEST_ASSERT_EQUAL_HEX32(0x44444444U, w[3]);
    TEST_ASSERT_FALSE(fee_header_build(7U, 0x2000U, NULL));
}

/* @test ARC-NVM-050 : an entry built from the CRC of its data has the same words as one built from the data */
/* @test ARC-NVM-050 : and the same rules: a bad length, place or kind builds nothing; a kind without data ignores the CRC */
void test_build_with_a_known_crc_gives_the_same_words(void)
{
    uint32_t a[4];
    uint32_t b[4] = { 0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U };
    fee_entry_t e;
    e.block_id = 3U; e.version = 2U; e.kind = FEE_KIND_DATA; e.length = 5U; e.place = 0x1FF8U; e.data_crc = 0U;
    TEST_ASSERT_TRUE(fee_entry_build(&e, EX_DATA, a));
    TEST_ASSERT_TRUE(fee_entry_build_crc(&e, a[2], b));
    TEST_ASSERT_EQUAL_HEX32_ARRAY(a, b, 4U);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_DATA, 2U), b[2]);          /* the example of the page */
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_DATA, 3U), b[3]);
    e.kind = FEE_KIND_LOST; e.length = 0U; e.place = 0U; e.block_id = 4U; e.version = 1U;
    TEST_ASSERT_TRUE(fee_entry_build_crc(&e, 0x12345678U, b));          /* no data: the CRC is ignored */
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_LOST, 0U), b[0]);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_LOST, 1U), b[1]);
    TEST_ASSERT_EQUAL_HEX32(0U, b[2]);
    TEST_ASSERT_EQUAL_HEX32(le_word(EX_ENTRY_LOST, 3U), b[3]);
    b[0] = 0x11111111U;
    e.kind = FEE_KIND_DATA; e.length = 0U; e.place = 0x1000U;
    TEST_ASSERT_FALSE(fee_entry_build_crc(&e, 1U, b));
    e.length = 2049U;
    TEST_ASSERT_FALSE(fee_entry_build_crc(&e, 1U, b));
    e.length = 4U; e.place = 0x1002U;
    TEST_ASSERT_FALSE(fee_entry_build_crc(&e, 1U, b));
    e.place = 0x1000U; e.kind = (fee_kind_t)0;
    TEST_ASSERT_FALSE(fee_entry_build_crc(&e, 1U, b));
    e.kind = FEE_KIND_DATA;
    TEST_ASSERT_FALSE(fee_entry_build_crc(&e, 1U, NULL));
    TEST_ASSERT_FALSE(fee_entry_build_crc(NULL, 1U, b));
    TEST_ASSERT_EQUAL_HEX32(0x11111111U, b[0]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_build_with_a_known_crc_gives_the_same_words);
    RUN_TEST(test_crc32_check_value);
    RUN_TEST(test_header_is_the_example);
    RUN_TEST(test_header_marks);
    RUN_TEST(test_header_round_trip);
    RUN_TEST(test_header_single_bit_flip);
    RUN_TEST(test_header_usable_with_either_copy);
    RUN_TEST(test_header_blank_is_invalid);
    RUN_TEST(test_entry_with_data_is_the_example);
    RUN_TEST(test_entry_lost_is_the_example);
    RUN_TEST(test_padded_length);
    RUN_TEST(test_entry_round_trip);
    RUN_TEST(test_entry_read_gives_data_crc);
    RUN_TEST(test_entry_single_bit_flip);
    RUN_TEST(test_entry_blank_is_invalid);
    RUN_TEST(test_valid_id_without_the_head);
    RUN_TEST(test_valid_word);
    RUN_TEST(test_build_rejects_bad_length);
    RUN_TEST(test_build_rejects_bad_place);
    RUN_TEST(test_build_rejects_bad_arguments);
    return UNITY_END();
}
