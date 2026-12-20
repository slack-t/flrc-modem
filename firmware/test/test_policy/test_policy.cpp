#include <unity.h>
#include <cstdio>
#include "policy.h"

void setUp() {}
void tearDown() {}

namespace {
constexpr int64_t kS = 1000000;
constexpr uint16_t kCur = 2440;

DirQuality dq(int8_t rssi, uint8_t loss_q8 = 0, uint8_t crc_strong_q8 = 0, uint32_t pkts = 100,
              int8_t noise = kNoiseUnknown) {
    DirQuality d;
    d.rssi_dbm = rssi;
    d.loss_q8 = loss_q8;
    d.crc_strong_q8 = crc_strong_q8;
    d.pkts = pkts;
    d.noise_dbm = noise;
    return d;
}

PolicyIn in_both(const DirQuality& d, int step, uint16_t chan = kCur, bool m_raised = false,
                 bool s_raised = false) {
    PolicyIn in;
    in.to_master = d;
    in.to_slave = d;
    in.step = step;
    in.chan_mhz = chan;
    in.m_noise_raised = m_raised;
    in.s_noise_raised = s_raised;
    return in;
}

constexpr uint8_t kLoss8 = 20, kLoss10 = 26;   // 8 % and 10 % of 255

// Runs clean windows every 500 ms from `from` until a decision other than NONE, up to `until`.
Decision run_until(LinkPolicy& p, const PolicyIn& in, int64_t from, int64_t until, int64_t& at) {
    for (at = from; at <= until; at += kS / 2) {
        Decision d = p.evaluate(in, at);
        if (d.act != Act::NONE) return d;
    }
    return Decision{};
}

void fill_scores(ChanScores& c, int8_t dbm) {
    for (uint16_t f = 2402; f <= 2480; f += 2)
        for (int e = 0; e < 2; e++) c.on_survey(f, e, 0, dbm, dbm, 0);
}
}  // namespace

static void test_margin_uses_noise_floor_when_above_sensitivity() {
    TEST_ASSERT_EQUAL(5, LinkPolicy::margin_db(dq(-75, 0, 0, 100, -80), 0));    // floor -80+req_snr 0
    TEST_ASSERT_EQUAL(25, LinkPolicy::margin_db(dq(-75), 0));                   // floor = sens -100
    TEST_ASSERT_EQUAL(31, LinkPolicy::margin_db(dq(-75), 3));
}

static void test_weak_signal_steps_down_not_channel() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    Decision d = p.evaluate(in_both(dq(-98, kLoss8), 0), 2 * kS);        // margin 2 dB
    TEST_ASSERT_EQUAL(Act::RATE_DOWN, d.act);
    TEST_ASSERT_EQUAL(1, d.step);
    TEST_ASSERT_EQUAL_UINT32(1, p.rate_downs());
}

static void test_interference_moves_channel_even_when_weak() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    Decision d = p.evaluate(in_both(dq(-96, kLoss8), 0, kCur, false, true), 2 * kS);   // margin 4
    TEST_ASSERT_EQUAL(Act::CHANNEL, d.act);
    TEST_ASSERT_NOT_EQUAL(kCur, d.mhz);
    TEST_ASSERT_EQUAL_UINT32(1, p.chan_interference());
}

static void test_strong_crc_failures_move_channel() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    Decision d = p.evaluate(in_both(dq(-85, kLoss10, 204), 0), 2 * kS);   // margin 15, 80 % strong CRC
    TEST_ASSERT_EQUAL(Act::CHANNEL, d.act);
}

static LinkPolicy* no_better_channel(ChanScores& c) {
    fill_scores(c, -100);
    for (uint16_t f = 2402; f <= 2480; f += 2)
        if (f != kCur) { c.on_interference(f, 0); c.on_interference(f, 0); }   // all others worse
    LinkPolicy* p = new LinkPolicy(c);
    p->on_rate_applied(0, false, 0);
    return p;
}

static void test_interference_without_better_channel_stays_when_strong() {
    // Bench 2026-12-18: Wi-Fi loss at ~28 dB margin stepped the rate down, which cannot
    // help. Above 10 dB of margin, loss keeps the rate (the ARQ resends).
    ChanScores c(2460);
    LinkPolicy* p = no_better_channel(c);
    Decision d = p->evaluate(in_both(dq(-85, kLoss10, 204), 0), 2 * kS);   // margin 15
    TEST_ASSERT_EQUAL(Act::NONE, d.act);
    TEST_ASSERT_EQUAL_UINT32(0, p->rate_downs());
    delete p;
}

static void test_loss_near_the_limit_still_steps_down() {
    ChanScores c(2460);
    LinkPolicy* p = no_better_channel(c);
    Decision d = p->evaluate(in_both(dq(-91, kLoss10, 204), 0), 2 * kS);   // margin 9
    TEST_ASSERT_EQUAL(Act::RATE_DOWN, d.act);
    TEST_ASSERT_EQUAL(1, d.step);
    delete p;
}

static void test_missing_packets_at_strong_signal_move_channel() {
    // Wi-Fi bursts mostly wipe out whole packets (missing, not CRC failures).
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    Decision d = p.evaluate(in_both(dq(-80, kLoss10, 0), 0), 2 * kS);      // margin 20, no CRC share
    TEST_ASSERT_EQUAL(Act::CHANNEL, d.act);
    TEST_ASSERT_TRUE(d.interference);
    TEST_ASSERT_EQUAL_UINT32(0, p.rate_downs());
}

static void test_slowest_step_tries_channel_else_stays() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(3, false, 0);
    TEST_ASSERT_EQUAL(Act::NONE, p.evaluate(in_both(dq(-105, kLoss8), 3), 2 * kS).act);   // all equal: stay
    for (int i = 0; i < 10; i++)
        for (int e = 0; e < 2; e++) c.on_survey(2410, e, 0, -110, -110, 0);           // a quieter one
    Decision d = p.evaluate(in_both(dq(-105, kLoss8), 3), 3 * kS);
    TEST_ASSERT_EQUAL(Act::CHANNEL, d.act);
    TEST_ASSERT_EQUAL_UINT16(2410, d.mhz);
}

static void test_step_up_after_10s_clean_with_8db_margin() {
    ChanScores c(2460);
    LinkPolicy p(c);
    p.on_rate_applied(1, false, 0);
    int64_t at;
    Decision d = run_until(p, in_both(dq(-80), 1), 0, 30 * kS, at);   // margin at step 0: 20 dB
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    TEST_ASSERT_EQUAL(0, d.step);
    TEST_ASSERT_TRUE(at >= 10 * kS && at <= 11 * kS);
    // 7 dB of margin at the faster step is not enough.
    LinkPolicy q(c);
    q.on_rate_applied(1, false, 0);
    TEST_ASSERT_EQUAL(Act::NONE, run_until(q, in_both(dq(-93), 1), 0, 60 * kS, at).act);
}

static void test_strong_margin_loss_does_not_block_climb() {
    // Bench 2026-12-18: at step 3, Wi-Fi kept loss above 1 % at 30-40 dB of margin and
    // the link never climbed back. Loss at >= 10 dB of margin is not a reason to stay slow.
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(3, false, 0);
    int64_t at;
    Decision d = run_until(p, in_both(dq(-70, 8), 3), 0, 30 * kS, at);   // 3 % loss, margin 36
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    TEST_ASSERT_TRUE(at <= 11 * kS);
}

static void test_trial_survives_loss_at_strong_margin() {
    ChanScores c(2460);
    fill_scores(c, -100);
    for (uint16_t f = 2402; f <= 2480; f += 2)
        if (f != kCur) { c.on_interference(f, 0); c.on_interference(f, 0); }   // no better channel
    LinkPolicy p(c);
    p.on_rate_applied(0, true, 0);                                        // trial at step 0
    Decision d = p.evaluate(in_both(dq(-75, kLoss8), 0), 2 * kS);         // margin 25, 8 % loss
    TEST_ASSERT_NOT_EQUAL(Act::RATE_DOWN, d.act);
    TEST_ASSERT_EQUAL_UINT32(0, p.rate_up_fails());
}

static void test_failed_trial_returns_one_step_and_doubles_holdoff() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(1, false, 0);
    int64_t t = 0, at;
    const int expect[] = {60, 120, 240, 480, 900, 900};
    for (int i = 0; i < 6; i++) {
        Decision up = run_until(p, in_both(dq(-80), 1), t, t + 1200 * kS, at);
        TEST_ASSERT_EQUAL(Act::RATE_UP, up.act);
        if (i > 0) TEST_ASSERT_TRUE(at - t >= (int64_t)expect[i - 1] * kS);
        p.on_rate_applied(0, true, at);
        // The faster step loses 10 % near the limit (margin 8 dB).
        Decision back = run_until(p, in_both(dq(-92, kLoss10), 0), at + kS / 2, at + 6 * kS, t);
        TEST_ASSERT_EQUAL(Act::RATE_DOWN, back.act);
        TEST_ASSERT_EQUAL(1, back.step);
        TEST_ASSERT_EQUAL(expect[i], p.hold_off_s(0));
        p.on_rate_applied(1, false, t);
    }
    TEST_ASSERT_EQUAL_UINT32(6, p.rate_up_fails());
}

static void test_successful_trial_resets_holdoff() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(1, false, 0);
    int64_t at, t;
    run_until(p, in_both(dq(-80), 1), 0, 30 * kS, at);
    p.on_rate_applied(0, true, at);
    run_until(p, in_both(dq(-92, kLoss10), 0), at + kS / 2, at + 6 * kS, t);   // margin 8, 10 % loss
    p.on_rate_applied(1, false, t);
    TEST_ASSERT_EQUAL(60, p.hold_off_s(0));
    run_until(p, in_both(dq(-80), 1), t, t + 200 * kS, at);
    p.on_rate_applied(0, true, at);
    TEST_ASSERT_EQUAL(Act::NONE, run_until(p, in_both(dq(-80), 0), at + kS / 2, at + 6 * kS, t).act);
    TEST_ASSERT_EQUAL(0, p.hold_off_s(0));
}

static void test_first_link_skips_settle_recovery_does_not() {
    ChanScores c(2460);
    LinkPolicy p(c);
    p.on_rate_applied(3, false, 0);
    p.on_first_link(0);
    int64_t at;
    Decision d = run_until(p, in_both(dq(-70), 3), 0, 30 * kS, at);
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    TEST_ASSERT_EQUAL(0, d.step);                 // first climb: straight to the fastest step with margin
    TEST_ASSERT_TRUE(at <= 2 * kS);
    LinkPolicy q(c);
    q.on_rate_applied(3, false, 0);
    q.on_link_lost_to_slowest(0);
    d = run_until(q, in_both(dq(-70), 3), 0, 30 * kS, at);
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    TEST_ASSERT_EQUAL(2, d.step);                 // recovery: one step at a time
    TEST_ASSERT_TRUE(at >= 10 * kS);
}

static void test_pin_forces_step_and_blocks_climb() {
    ChanScores c(2460);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    p.set_pin(2);
    Decision d = p.evaluate(in_both(dq(-60), 0), 2 * kS);
    TEST_ASSERT_EQUAL(Act::RATE_DOWN, d.act);
    TEST_ASSERT_EQUAL(2, d.step);
    p.on_rate_applied(2, false, 2 * kS);
    int64_t at;
    TEST_ASSERT_EQUAL(Act::NONE, run_until(p, in_both(dq(-60), 2), 3 * kS, 200 * kS, at).act);
    TEST_ASSERT_EQUAL(Act::NONE, run_until(p, in_both(dq(-104, kLoss8), 2), 200 * kS, 210 * kS, at).act);
    p.set_pin(-1);
    TEST_ASSERT_EQUAL(Act::RATE_UP, run_until(p, in_both(dq(-60), 2), 210 * kS, 300 * kS, at).act);
}

static void test_initial_move_from_rendezvous() {
    ChanScores c(2460);
    for (uint16_t f = 2402; f <= 2480; f += 2) c.seed_boot(f, -90);
    c.seed_boot(2420, -100);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    p.want_initial_move();
    Decision d = p.evaluate(in_both(dq(-60), 0, 2460), kS);
    TEST_ASSERT_EQUAL(Act::CHANNEL, d.act);
    TEST_ASSERT_EQUAL_UINT16(2420, d.mhz);
    TEST_ASSERT_EQUAL(Act::NONE, p.evaluate(in_both(dq(-60), 0, 2460), 2 * kS).act);   // one-shot
}

static void test_few_packets_do_not_trigger_loss_rules() {
    ChanScores c(2460);
    LinkPolicy p(c);
    p.on_rate_applied(0, false, 0);
    TEST_ASSERT_EQUAL(Act::NONE, p.evaluate(in_both(dq(-70, 128, 0, 4), 0), 2 * kS).act);   // 2 of 4 lost
}

// A step lost soon after climbing into it (a slow fade, not a failed trial) needs
// ten minutes of margin history at that step before the next climb: no flapping.
static void test_early_loss_needs_long_margin_history() {
    ChanScores c(2460);
    LinkPolicy p(c);
    p.on_rate_applied(1, false, 0);
    int64_t at, t;
    TEST_ASSERT_EQUAL(Act::RATE_UP, run_until(p, in_both(dq(-80), 1), 0, 30 * kS, at).act);
    p.on_rate_applied(0, true, at);
    run_until(p, in_both(dq(-80), 0), at + kS / 2, at + 20 * kS, t);           // trial passes
    Decision d = run_until(p, in_both(dq(-98), 0), at + 60 * kS, at + 70 * kS, t);   // fade
    TEST_ASSERT_EQUAL(Act::RATE_DOWN, d.act);
    p.on_rate_applied(1, false, t);
    const int64_t lost = t;
    d = run_until(p, in_both(dq(-80), 1), t + kS / 2, t + 900 * kS, at);
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    printf("climb after %lld s\n", (long long)((at - lost) / kS));
    TEST_ASSERT_TRUE(at - lost >= 600 * kS);
    TEST_ASSERT_TRUE(at - lost <= 640 * kS);
}

// A peer restart is not the faster step's fault: its hold-offs are forgotten.
static void test_peer_restart_clears_holdoff() {
    ChanScores c(2460);
    fill_scores(c, -100);
    LinkPolicy p(c);
    p.on_rate_applied(1, false, 0);
    int64_t t = 0, at;
    for (int i = 0; i < 2; i++) {
        TEST_ASSERT_EQUAL(Act::RATE_UP, run_until(p, in_both(dq(-80), 1), t, t + 1200 * kS, at).act);
        p.on_rate_applied(0, true, at);
        run_until(p, in_both(dq(-92, kLoss10), 0), at + kS / 2, at + 6 * kS, t);
        p.on_rate_applied(1, false, t);
    }
    TEST_ASSERT_EQUAL(120, p.hold_off_s(0));
    p.on_peer_restart(t);
    TEST_ASSERT_EQUAL(0, p.hold_off_s(0));
    Decision d = run_until(p, in_both(dq(-80), 1), t + kS / 2, t + 60 * kS, at);
    TEST_ASSERT_EQUAL(Act::RATE_UP, d.act);
    TEST_ASSERT_TRUE(at - t < 30 * kS);                // no 2-minute wait
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_margin_uses_noise_floor_when_above_sensitivity);
    RUN_TEST(test_weak_signal_steps_down_not_channel);
    RUN_TEST(test_interference_moves_channel_even_when_weak);
    RUN_TEST(test_strong_crc_failures_move_channel);
    RUN_TEST(test_interference_without_better_channel_stays_when_strong);
    RUN_TEST(test_loss_near_the_limit_still_steps_down);
    RUN_TEST(test_missing_packets_at_strong_signal_move_channel);
    RUN_TEST(test_strong_margin_loss_does_not_block_climb);
    RUN_TEST(test_trial_survives_loss_at_strong_margin);
    RUN_TEST(test_slowest_step_tries_channel_else_stays);
    RUN_TEST(test_step_up_after_10s_clean_with_8db_margin);
    RUN_TEST(test_failed_trial_returns_one_step_and_doubles_holdoff);
    RUN_TEST(test_successful_trial_resets_holdoff);
    RUN_TEST(test_peer_restart_clears_holdoff);
    RUN_TEST(test_first_link_skips_settle_recovery_does_not);
    RUN_TEST(test_pin_forces_step_and_blocks_climb);
    RUN_TEST(test_initial_move_from_rendezvous);
    RUN_TEST(test_few_packets_do_not_trigger_loss_rules);
    RUN_TEST(test_early_loss_needs_long_margin_history);
    return UNITY_END();
}
