#include <unity.h>
#include "chanmgr.h"

void setUp() {}
void tearDown() {}

namespace {
constexpr int64_t kMin = 60LL * 1000000;

void seed_all(ChanMgr& m, int8_t rssi) {
    for (uint16_t f = 2402; f <= 2480; f += 2) m.seed_noise(f, rssi);
}

// Feeds `pkts` packets at loss fraction lost/sent per burst of 10.
void feed(ChanMgr& m, uint32_t pkts, uint32_t lost_per_10) {
    for (uint32_t i = 0; i < pkts / 10; i++) m.on_burst_result(10, lost_per_10);
}
}  // namespace

static void test_initial_pick_is_quietest() {
    ChanMgr m(2460);
    seed_all(m, -90);
    m.seed_noise(2420, -100);
    uint16_t to = 0;
    TEST_ASSERT_TRUE(m.want_switch(0, to));
    TEST_ASSERT_EQUAL_UINT16(2420, to);
    m.on_switched(to, 0);
    TEST_ASSERT_EQUAL_UINT16(2420, m.current());
    TEST_ASSERT_FALSE(m.want_switch(1000, to));            // already on the quietest
}

static void test_no_initial_switch_when_rendezvous_is_quietest() {
    ChanMgr m(2460);
    seed_all(m, -90);
    m.seed_noise(2460, -100);
    uint16_t to = 0;
    TEST_ASSERT_FALSE(m.want_switch(0, to));
}

static void test_no_switch_below_5pct() {
    ChanMgr m(2460);
    uint16_t to = 0;
    for (int i = 0; i < 40; i++) m.on_burst_result(25, 1);   // 4 % over 1000 packets
    TEST_ASSERT_FALSE(m.want_switch(0, to));
}

static void test_switch_above_5pct_after_200pkts() {
    ChanMgr m(2460);
    uint16_t to = 0;
    feed(m, 190, 1);                                         // 10 %, but only 190 packets
    TEST_ASSERT_FALSE(m.want_switch(0, to));
    feed(m, 10, 1);
    TEST_ASSERT_TRUE(m.want_switch(0, to));
    TEST_ASSERT_NOT_EQUAL(2460, to);
    TEST_ASSERT_TRUE(to >= 2402 && to <= 2480 && to % 2 == 0);
}

static void test_blacklist_10min() {
    ChanMgr m(2460);
    seed_all(m, -90);
    m.seed_noise(2420, -100);                                // quietest, but lossy in practice
    m.seed_noise(2440, -95);
    uint16_t to = 0;
    m.on_switched(2420, 0);
    feed(m, 300, 2);
    TEST_ASSERT_TRUE(m.want_switch(1 * kMin, to));
    TEST_ASSERT_EQUAL_UINT16(2440, to);                      // next quietest
    m.on_switched(to, 1 * kMin);

    feed(m, 300, 2);                                         // 2440 goes bad too, 2420 still banned
    TEST_ASSERT_TRUE(m.want_switch(2 * kMin, to));
    TEST_ASSERT_NOT_EQUAL(2420, to);
    TEST_ASSERT_NOT_EQUAL(2440, to);
    m.on_switched(to, 2 * kMin);

    feed(m, 300, 2);                                         // 11 minutes later 2420 is allowed again
    TEST_ASSERT_TRUE(m.want_switch(12 * kMin, to));
    TEST_ASSERT_EQUAL_UINT16(2420, to);
}

static void test_rendezvous_never_blacklisted() {
    ChanMgr m(2460);
    seed_all(m, -90);
    m.seed_noise(2460, -100);                                // rendezvous is the quietest
    m.seed_noise(2430, -95);
    uint16_t to = 0;
    feed(m, 300, 3);
    TEST_ASSERT_TRUE(m.want_switch(0, to));                  // leaves the rendezvous for loss
    TEST_ASSERT_EQUAL_UINT16(2430, to);
    m.on_switched(to, 0);
    feed(m, 300, 3);
    TEST_ASSERT_TRUE(m.want_switch(1 * kMin, to));
    TEST_ASSERT_EQUAL_UINT16(2460, to);                      // still a candidate
    TEST_ASSERT_EQUAL_UINT16(2460, m.rendezvous());
}

static void test_loss_resets_after_switch() {
    ChanMgr m(2460);
    uint16_t to = 0;
    feed(m, 300, 2);
    TEST_ASSERT_TRUE(m.want_switch(0, to));
    m.on_switched(to, 0);
    feed(m, 100, 2);                                         // fresh channel: < 200 packets so far
    TEST_ASSERT_FALSE(m.want_switch(0, to));
}

static void test_link_lost_returns_to_rendezvous_and_bans_channel() {
    ChanMgr m(2460);
    seed_all(m, -90);
    m.seed_noise(2420, -100);
    uint16_t to = 0;
    TEST_ASSERT_TRUE(m.want_switch(0, to));
    m.on_switched(to, 0);
    m.on_link_lost(1 * kMin);                                // the link died on 2420
    TEST_ASSERT_EQUAL_UINT16(2460, m.current());
    TEST_ASSERT_TRUE(m.want_switch(1 * kMin, to) == false || to != 2420);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_initial_pick_is_quietest);
    RUN_TEST(test_no_initial_switch_when_rendezvous_is_quietest);
    RUN_TEST(test_no_switch_below_5pct);
    RUN_TEST(test_switch_above_5pct_after_200pkts);
    RUN_TEST(test_blacklist_10min);
    RUN_TEST(test_rendezvous_never_blacklisted);
    RUN_TEST(test_loss_resets_after_switch);
    RUN_TEST(test_link_lost_returns_to_rendezvous_and_bans_channel);
    return UNITY_END();
}
