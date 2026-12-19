#include <unity.h>
#include <cstring>
#include "chanlist.h"

void setUp() {}
void tearDown() {}

namespace {
uint64_t bit(uint16_t mhz) { return 1ULL << ((mhz - 2402) / 2); }
}  // namespace

static void test_single_channel() {
    uint64_t m = 0;
    TEST_ASSERT_TRUE(chanlist_parse("2460", m));
    TEST_ASSERT_TRUE(m == (1ULL << 29));
}

static void test_range_and_list() {
    uint64_t m = 0;
    TEST_ASSERT_TRUE(chanlist_parse("2424,2450,2474-2478", m));
    TEST_ASSERT_TRUE(m == kChanWifiGaps);
    TEST_ASSERT_TRUE(kChanWifiGaps == (bit(2424) | bit(2450) | bit(2474) | bit(2476) | bit(2478)));
}

static void test_keywords() {
    uint64_t m = 0;
    TEST_ASSERT_TRUE(chanlist_parse("all", m));
    TEST_ASSERT_TRUE(m == kChanAll);
    TEST_ASSERT_TRUE(chanlist_parse("wifi-gaps", m));
    TEST_ASSERT_TRUE(m == kChanWifiGaps);
}

static void test_refuses_bad_specs() {
    const char* bad[] = {"", "2461", "2400", "2482", "2470-2440", "2424,", "2424, 2450",
                         "abc", "2424-", ",2424", "2424,,2450", "2424-2430-2440"};
    for (const char* s : bad) {
        uint64_t m = 0x5;
        TEST_ASSERT_FALSE_MESSAGE(chanlist_parse(s, m), s);
        TEST_ASSERT_TRUE_MESSAGE(m == 0x5, s);
    }
    uint64_t m = 0x5;
    TEST_ASSERT_FALSE(chanlist_parse(nullptr, m));
    TEST_ASSERT_TRUE(m == 0x5);
}

static void test_duplicates_merge() {
    uint64_t m = 0;
    TEST_ASSERT_TRUE(chanlist_parse("2460,2460,2458-2460", m));
    TEST_ASSERT_TRUE(m == (bit(2458) | bit(2460)));
}

static void test_format() {
    char buf[200];
    chanlist_format(kChanAll, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("all", buf);
    chanlist_format(kChanWifiGaps, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("2424,2450,2474-2478", buf);
    chanlist_format(1ULL << 29, buf, sizeof buf);
    TEST_ASSERT_EQUAL_STRING("2460", buf);
    const char* round[] = {"all", "2424,2450,2474-2478", "2460", "2402-2410,2480"};
    for (const char* s : round) {
        uint64_t m = 0;
        TEST_ASSERT_TRUE_MESSAGE(chanlist_parse(s, m), s);
        chanlist_format(m, buf, sizeof buf);
        TEST_ASSERT_EQUAL_STRING(s, buf);
    }
}

static void test_has() {
    TEST_ASSERT_TRUE(chanlist_has(kChanWifiGaps, 2450));
    TEST_ASSERT_FALSE(chanlist_has(kChanWifiGaps, 2452));
    TEST_ASSERT_FALSE(chanlist_has(kChanWifiGaps, 2451));
    TEST_ASSERT_FALSE(chanlist_has(kChanAll, 2482));
    TEST_ASSERT_EQUAL_INT(-1, chan_bit(2400));
    TEST_ASSERT_EQUAL_INT(39, chan_bit(2480));
}

int main(int, char**) {
    UNITY_BEGIN();
    RUN_TEST(test_single_channel);
    RUN_TEST(test_range_and_list);
    RUN_TEST(test_keywords);
    RUN_TEST(test_refuses_bad_specs);
    RUN_TEST(test_duplicates_merge);
    RUN_TEST(test_format);
    RUN_TEST(test_has);
    return UNITY_END();
}
