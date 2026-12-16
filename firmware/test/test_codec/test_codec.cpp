#include <unity.h>
#include <cstring>
#include <cstdlib>
#include <vector>
#include "crc32.h"
#include "cobs.h"

void setUp() {}
void tearDown() {}

static void test_crc32_known_vector() {
    const char* s = "123456789";
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, crc32((const uint8_t*)s, 9));
}

static void test_crc32_incremental() {
    const uint8_t* s = (const uint8_t*)"123456789";
    uint32_t part = crc32(s, 4);
    TEST_ASSERT_EQUAL_HEX32(crc32(s, 9), crc32(s + 4, 5, part));
}

static void test_cobs_roundtrip_all_lengths() {
    srand(1);
    std::vector<uint8_t> in(600), enc(700), dec(600);
    for (size_t n = 0; n <= 600; n++) {
        for (size_t i = 0; i < n; i++) in[i] = (rand() % 4 == 0) ? 0 : (uint8_t)rand();
        size_t e = cobs_encode(in.data(), n, enc.data());
        TEST_ASSERT_LESS_OR_EQUAL(n + n / 254 + 1, e);
        size_t d = 0;
        TEST_ASSERT_TRUE(cobs_decode(enc.data(), e, dec.data(), dec.size(), &d));
        TEST_ASSERT_EQUAL(n, d);
        TEST_ASSERT_EQUAL_MEMORY(in.data(), dec.data(), n ? n : 1);
    }
}

static void test_cobs_no_zero_in_output() {
    std::vector<uint8_t> in(1000, 0), enc(1100);
    for (size_t i = 0; i < in.size(); i += 3) in[i] = (uint8_t)i | 1;
    size_t e = cobs_encode(in.data(), in.size(), enc.data());
    for (size_t i = 0; i < e; i++) TEST_ASSERT_NOT_EQUAL(0, enc[i]);
}

static void test_cobs_decode_rejects_embedded_zero() {
    const uint8_t bad[] = {0x03, 0x11, 0x00, 0x01};
    uint8_t out[8]; size_t d;
    TEST_ASSERT_FALSE(cobs_decode(bad, sizeof bad, out, sizeof out, &d));
}

static void test_cobs_decode_rejects_overflow() {
    uint8_t in[10] = {1,2,3,4,5,6,7,8,9,10}, enc[16], out[5]; size_t d;
    size_t e = cobs_encode(in, 10, enc);
    TEST_ASSERT_FALSE(cobs_decode(enc, e, out, sizeof out, &d));
}


void run_hostlink_tests();
void run_stats_tests();

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_crc32_known_vector);
    RUN_TEST(test_crc32_incremental);
    RUN_TEST(test_cobs_roundtrip_all_lengths);
    RUN_TEST(test_cobs_no_zero_in_output);
    RUN_TEST(test_cobs_decode_rejects_embedded_zero);
    RUN_TEST(test_cobs_decode_rejects_overflow);
    run_hostlink_tests();
    run_stats_tests();
    return UNITY_END();
}
