#include <unity.h>
#include <cstring>
#include "mac.h"
#include "phy_step.h"

void setUp() {}
void tearDown() {}

static const MacTiming T{};

static Control ctrl_from(bool master, uint16_t session, uint32_t mac, uint16_t burst_us,
                         uint16_t grant_us, uint16_t queue, bool last) {
    Control c{};
    c.is_master = master;
    c.session = session;
    c.mac_lo = mac;
    c.burst_us = burst_us;
    c.grant_us = grant_us;
    c.queue_pkts = queue;
    c.last = last;
    c.sw_kind = SwKind::NONE;
    return c;
}

static uint32_t total_pkts() {
    return (T.max_frame_us - 2 * T.turnaround_us - 2 * T.ctrl_pkt_us) / T.data_pkt_us;
}

static void test_master_idle_beacons_every_50ms() {
    Mac m(Role::MASTER, 10, 1, T);
    MacAction a = m.on_tick(0);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL(0, a.max_data_pkts);
    TEST_ASSERT_TRUE(a.ctrl.is_master);
    uint16_t f1 = a.ctrl.frame;
    m.on_burst_done(700);
    m.on_control(ctrl_from(false, 2, 20, 0, 0, 0, true), 2000);   // slave answers: link up
    TEST_ASSERT_EQUAL(MacAction::NONE, m.on_tick(10000).kind);
    TEST_ASSERT_EQUAL(MacAction::NONE, m.on_tick(49999).kind);
    a = m.on_tick(50000);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL((uint16_t)(f1 + 1), a.ctrl.frame);
    TEST_ASSERT_TRUE(m.next_deadline_us() > 50000);
}

static void test_slave_answers_after_last_flag_plus_turnaround() {
    Mac s(Role::SLAVE, 20, 2, T);
    s.on_control(ctrl_from(true, 1, 10, 5000, T.ctrl_pkt_us + 3 * T.data_pkt_us, 0, false), 1000);
    TEST_ASSERT_EQUAL(MacAction::NONE, s.on_tick(2000).kind);
    s.on_data_rx(true, 6000);
    TEST_ASSERT_EQUAL(6000 + T.turnaround_us, s.next_deadline_us());
    TEST_ASSERT_EQUAL(MacAction::NONE, s.on_tick(6000 + T.turnaround_us - 1).kind);
    MacAction a = s.on_tick(6000 + T.turnaround_us);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL(3, a.max_data_pkts);
    TEST_ASSERT_FALSE(a.ctrl.is_master);
    TEST_ASSERT_EQUAL(2, a.ctrl.session);
}

static void test_slave_answers_at_deadline_when_last_lost() {
    Mac s(Role::SLAVE, 20, 2, T);
    s.on_control(ctrl_from(true, 1, 10, 5000, T.ctrl_pkt_us, 0, false), 1000);
    TEST_ASSERT_EQUAL(MacAction::NONE, s.on_tick(6000 + T.turnaround_us - 1).kind);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, s.on_tick(6000 + T.turnaround_us).kind);
}

// Runs one master frame: master TX, then the slave's control-only reply with `queue`.
static MacAction master_frame_after_reply(Mac& m, int64_t& now, uint16_t slave_queue) {
    MacAction a = m.on_tick(now);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    now += T.ctrl_pkt_us + a.max_data_pkts * T.data_pkt_us;
    m.on_burst_done(now);
    now += T.turnaround_us + T.ctrl_pkt_us;
    m.on_control(ctrl_from(false, 2, 20, 0, 0, slave_queue, true), now);
    now = m.next_deadline_us();
    return m.on_tick(now);
}

static void test_grant_follows_slave_queue() {
    Mac m(Role::MASTER, 10, 1, T);
    int64_t now = 0;
    MacAction a = master_frame_after_reply(m, now, 5);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL(T.ctrl_pkt_us + 5 * T.data_pkt_us, a.ctrl.grant_us);
    TEST_ASSERT_TRUE(now < 50000);                 // data waiting: no idle gap
    now += T.ctrl_pkt_us;
    m.on_burst_done(now);
    now += T.turnaround_us + T.ctrl_pkt_us;
    m.on_control(ctrl_from(false, 2, 20, 0, 0, 100, true), now);
    a = m.on_tick(m.next_deadline_us());
    TEST_ASSERT_EQUAL(T.ctrl_pkt_us + total_pkts() * T.data_pkt_us, a.ctrl.grant_us);
    TEST_ASSERT_EQUAL(0, a.max_data_pkts);
}

static void test_both_busy_split_half() {
    Mac m(Role::MASTER, 10, 1, T);
    m.set_my_queue(100);
    int64_t now = 0;
    MacAction a = master_frame_after_reply(m, now, 100);
    uint32_t ns = (a.ctrl.grant_us - T.ctrl_pkt_us) / T.data_pkt_us;
    uint32_t nm = a.max_data_pkts;
    TEST_ASSERT_EQUAL(total_pkts(), nm + ns);
    TEST_ASSERT_TRUE(nm >= ns ? nm - ns <= 1 : ns - nm <= 1);
}

static void test_frame_never_exceeds_20ms() {
    const uint16_t qs[] = {0, 1, 3, 7, 13, 50, 1000};
    for (uint16_t mq : qs) {
        for (uint16_t sq : qs) {
            Mac m(Role::MASTER, 10, 1, T);
            m.set_my_queue(mq);
            int64_t now = 0;
            MacAction a = master_frame_after_reply(m, now, sq);
            uint32_t frame = T.ctrl_pkt_us + a.max_data_pkts * T.data_pkt_us + T.turnaround_us +
                             a.ctrl.grant_us + T.turnaround_us;
            TEST_ASSERT_TRUE(frame <= T.max_frame_us);
            TEST_ASSERT_TRUE(a.max_data_pkts <= mq);
        }
    }
}

static void test_master_starts_next_frame_when_slave_silent() {
    Mac m(Role::MASTER, 10, 1, T);
    m.set_my_queue(10);
    int64_t now = 0;
    MacAction a = master_frame_after_reply(m, now, 0);     // link up, then the slave goes quiet
    TEST_ASSERT_TRUE(a.max_data_pkts > 0);
    int64_t done = now + T.ctrl_pkt_us + a.max_data_pkts * T.data_pkt_us;
    m.on_burst_done(done);
    int64_t dl = m.next_deadline_us();
    TEST_ASSERT_TRUE(dl >= done + 2 * T.turnaround_us + a.ctrl.grant_us);
    TEST_ASSERT_TRUE(dl <= done + 2 * T.turnaround_us + a.ctrl.grant_us + 3000);
    TEST_ASSERT_EQUAL(MacAction::NONE, m.on_tick(dl - 1).kind);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, m.on_tick(dl).kind);
}

static void test_slave_sync_loss_after_200ms() {
    Mac s(Role::SLAVE, 20, 2, T);
    s.on_control(ctrl_from(true, 1, 10, 0, T.ctrl_pkt_us, 0, true), 0);
    s.on_tick(T.turnaround_us);
    s.on_burst_done(T.turnaround_us + T.ctrl_pkt_us);
    s.on_tick(200000);
    TEST_ASSERT_EQUAL(0, s.sync_losses());
    s.on_tick(200001);
    TEST_ASSERT_EQUAL(1, s.sync_losses());
    TEST_ASSERT_TRUE(s.link_up());                 // not down yet
}

static void test_link_down_after_1s() {
    Mac s(Role::SLAVE, 20, 2, T);
    s.on_control(ctrl_from(true, 1, 10, 0, T.ctrl_pkt_us, 0, true), 0);
    TEST_ASSERT_TRUE(s.link_up());
    TEST_ASSERT_EQUAL_STRING("", s.down_reason());
    s.on_tick(1000000);
    TEST_ASSERT_TRUE(s.link_up());
    s.on_tick(1000001);
    TEST_ASSERT_FALSE(s.link_up());
    TEST_ASSERT_EQUAL_STRING("no_master", s.down_reason());
}

static void test_rendezvous_after_3s() {
    Mac m(Role::MASTER, 10, 1, T);
    m.on_tick(0);
    m.on_burst_done(700);
    m.on_control(ctrl_from(false, 2, 20, 0, 0, 0, true), 2000);
    TEST_ASSERT_FALSE(m.in_rendezvous());
    for (int64_t t = 50000; t <= 3002000; t += 50000) { m.on_tick(t); m.on_burst_done(t + 700); }
    m.on_tick(3002001);
    TEST_ASSERT_TRUE(m.in_rendezvous());
    m.on_control(ctrl_from(false, 2, 20, 0, 0, 0, true), 3003000);
    TEST_ASSERT_FALSE(m.in_rendezvous());
    TEST_ASSERT_TRUE(m.link_up());
}

static void test_session_change_resets_link() {
    Mac m(Role::MASTER, 10, 1, T);
    m.on_tick(0);
    m.on_burst_done(700);
    m.on_control(ctrl_from(false, 5, 20, 0, 0, 0, true), 2000);
    TEST_ASSERT_FALSE(m.peer_session_changed());   // first contact is not a change
    m.on_control(ctrl_from(false, 6, 20, 0, 0, 0, true), 60000);
    TEST_ASSERT_TRUE(m.peer_session_changed());
    TEST_ASSERT_FALSE(m.peer_session_changed());   // reported once
    TEST_ASSERT_EQUAL(1, m.peer_restarts());
}

static void test_two_masters_lower_mac_wins() {
    Mac a(Role::MASTER, 10, 1, T), b(Role::MASTER, 20, 2, T);
    MacAction aa = a.on_tick(0), ab = b.on_tick(0);
    b.on_control(aa.ctrl, 1000);
    a.on_control(ab.ctrl, 1000);
    TEST_ASSERT_EQUAL(Role::MASTER, a.role());
    TEST_ASSERT_EQUAL(Role::SLAVE, b.role());
}

static void test_two_slaves_reports_no_master() {
    Mac s(Role::SLAVE, 20, 2, T);
    for (int64_t t = 0; t <= 1100000; t += 10000)
        TEST_ASSERT_EQUAL(MacAction::NONE, s.on_tick(t).kind);
    TEST_ASSERT_FALSE(s.link_up());
    TEST_ASSERT_EQUAL_STRING("no_master", s.down_reason());
}

static void test_auto_role_lower_mac_is_master() {
    Mac a(Role::AUTO, 30, 1, T), b(Role::AUTO, 40, 2, T);
    MacAction aa = a.on_tick(0), ab = b.on_tick(5000);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, aa.kind);   // AUTO beacons until resolved
    b.on_control(aa.ctrl, 1000);
    a.on_control(ab.ctrl, 6000);
    TEST_ASSERT_EQUAL(Role::MASTER, a.role());
    TEST_ASSERT_EQUAL(Role::SLAVE, b.role());
}

static void test_demoted_master_resumes_after_link_down() {
    Mac b(Role::AUTO, 40, 2, T);
    b.on_control(ctrl_from(true, 1, 30, 0, T.ctrl_pkt_us, 0, true), 0);
    TEST_ASSERT_EQUAL(Role::SLAVE, b.role());
    b.on_tick(T.turnaround_us);
    b.on_burst_done(1000);
    MacAction a{};
    for (int64_t t = 10000; t < 1200000 && a.kind != MacAction::TX_BURST; t += 10000) a = b.on_tick(t);
    TEST_ASSERT_EQUAL(Role::MASTER, b.role());
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
}

static void test_no_data_bursts_while_link_down() {
    // Two masters with queued data would otherwise transmit almost continuously and
    // never hear each other: with the link down only beacons go out.
    Mac m(Role::MASTER, 10, 1, T);
    m.set_my_queue(500);
    MacAction a = m.on_tick(0);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL(0, a.max_data_pkts);
    m.on_burst_done(700);
    TEST_ASSERT_EQUAL(MacAction::NONE, m.on_tick(20000).kind);   // no back-to-back frames
}

static void test_link_down_beacons_are_jittered() {
    Mac m(Role::MASTER, 10, 1, T);
    int64_t last = -1, now = 0;
    int64_t gaps[6];
    for (int i = 0; i < 7; i++) {
        while (m.on_tick(now).kind != MacAction::TX_BURST) now += 100;
        if (last >= 0) gaps[i - 1] = now - last;
        last = now;
        m.on_burst_done(now + 700);
    }
    bool differ = false;
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_TRUE(gaps[i] >= (int64_t)T.idle_cadence_us);
        TEST_ASSERT_TRUE(gaps[i] <= (int64_t)T.idle_cadence_us + 10100);
        if (gaps[i] != gaps[0]) differ = true;
    }
    TEST_ASSERT_TRUE(differ);
}

static void test_data_flows_once_link_up() {
    Mac m(Role::MASTER, 10, 1, T);
    m.set_my_queue(500);
    int64_t now = 0;
    MacAction a = master_frame_after_reply(m, now, 0);     // slave answered: link up
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_TRUE(a.max_data_pkts > 0);
}

static void test_set_timing_applies_at_frame_boundary() {
    Mac m(Role::MASTER, 10, 1, T);
    int64_t now = 0;
    m.set_my_queue(100);
    MacAction a = master_frame_after_reply(m, now, 0);     // link up, data frame
    TEST_ASSERT_EQUAL_UINT32(a.max_data_pkts * T.data_pkt_us, a.ctrl.burst_us);
    const MacTiming slow = timing_for_step(3, 0);
    m.set_timing(slow);                                     // mid-frame: this frame keeps step-0 timing
    TEST_ASSERT_EQUAL_UINT32(T.data_pkt_us, m.timing().data_pkt_us);
    now += T.ctrl_pkt_us + a.max_data_pkts * T.data_pkt_us;
    m.on_burst_done(now);
    now += T.turnaround_us + T.ctrl_pkt_us;
    m.on_control(ctrl_from(false, 2, 20, 0, 0, 0, true), now);
    now = m.next_deadline_us();
    a = m.on_tick(now);
    TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
    TEST_ASSERT_EQUAL_UINT32(slow.data_pkt_us, m.timing().data_pkt_us);
    TEST_ASSERT_EQUAL_UINT32(a.max_data_pkts * slow.data_pkt_us, a.ctrl.burst_us);
}

static void test_reply_wait_includes_round_trip() {
    MacTiming t = T;
    t.prop_us = 93;
    Mac m(Role::MASTER, 10, 1, t);
    MacAction a = m.on_tick(0);
    m.on_burst_done(1000);
    TEST_ASSERT_EQUAL(1000 + 2 * t.turnaround_us + a.ctrl.grant_us + t.reply_slack_us + 2 * 93,
                      m.next_deadline_us());
}

// A survey slot: the master's next frame starts `us` later than it otherwise would.
static void test_reserve_gap_delays_next_frame() {
    for (int busy = 0; busy < 2; busy++) {
        Mac m(Role::MASTER, 10, 1, T);
        m.set_my_queue(busy ? 100 : 0);
        int64_t now = 0;
        MacAction a = master_frame_after_reply(m, now, 0);   // link up; `a` goes out at `now`
        for (int round = 0; round < 2; round++) {
            const int64_t start = now;
            if (round == 0) m.reserve_gap_us(3500);           // only this frame
            const int64_t gap = round == 0 ? 3500 : 0;
            now += T.ctrl_pkt_us + a.max_data_pkts * T.data_pkt_us;
            m.on_burst_done(now);
            now += T.turnaround_us + T.ctrl_pkt_us;
            m.on_control(ctrl_from(false, 2, 20, 0, 0, 0, true), now);
            const int64_t want = busy ? now + T.turnaround_us + gap : start + T.idle_cadence_us + gap;
            TEST_ASSERT_EQUAL((double)want, (double)m.next_deadline_us());
            now = m.next_deadline_us();
            a = m.on_tick(now);
            TEST_ASSERT_EQUAL(MacAction::TX_BURST, a.kind);
        }
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_master_idle_beacons_every_50ms);
    RUN_TEST(test_slave_answers_after_last_flag_plus_turnaround);
    RUN_TEST(test_slave_answers_at_deadline_when_last_lost);
    RUN_TEST(test_grant_follows_slave_queue);
    RUN_TEST(test_both_busy_split_half);
    RUN_TEST(test_frame_never_exceeds_20ms);
    RUN_TEST(test_master_starts_next_frame_when_slave_silent);
    RUN_TEST(test_slave_sync_loss_after_200ms);
    RUN_TEST(test_link_down_after_1s);
    RUN_TEST(test_rendezvous_after_3s);
    RUN_TEST(test_session_change_resets_link);
    RUN_TEST(test_two_masters_lower_mac_wins);
    RUN_TEST(test_two_slaves_reports_no_master);
    RUN_TEST(test_auto_role_lower_mac_is_master);
    RUN_TEST(test_demoted_master_resumes_after_link_down);
    RUN_TEST(test_no_data_bursts_while_link_down);
    RUN_TEST(test_link_down_beacons_are_jittered);
    RUN_TEST(test_data_flows_once_link_up);
    RUN_TEST(test_set_timing_applies_at_frame_boundary);
    RUN_TEST(test_reply_wait_includes_round_trip);
    RUN_TEST(test_reserve_gap_delays_next_frame);
    return UNITY_END();
}
