#include <unity.h>
#include "quality.h"

void setUp() {}
void tearDown() {}

static void test_window_loss_and_strong_crc_fraction() {
    QualityMeter q;
    q.on_burst(10, 6, 3, 1, -70);
    DirQuality d = q.window();
    TEST_ASSERT_EQUAL_UINT8(102, d.loss_q8);         // 4/10 × 255
    TEST_ASSERT_EQUAL_UINT8(191, d.crc_strong_q8);   // 3/4 of the lost
    TEST_ASSERT_EQUAL_UINT32(10, d.pkts);
    TEST_ASSERT_EQUAL_INT8(-70, d.rssi_dbm);
    TEST_ASSERT_EQUAL_UINT32(0, q.window().pkts);    // reset after read
}

static void test_rssi_is_window_mean_and_kept_when_idle() {
    QualityMeter q;
    q.on_burst(5, 5, 0, 0, -70);
    q.on_burst(5, 5, 0, 0, -80);
    TEST_ASSERT_EQUAL_INT8(-75, q.window().rssi_dbm);
    TEST_ASSERT_EQUAL_INT8(-75, q.window().rssi_dbm);   // no bursts: last value stays
}

static void test_busy_fraction_from_bursty_noise() {
    QualityMeter q;
    for (int i = 0; i < 100; i++) q.on_noise_sample(i % 4 == 0 ? -80 : -105);
    DirQuality d = q.window();
    TEST_ASSERT_INT_WITHIN(1, -105, d.noise_dbm);
    TEST_ASSERT_UINT8_WITHIN(1, 64, d.busy_q8);
}

static void test_noise_floor_smooths_across_windows() {
    QualityMeter q;
    for (int i = 0; i < 20; i++) q.on_noise_sample(-100);
    TEST_ASSERT_EQUAL_INT8(-100, q.window().noise_dbm);
    for (int i = 0; i < 20; i++) q.on_noise_sample(-80);
    int8_t n = q.window().noise_dbm;
    TEST_ASSERT_TRUE(n > -100 && n < -90);               // EWMA α 0.25: -95
    TEST_ASSERT_EQUAL_INT8(n, q.window().noise_dbm);     // no samples: floor unchanged
}

static void test_unknown_noise_until_sampled_and_after_reset() {
    QualityMeter q;
    TEST_ASSERT_EQUAL_INT8(kNoiseUnknown, q.window().noise_dbm);
    q.on_noise_sample(-100);
    TEST_ASSERT_EQUAL_INT8(-100, q.window().noise_dbm);
    q.reset();
    TEST_ASSERT_EQUAL_INT8(kNoiseUnknown, q.window().noise_dbm);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_window_loss_and_strong_crc_fraction);
    RUN_TEST(test_rssi_is_window_mean_and_kept_when_idle);
    RUN_TEST(test_busy_fraction_from_bursty_noise);
    RUN_TEST(test_noise_floor_smooths_across_windows);
    RUN_TEST(test_unknown_noise_until_sampled_and_after_reset);
    return UNITY_END();
}
