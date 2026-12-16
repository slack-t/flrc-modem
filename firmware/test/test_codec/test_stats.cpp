#include <unity.h>
#include <cstring>
#include "stats.h"

static void test_stats_format_keys() {
    Stats s{};
    s.hl_bad = 3;
    s.ingress_overrun = 7;
    char out[2048];
    size_t n = stats_format(s, out, sizeof out);
    TEST_ASSERT_EQUAL(strlen(out), n);
    TEST_ASSERT_NOT_NULL(strstr(out, "hl_bad=3"));
    TEST_ASSERT_NOT_NULL(strstr(out, "ingress_overrun=7"));
    TEST_ASSERT_NOT_NULL(strstr(out, "sdu_rejected_len=0"));
}

static void test_stats_format_truncates_safely() {
    Stats s{};
    char out[10];
    memset(out, 'x', sizeof out);
    size_t n = stats_format(s, out, sizeof out);
    TEST_ASSERT_TRUE(n < sizeof out);
    TEST_ASSERT_EQUAL(0, out[n]);
}

void run_stats_tests() {
    RUN_TEST(test_stats_format_keys);
    RUN_TEST(test_stats_format_truncates_safely);
}
