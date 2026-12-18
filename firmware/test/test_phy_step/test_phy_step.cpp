#include <unity.h>
#include "phy_step.h"

void setUp() {}
void tearDown() {}

static void test_step_table_matches_datasheet() {
    TEST_ASSERT_EQUAL_HEX8(0x45, phy_step(0).mod_param1);
    TEST_ASSERT_EQUAL_HEX8(0x86, phy_step(1).mod_param1);
    TEST_ASSERT_EQUAL_HEX8(0xAA, phy_step(2).mod_param1);
    TEST_ASSERT_EQUAL_HEX8(0xC7, phy_step(3).mod_param1);
    TEST_ASSERT_EQUAL_INT8(-100, phy_step(0).sens_dbm);
    TEST_ASSERT_EQUAL_INT8(-106, phy_step(kSlowestStep).sens_dbm);
    TEST_ASSERT_EQUAL_UINT16(244, phy_step(3).coded_kbps);
    for (int s = 1; s < kStepCount; s++) TEST_ASSERT_TRUE(phy_step(s).sens_dbm < phy_step(s - 1).sens_dbm);
}

static void test_step0_timing_equals_todays_defaults() {
    MacTiming d, t = timing_for_step(0, 0);
    TEST_ASSERT_EQUAL_UINT32(d.data_pkt_us, t.data_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(d.ctrl_pkt_us, t.ctrl_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(d.max_frame_us, t.max_frame_us);
    TEST_ASSERT_EQUAL_UINT32(d.idle_cadence_us, t.idle_cadence_us);
    TEST_ASSERT_EQUAL_UINT32(d.slave_sync_timeout_us, t.slave_sync_timeout_us);
    TEST_ASSERT_EQUAL_UINT32(d.link_down_us, t.link_down_us);
    TEST_ASSERT_EQUAL_UINT32(d.rendezvous_after_us, t.rendezvous_after_us);
    TEST_ASSERT_EQUAL_UINT32(150000, t.peer_heard_us);
}

static void test_slow_step_keeps_packets_per_frame_and_scales_timeouts() {
    MacTiming t0 = timing_for_step(0, 0), t3 = timing_for_step(3, 0);
    // At least as many data packets per frame (measured airtimes leave room for one more).
    TEST_ASSERT_TRUE(t3.max_frame_us / t3.data_pkt_us >= t0.max_frame_us / t0.data_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(800000, t3.slave_sync_timeout_us);
    TEST_ASSERT_TRUE(t3.peer_heard_us >= 3 * t3.max_frame_us);
    TEST_ASSERT_TRUE(t3.rendezvous_after_us > t3.link_down_us);
}

static void test_prop_delay_passed_through() {
    TEST_ASSERT_EQUAL_UINT32(93, timing_for_step(2, 93).prop_us);
}

static void test_out_of_range_step_is_slowest() {
    TEST_ASSERT_EQUAL_HEX8(0xC7, phy_step(7).mod_param1);
    TEST_ASSERT_EQUAL_HEX8(0xC7, phy_step(-1).mod_param1);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_step_table_matches_datasheet);
    RUN_TEST(test_step0_timing_equals_todays_defaults);
    RUN_TEST(test_slow_step_keeps_packets_per_frame_and_scales_timeouts);
    RUN_TEST(test_prop_delay_passed_through);
    RUN_TEST(test_out_of_range_step_is_slowest);
    return UNITY_END();
}
