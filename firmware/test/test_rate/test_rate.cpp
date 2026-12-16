#include <unity.h>
#include <cstring>
#include "rate.h"
#include "stats.h"

void setUp() {}
void tearDown() {}

static void test_rate_over_one_second_window() {
    RateMeter r;
    r.sample(0, 0);
    TEST_ASSERT_EQUAL(0, r.kbps());
    r.sample(62500, 1000000);                 // 62.5 kB in 1 s = 500 kbps
    TEST_ASSERT_EQUAL(500, r.kbps());
    r.sample(62500, 1500000);                 // half a second idle: not a full window yet
    TEST_ASSERT_EQUAL(500, r.kbps());
    r.sample(62500, 2000000);                 // a full idle second
    TEST_ASSERT_EQUAL(0, r.kbps());
}

static void test_rate_survives_counter_reset() {
    RateMeter r;
    r.sample(100000, 0);
    r.sample(10, 1000000);                    // counter went backwards (Link rebuilt)
    TEST_ASSERT_EQUAL(0, r.kbps());
    r.sample(12510, 2000000);
    TEST_ASSERT_EQUAL(100, r.kbps());
}

static void test_stats_has_credit_wait_and_drop_keys() {
    Stats s{};
    s.credit_wait = 3;
    char out[2048];
    stats_format(s, out, sizeof out);
    TEST_ASSERT_NOT_NULL(strstr(out, "credit_wait=3"));
    TEST_ASSERT_NOT_NULL(strstr(out, "sdu_drop_restart=0"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_rate_over_one_second_window);
    RUN_TEST(test_rate_survives_counter_reset);
    RUN_TEST(test_stats_has_credit_wait_and_drop_keys);
    return UNITY_END();
}
