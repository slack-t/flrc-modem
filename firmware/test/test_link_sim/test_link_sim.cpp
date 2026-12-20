#include <unity.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>
#include "link.h"
#include "phy_step.h"
#include "session.h"
#include "sim_radio.h"

void setUp() {}
void tearDown() {}

namespace {
struct Node {
    std::vector<std::vector<uint8_t>> got;
    uint64_t got_bytes = 0;
    int64_t refuse_until = 0;
    SimAir* air = nullptr;
    static bool sink(void* c, const uint8_t* d, uint16_t n) {
        auto* s = static_cast<Node*>(c);
        if (s->air->now() < s->refuse_until) return false;
        s->got.emplace_back(d, d + n);
        s->got_bytes += n;
        return true;
    }
};

struct Source {
    std::mt19937 rng;
    size_t sdu_len;   // 0 = random 1..2048
    std::vector<std::vector<uint8_t>> sent;
    std::vector<uint8_t> pending;
    explicit Source(uint32_t seed, size_t len) : rng(seed), sdu_len(len) {}
    void feed(Link& l) {
        for (;;) {
            if (pending.empty()) {
                pending.resize(sdu_len ? sdu_len : 1 + rng() % 2048);
                for (auto& b : pending) b = (uint8_t)rng();
            }
            if (!l.submit_sdu(pending.data(), (uint16_t)pending.size())) return;
            sent.push_back(pending);
            pending.clear();
        }
    }
};

int64_t clock_fn(void* air) { return static_cast<SimAir*>(air)->now(); }
void delay_fn(void* air, uint32_t us) {
    SimAir* a = static_cast<SimAir*>(air);
    a->advance_to(a->now() + us);
}

struct Sim {
    SimAir air;
    Node na, nb;
    std::unique_ptr<Link> a, b;
    int fixed;          // >= 0: both boards fixed at this step (no rate ladder); -1: automatic
    uint32_t prop;
    Sim(double loss, double burst_start, uint32_t burst_len, int fixed_step = 0, uint32_t prop_us = 0)
        : air(ChannelSim(1, loss, burst_start, burst_len, 0),
              ChannelSim(2, loss, burst_start, burst_len, 0), MacTiming{}),
          fixed(fixed_step), prop(prop_us) {
        na.air = nb.air = &air;
        a.reset(make(0, Role::MASTER, 10, 0x1111, &na));
        b.reset(make(1, Role::SLAVE, 20, 0x2222, &nb));
    }
    Link* make(int side, Role role, uint32_t mac, uint16_t session, Node* n) {
        Link* l = new Link(air.radio(side), role, mac, session, Node::sink, n, prop);
        if (fixed >= 0) l->set_fixed_step(fixed, timing_for_step(fixed, prop));
        l->set_clock(clock_fn, &air);
        l->set_delay(delay_fn, &air);
        return l;
    }
    void restart_b(uint16_t session) {
        air.radio(1).flush();
        b.reset(make(1, Role::SLAVE, 20, session, &nb));
    }
    void restart_a(uint16_t session, Role role = Role::MASTER) {
        air.radio(0).flush();
        a.reset(make(0, role, 10, session, &na));
    }
    void path_loss(double db) {
        air.set_path_loss_db(0, db);
        air.set_path_loss_db(1, db);
    }
    bool both_at(int step) const { return a->step() == step && b->step() == step; }
    // Runs in 10 ms slices until both boards are at `step` or `until` passes.
    bool run_until_step(int step, int64_t until, Source* sa) {
        while (air.now() < until) {
            if (both_at(step)) return true;
            run(air.now() + 10000, sa, nullptr);
        }
        return both_at(step);
    }
    // Runs until virtual time `until`, feeding the sources each step.
    void run(int64_t until, Source* sa, Source* sb) {
        Link* links[2] = {a.get(), b.get()};
        while (air.now() < until) {
            if (sa) sa->feed(*a);
            if (sb) sb->feed(*b);
            int64_t t = until;
            for (int i = 0; i < 2; i++) {
                if (links[i]->next_deadline_us() < t) t = links[i]->next_deadline_us();
                if (air.radio(i).next_arrival() < t) t = air.radio(i).next_arrival();
            }
            air.advance_to(t);
            // A burst advances the shared clock past its own end, so packets it carried may
            // have arrived before a timer that is now also due: deliver them first.
            for (int i = 0; i < 2; i++) {
                if (air.radio(i).next_arrival() <= air.now() &&
                    air.radio(i).next_arrival() <= links[i]->next_deadline_us())
                    links[i]->on_radio_event(air.now());
                if (links[i]->next_deadline_us() <= air.now()) links[i]->on_tick(air.now());
                else if (air.radio(i).next_arrival() <= air.now()) links[i]->on_radio_event(air.now());
            }
            links[0] = a.get();
            links[1] = b.get();
        }
    }
};

bool in_order_subsequence(const std::vector<std::vector<uint8_t>>& got,
                          const std::vector<std::vector<uint8_t>>& sent) {
    size_t j = 0;
    for (auto& g : got) {
        while (j < sent.size() && sent[j] != g) j++;
        if (j == sent.size()) return false;
        j++;
    }
    return true;
}

bool exact_prefix(const std::vector<std::vector<uint8_t>>& got,
                  const std::vector<std::vector<uint8_t>>& sent) {
    if (got.size() > sent.size()) return false;
    for (size_t i = 0; i < got.size(); i++) if (got[i] != sent[i]) return false;
    return true;
}

// After a peer restart: records up to the highest delivered one that never arrived.
// Re-sent duplicates (delivered by the old peer, never acknowledged) are allowed.
size_t missing_before_highest(const std::vector<std::vector<uint8_t>>& got,
                              const std::vector<std::vector<uint8_t>>& sent, size_t* highest = nullptr) {
    std::vector<bool> seen(sent.size(), false);
    size_t hi = 0;
    for (auto& g : got)
        for (size_t i = 0; i < sent.size(); i++)
            if (sent[i] == g) { seen[i] = true; if (i + 1 > hi) hi = i + 1; break; }
    size_t missing = 0;
    for (size_t i = 0; i < hi; i++) if (!seen[i]) missing++;
    if (highest) *highest = hi;
    return missing;
}

double kbps(uint64_t bytes, int64_t us) { return bytes * 8.0 * 1000.0 / (double)us; }
}  // namespace

static void test_one_way_goodput_at_least_500kbps() {
    Sim s(0, 0, 0);
    Source src(1, 500);
    s.run(10000000, &src, nullptr);
    double k = kbps(s.nb.got_bytes, 10000000);
    printf("one-way goodput %.0f kbps\n", k);
    TEST_ASSERT_TRUE(k >= 500);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_bidirectional_both_progress() {
    Sim s(0, 0, 0);
    Source sa(1, 500), sb(2, 500);
    s.run(10000000, &sa, &sb);
    double ka = kbps(s.nb.got_bytes, 10000000), kb = kbps(s.na.got_bytes, 10000000);
    printf("bidirectional a->b %.0f kbps, b->a %.0f kbps\n", ka, kb);
    TEST_ASSERT_TRUE(ka >= 200);
    TEST_ASSERT_TRUE(kb >= 200);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, sa.sent));
    TEST_ASSERT_TRUE(exact_prefix(s.na.got, sb.sent));
}

static void test_slave_reports_margin_and_loss() {
    // The screen shows margin and loss on both boards; the slave used to leave both at 0
    // because only the master runs the rate policy (bench 2026-12-19).
    Sim s(0.05, 0, 0);
    Source sa(41, 500), sb(42, 500);
    s.run(5000000, &sa, &sb);
    printf("margin master %d slave %d, loss_pm master %u slave %u\n", s.a->margin_db(),
           s.b->margin_db(), (unsigned)s.a->loss_pm(), (unsigned)s.b->loss_pm());
    TEST_ASSERT_TRUE(s.a->margin_db() > 0);
    TEST_ASSERT_INT_WITHIN(3, s.a->margin_db(), s.b->margin_db());
    TEST_ASSERT_TRUE(s.b->loss_pm() > 0);
}

static void test_damage_past_radio_crc_never_loses_sdus() {
    // Packets the radio CRC passed but that were damaged afterwards (bench 2026-12-19:
    // the next packet overwrote the RX buffer during a late read) are dropped like lost
    // packets and re-sent: no SDU fails its CRC, none is missing, acks stay true.
    Sim s(0, 0, 0);
    s.air.channel(0).set_undetected(0.003);
    s.air.channel(1).set_undetected(0.003);
    Source sa(31, 500), sb(32, 500);
    s.run(10000000, &sa, &sb);
    Stats st_a{}, st_b{};
    s.a->fill_stats(st_a);
    s.b->fill_stats(st_b);
    printf("damaged: a pkt_crc_fail %u, b pkt_crc_fail %u, delivered %zu / %zu\n",
           (unsigned)st_a.pkt_crc_fail, (unsigned)st_b.pkt_crc_fail, s.nb.got.size(), s.na.got.size());
    TEST_ASSERT_EQUAL(0, st_a.sdu_crc_fail);
    TEST_ASSERT_EQUAL(0, st_b.sdu_crc_fail);
    TEST_ASSERT_EQUAL(0, st_a.abandoned);
    TEST_ASSERT_EQUAL(0, st_b.abandoned);
    TEST_ASSERT_TRUE(kbps(s.nb.got_bytes, 10000000) >= 200);       // as test_bidirectional_both_progress
    TEST_ASSERT_TRUE(kbps(s.na.got_bytes, 10000000) >= 200);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, sa.sent));
    TEST_ASSERT_TRUE(exact_prefix(s.na.got, sb.sent));
    TEST_ASSERT_TRUE(st_a.pkt_crc_fail + st_b.pkt_crc_fail > 0);   // the damage happened
}

static void test_5pct_burst_loss_exact_delivery() {
    Sim s(0, 0.005, 10);
    Source src(3, 0);
    s.run(10000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("burst loss: delivered %zu SDUs, retx %u, abandoned %u\n", s.nb.got.size(),
           (unsigned)st.tx_retx, (unsigned)st.abandoned);
    TEST_ASSERT_TRUE(kbps(s.nb.got_bytes, 10000000) >= 400);   // random 1..2048 B SDUs
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_peer_restart_recovers() {
    Sim s(0, 0, 0);
    Source src(4, 500);
    s.run(3000000, &src, nullptr);
    size_t before = s.nb.got.size();
    TEST_ASSERT_TRUE(before > 100);
    s.restart_b(0x3333);
    s.run(8000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_EQUAL(1, st.peer_restart);
    TEST_ASSERT_TRUE(s.nb.got.size() > before + 500);       // transfer resumed
    TEST_ASSERT_TRUE(missing_before_highest(s.nb.got, src.sent) <= st.sdu_drop_restart);
}

static void test_receiver_host_stall_no_loss() {
    Sim s(0.01, 0, 0);
    Source src(5, 0);
    s.nb.refuse_until = 4000000;                              // host stalls 1..4 s
    s.run(1000000, &src, nullptr);
    s.run(10000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(s.nb.got_bytes > 300000);                  // ~6 s of transfer after the stall
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_burst_us_matches_packets_sent() {
    // With a short queue the control packet must announce the real burst length.
    Sim s(0, 0, 0);
    uint8_t d[200] = {1};
    s.a->submit_sdu(d, sizeof d);                             // 2 segments
    s.run(200000, nullptr, nullptr);
    TEST_ASSERT_EQUAL(1, s.nb.got.size());
    TEST_ASSERT_TRUE(s.air.radio(0).max_burst_mismatch_us() == 0);
}

// A lone segment on an otherwise idle link is lost on air: nothing after it can
// reveal the gap, so only the retransmit timer can recover it (HIL soak 2026-12-16:
// an RNS link request was abandoned after 2 s with zero retransmissions).
static void lone_segment_lost(bool from_master) {
    Sim s(0, 0, 0);
    s.run(1000000, nullptr, nullptr);                          // link up, idle
    uint8_t d[83] = {7};
    Link& tx = from_master ? *s.a : *s.b;
    Node& rx = from_master ? s.nb : s.na;
    s.air.drop_next_data(from_master ? 0 : 1, 1);            // its first transmission
    tx.submit_sdu(d, sizeof d);
    s.run(s.air.now() + 3000000, nullptr, nullptr);
    Stats st{};
    tx.fill_stats(st);
    printf("lone segment (%s): delivered %zu, retx %u, abandoned %u\n",
           from_master ? "master" : "slave", rx.got.size(), (unsigned)st.tx_retx,
           (unsigned)st.abandoned);
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_EQUAL(1, rx.got.size());
}

static void test_lone_lost_segment_retransmitted_master() { lone_segment_lost(true); }
static void test_lone_lost_segment_retransmitted_slave() { lone_segment_lost(false); }

static void test_idle_beacon_rate() {
    // Idle link: one master burst every idle cadence (50 ms), answered by the slave.
    Sim s(0, 0, 0);
    s.run(1000000, nullptr, nullptr);
    uint32_t m = s.air.radio(0).bursts(), sl = s.air.radio(1).bursts();
    printf("idle 1 s: master bursts %u, slave bursts %u\n", (unsigned)m, (unsigned)sl);
    TEST_ASSERT_TRUE(m >= 19 && m <= 22);
    TEST_ASSERT_TRUE(sl >= 18 && sl <= 22);
}

static void test_idle_beacon_rate_slave_silent() {
    Sim s(0, 0, 0);
    s.air.channel(1).set_loss(1.0);                          // slave replies never arrive
    s.run(1000000, nullptr, nullptr);
    uint32_t m = s.air.radio(0).bursts();
    printf("slave silent 1 s: master bursts %u\n", (unsigned)m);
    TEST_ASSERT_TRUE(m >= 19 && m <= 22);
}

static void test_link_moves_off_bad_channel() {
    Sim s(0, 0, 0);
    s.air.set_freq_loss(2460, 0.30);                          // rendezvous channel is bad
    Source src(7, 500);
    s.run(30000000, &src, nullptr);
    uint16_t fa = s.air.radio(0).freq(), fb = s.air.radio(1).freq();
    printf("bad channel: now on %u/%u, switches %u\n", fa, fb, (unsigned)s.a->chan_switches());
    TEST_ASSERT_EQUAL_UINT16(fa, fb);
    TEST_ASSERT_NOT_EQUAL(2460, fa);
    TEST_ASSERT_EQUAL_UINT16(fa, s.a->current_freq());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
    // The last 10 s run on the clean channel at full speed.
    uint64_t before = s.nb.got_bytes;
    s.run(40000000, &src, nullptr);
    double kbps = (s.nb.got_bytes - before) * 8.0 / 10e6 * 1e3;
    printf("after move: %.0f kbps\n", kbps);
    TEST_ASSERT_TRUE(kbps > 550);
}

static void test_switch_command_lost_both_rejoin_via_rendezvous() {
    Sim s(0, 0, 0);
    Source src(8, 500);
    s.run(1000000, &src, nullptr);                            // link up on the rendezvous channel
    TEST_ASSERT_TRUE(s.a->mac().link_up());
    // The master learns 2420 is quiet and announces a move, but every echo from
    // the slave is lost: the slave moves, the master must not.
    s.air.channel(1).set_loss(1.0);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, -90);
    s.a->seed_noise(2420, -100);
    s.run(1500000, &src, nullptr);
    TEST_ASSERT_TRUE(s.b->chan_switches() >= 1);
    TEST_ASSERT_EQUAL_UINT16(2460, s.air.radio(0).freq());
    TEST_ASSERT_EQUAL(0, s.a->chan_switches());
    s.air.channel(1).set_loss(0.0);
    uint64_t before = s.nb.got_bytes;
    s.run(15000000, &src, nullptr);
    uint16_t fa = s.air.radio(0).freq(), fb = s.air.radio(1).freq();
    Stats st{};
    s.a->fill_stats(st);
    printf("lost echo: on %u/%u, slave reverts %u, abandoned %u\n", fa, fb,
           (unsigned)s.b->chan_reverts(), (unsigned)st.abandoned);
    TEST_ASSERT_EQUAL_UINT16(fa, fb);
    TEST_ASSERT_EQUAL_UINT16(2420, fa);                       // the move completes once echoes return
    TEST_ASSERT_TRUE(s.b->chan_reverts() >= 1);
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
    TEST_ASSERT_TRUE(s.nb.got_bytes - before > 100000);
}

static void test_dead_new_channel_both_return_via_rendezvous() {
    Sim s(0, 0, 0);
    Source src(9, 500);
    s.air.set_freq_loss(2420, 1.0);                           // looks quiet, carries nothing
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, -90);
    s.a->seed_noise(2420, -100);
    s.a->seed_noise(2440, -95);
    s.run(20000000, &src, nullptr);
    uint16_t fa = s.air.radio(0).freq(), fb = s.air.radio(1).freq();
    printf("dead channel: on %u/%u, fallbacks a=%u b=%u\n", fa, fb, (unsigned)s.a->chan_fallbacks(),
           (unsigned)s.b->chan_fallbacks());
    // The master falls back after 3 s; the slave gets there by fallback or by
    // reverting to the channel it came from (here the rendezvous channel).
    TEST_ASSERT_TRUE(s.a->chan_fallbacks() >= 1);
    TEST_ASSERT_TRUE(s.b->chan_fallbacks() + s.b->chan_reverts() >= 1);
    TEST_ASSERT_EQUAL_UINT16(fa, fb);
    // 2420 now carries an interference penalty; the boot seeds are replaced by surveys,
    // so the link stays wherever measurements say is clean, never back on 2420.
    TEST_ASSERT_NOT_EQUAL(2420, fa);
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

// A few seconds without hearing the peer (radio reset, re-sync, channel fallback)
// must delay data, not lose it: the give-up limits count only time the peer is
// heard (HIL soak 2026-12-16: 50 segments abandoned in a ~2 s outage).
static void outage_keeps_data(int64_t outage_us) {
    Sim s(0, 0, 0);
    Source src(10, 500);
    s.run(2000000, &src, nullptr);
    s.air.channel(0).set_loss(1.0);
    s.air.channel(1).set_loss(1.0);
    s.run(2000000 + outage_us, &src, nullptr);
    s.air.channel(0).set_loss(0.0);
    s.air.channel(1).set_loss(0.0);
    uint64_t before = s.nb.got_bytes;
    s.run(2000000 + outage_us + 6000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("outage %.1f s: abandoned %u, delivered after %llu B\n", outage_us / 1e6,
           (unsigned)st.abandoned, (unsigned long long)(s.nb.got_bytes - before));
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
    TEST_ASSERT_TRUE(s.nb.got_bytes - before > 200000);         // transfer resumed
}

static void test_short_outage_no_loss() { outage_keeps_data(800000); }     // link stays up
static void test_outage_near_give_up_age_no_loss() { outage_keeps_data(1800000); }
static void test_outage_past_link_down_no_loss() { outage_keeps_data(2500000); }

static void long_run(double loss, double burst_start, uint32_t burst_len, uint32_t seed) {
    Sim s(loss, burst_start, burst_len);
    Source src(seed, 500);
    uint64_t prev = 0;
    for (int w = 1; w <= 10; w++) {                           // 10 windows of 60 s
        s.run((int64_t)w * 60000000, &src, nullptr);
        double k = (s.nb.got_bytes - prev) * 8.0 / 60e6 * 1e3;
        prev = s.nb.got_bytes;
        if (k < 450) printf("window %d: %.0f kbps\n", w, k);
        TEST_ASSERT_TRUE_MESSAGE(k >= 450, "goodput collapsed in a 60 s window");
    }
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

static void test_ten_minutes_clean_no_stall() { long_run(0, 0, 0, 21); }
static void test_ten_minutes_lossy_no_stall() { long_run(0.01, 0.002, 8, 22); }


// A local reconfiguration (power, role, rdv, rtest) rebuilds the Link. With the
// same session id the peer never resets and both directions wedge; the rebuild
// must announce itself with a fresh session.
static void test_local_rebuild_resumes_both_ways() {
    Sim s(0, 0, 0);
    Source sa(5, 500), sb(6, 500);
    s.run(5000000, &sa, &sb);
    size_t a0 = s.na.got.size(), b0 = s.nb.got.size();
    s.restart_b(next_session(0x2222, 0x2222));       // random draw equal to the old id
    s.run(10000000, &sa, &sb);
    printf("after rebuild: a->b +%zu, b->a +%zu\n", s.nb.got.size() - b0, s.na.got.size() - a0);
    TEST_ASSERT_TRUE(s.nb.got.size() > b0 + 300);
    TEST_ASSERT_TRUE(s.na.got.size() > a0 + 300);
    TEST_ASSERT_TRUE(in_order_subsequence(s.na.got, sb.sent));
}

// When the peer restarts, data queued or in flight towards it is re-sent from the
// new seq 0: at most the one record cut by the restart is lost (duplicates of
// records the old peer delivered but had not yet acknowledged are allowed).
static void test_peer_restart_keeps_queued_data() {
    Sim s(0, 0, 0);
    Source src(7, 500);
    s.run(3000000, &src, nullptr);
    s.restart_b(0x3333);
    s.run(8000000, &src, nullptr);
    size_t hi = 0;
    const size_t missing = missing_before_highest(s.nb.got, src.sent, &hi);
    Stats st{};
    s.a->fill_stats(st);
    printf("peer restart: delivered up to #%zu, missing %zu, counted %u\n", hi, missing,
           (unsigned)st.sdu_drop_restart);
    TEST_ASSERT_TRUE(hi > 1000);
    TEST_ASSERT_TRUE(missing <= 1);
    // Every loss is counted; the count may also include the one record the old peer
    // delivered but never acknowledged.
    TEST_ASSERT_TRUE(missing <= st.sdu_drop_restart);
    TEST_ASSERT_TRUE(st.sdu_drop_restart <= missing + 1);
}


static unsigned long long key_value(const char* s, const char* key) {
    const char* p = strstr(s, key);
    TEST_ASSERT_NOT_NULL_MESSAGE(p, key);
    return strtoull(p + strlen(key), nullptr, 10);
}

// Spec 6.8 / plan Task 11 keys that come from the Link.
static void test_state_reports_required_keys() {
    Sim s(0, 0, 0);
    Source src(8, 500);
    s.run(2000000, &src, nullptr);
    char st[1024];
    s.a->format_state(st, sizeof st);
    printf("%s\n", st);
    TEST_ASSERT_EQUAL(1, key_value(st, "link_up="));
    TEST_ASSERT_EQUAL(0, key_value(st, "rate_step="));
    TEST_ASSERT_EQUAL(975, key_value(st, "rate_kbps="));
    TEST_ASSERT_TRUE(strstr(st, " margin_db=") != nullptr);
    TEST_ASSERT_TRUE(strstr(st, " noise_dbm=-") != nullptr);
    TEST_ASSERT_TRUE(strstr(st, " peer_noise_dbm=-") != nullptr);
    key_value(st, " busy_pm=");
    key_value(st, "peer_busy_pm=");
    TEST_ASSERT_TRUE(key_value(st, "surveys=") >= 1);
    TEST_ASSERT_TRUE(strlen(st) < 900);              // fits the link task's state buffer
    TEST_ASSERT_TRUE(key_value(st, "chan_mhz=") >= 2402);
    key_value(st, "per_q8=");
    Stats sa{};
    s.a->fill_stats(sa);
    // Every data packet sent costs data_pkt_us of airtime, every burst one control.
    MacTiming t;
    unsigned long long want = (unsigned long long)(sa.tx_new + sa.tx_retx) * t.data_pkt_us +
                              (unsigned long long)sa.bursts_tx * t.ctrl_pkt_us;
    TEST_ASSERT_EQUAL((double)want, (double)key_value(st, "airtime_tx_us="));
    TEST_ASSERT_TRUE(key_value(st, "airtime_rx_us=") > 0);
    // Acknowledged stream bytes: at least the SDU bytes the peer got.
    TEST_ASSERT_TRUE(key_value(st, "acked_bytes=") >= s.nb.got_bytes);
    char sb[1024];
    s.b->format_state(sb, sizeof sb);
    TEST_ASSERT_EQUAL((double)s.nb.got_bytes, (double)key_value(sb, "delivered_bytes="));
    Stats sa2{};
    s.a->fill_stats(sa2);
    TEST_ASSERT_EQUAL(0, sa2.rate_down + sa2.rate_up + sa2.rate_up_failed + sa2.rate_revert);
    TEST_ASSERT_EQUAL(0, sa2.chan_interference + sa2.chan_survey_better);
}

// --- simulator signal model ---
namespace {
SimAir bare_air() { return SimAir(ChannelSim(1, 0, 0, 0, 0), ChannelSim(2, 0, 0, 0, 0), MacTiming{}); }

// Sends n data packets from side 0 in bursts of 10; returns {crc_ok, crc_fail} seen by side 1.
std::pair<int, int> send_data(SimAir& air, int n, std::vector<RxPacket>* keep = nullptr) {
    static uint8_t pkt[kDataLen];
    memset(pkt, 0, sizeof pkt);
    pkt[0] = 0x40;
    const uint8_t* ptrs[10];
    uint8_t lens[10];
    for (int i = 0; i < 10; i++) { ptrs[i] = pkt; lens[i] = kDataLen; }
    int ok = 0, bad = 0;
    for (int i = 0; i < n / 10; i++) {
        air.radio(0).tx_burst(ptrs, lens, 10);
        air.advance_to(air.now() + 1000);
        RxPacket p;
        while (air.radio(1).read_rx(p)) {
            (p.crc_ok ? ok : bad)++;
            if (keep) keep->push_back(p);
        }
    }
    return {ok, bad};
}
}  // namespace

static void test_step_mismatch_never_links() {
    Sim s(0, 0, 0);
    s.b->set_fixed_step(3, timing_for_step(3, 0));    // a at step 0, b at step 3
    s.run(3000000, nullptr, nullptr);
    TEST_ASSERT_FALSE(s.a->mac().link_up());
    TEST_ASSERT_FALSE(s.b->mac().link_up());
}

static void test_margin_loss_curve() {
    SimAir air = bare_air();
    air.set_path_loss_db(0, 100.5);                   // -100.5 dBm at step 0: margin -0.5 dB
    auto r = send_data(air, 4000);
    printf("margin -0.5 dB: %d/4000 arrived\n", r.first);
    TEST_ASSERT_TRUE(r.first >= 1600 && r.first <= 2400);
    SimAir strong = bare_air();                       // default -70 dBm: nothing lost
    TEST_ASSERT_EQUAL(4000, send_data(strong, 4000).first);
    SimAir slow = bare_air();
    slow.set_path_loss_db(0, 100.5);
    slow.radio(0).set_step(3);
    slow.radio(1).set_step(3);                        // -106 dBm sensitivity: margin 5.5 dB
    TEST_ASSERT_TRUE(send_data(slow, 4000).first >= 3990);
}

static void test_interferer_gives_crc_fail_at_true_rssi() {
    SimAir air = bare_air();
    air.set_interferer(2460, 1, -75, 1.0);            // at side 1 only, always on
    std::vector<RxPacket> got;
    auto r = send_data(air, 200, &got);
    TEST_ASSERT_EQUAL(0, r.first);
    TEST_ASSERT_EQUAL(200, r.second);
    for (auto& p : got) TEST_ASSERT_EQUAL_INT8(-70, p.rssi);
    TEST_ASSERT_EQUAL_INT8(-75, air.radio(1).noise_rssi());
    TEST_ASSERT_EQUAL_INT8(-100, air.radio(0).noise_rssi());
    air.radio(0).set_step(3);
    TEST_ASSERT_EQUAL_INT8(-109, air.radio(0).noise_rssi());   // narrower bandwidth reads quieter
}

static void test_prop_delay_28km_links() {
    Sim ref(0, 0, 0, 0, 0);
    Source s0(1, 500);
    ref.run(30000000, &s0, nullptr);
    Sim s(0, 0, 0, 0, 93);
    s.air.set_prop_delay_us(93);
    Source s1(1, 500);
    s.run(30000000, &s1, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    double k0 = kbps(ref.nb.got_bytes, 30000000), k = kbps(s.nb.got_bytes, 30000000);
    printf("goodput prop 0: %.0f kbps, prop 93 us: %.0f kbps\n", k0, k);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, s1.sent));
    TEST_ASSERT_EQUAL_UINT32(0, st.abandoned);
    TEST_ASSERT_TRUE(k >= 0.97 * k0);
}


// --- link-wide rate ladder (spec 5.9) ---
static void test_fast_climb_survives_first_link_channel_move() {
    // Bench 2026-12-18: after a rebuild the link moved off the rendezvous channel and
    // then climbed one step per 10 s instead of jumping to step 0.
    Sim s(0, 0, 0, -1);
    Source src(32, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);
    s.a->seed_noise(2420, kQuietNoiseDbm - 10);
    s.air.set_noise(2420, kQuietNoiseDbm - 10);
    TEST_ASSERT_TRUE(s.run_until_step(0, 5000000, &src));
    printf("fast climb with channel move: step 0 after %.2f s on %u, rate ups %u\n", s.air.now() / 1e6,
           s.a->current_freq(), (unsigned)s.a->rate_ups());
    TEST_ASSERT_EQUAL_UINT16(2420, s.a->current_freq());
    TEST_ASSERT_EQUAL(1, s.a->rate_ups());
}

static void test_decision_during_pending_switch_is_not_lost() {
    // Bench 2026-12-18: the first-link channel move was still pending when the policy
    // made its fast-climb decision; the Link dropped the decision but the policy had
    // already used up the fast climb, so the link climbed one step per 10 s.
    Sim s(0, 0, 0, -1);
    Source src(35, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);
    s.a->seed_noise(2420, kQuietNoiseDbm - 10);
    s.air.set_noise(2420, kQuietNoiseDbm - 10);
    while (!s.a->switch_pending() && s.air.now() < 5000000) s.run(s.air.now() + 1000, &src, nullptr);
    TEST_ASSERT_TRUE(s.a->switch_pending());
    TEST_ASSERT_EQUAL(kSlowestStep, s.a->step());
    s.air.drop_next_ctrl(1, 8);                        // the echo is late: the switch stays pending
    const bool ok = s.run_until_step(0, s.air.now() + 5000000, &src);
    printf("pending switch: step %d after %.2f s on %u, rate ups %u\n", s.a->step(), s.air.now() / 1e6,
           s.a->current_freq(), (unsigned)s.a->rate_ups());
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL(1, s.a->rate_ups());
}

static void test_fast_climb_after_both_boards_rebuild_apart() {
    // Bench 2026-12-18: `rtest` rebuilt the slave's link, then 2 s later the master's;
    // the master then climbed one step per 10 s.
    Sim s(0, 0, 0, -1);
    Source src(33, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 5000000, &src, nullptr);
    s.restart_b(0x3333);
    s.run(s.air.now() + 2000000, nullptr, nullptr);
    s.restart_a(0x4444);
    const int64_t t0 = s.air.now();
    const bool ok = s.run_until_step(0, t0 + 6000000, nullptr);
    printf("rebuild apart: step %d/%d after %.2f s, rate ups %u, link %d\n", s.a->step(), s.b->step(),
           (s.air.now() - t0) / 1e6, (unsigned)s.a->rate_ups(), (int)s.a->mac().link_up());
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL(1, s.a->rate_ups());
}

static void test_fast_climb_after_rebuild_apart_auto_roles() {
    // As on the bench: both boards `role auto`; the slave's link rebuilds first and acts
    // as master alone, then the winning board's link rebuilds 2 s later.
    Sim s(0, 0, 0, -1);
    s.a.reset(s.make(0, Role::AUTO, 10, 0x1111, &s.na));
    s.b.reset(s.make(1, Role::AUTO, 20, 0x2222, &s.nb));
    Source src(34, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 5000000, &src));
    s.run(s.air.now() + 5000000, &src, nullptr);
    s.air.radio(1).flush();
    s.b.reset(s.make(1, Role::AUTO, 20, 0x3333, &s.nb));
    s.run(s.air.now() + 2000000, nullptr, nullptr);
    s.restart_a(0x4444, Role::AUTO);
    const int64_t t0 = s.air.now();
    const bool ok = s.run_until_step(0, t0 + 8000000, nullptr);
    printf("rebuild apart (auto): step %d/%d after %.2f s, rate ups %u, roles %d/%d\n", s.a->step(), s.b->step(),
           (s.air.now() - t0) / 1e6, (unsigned)s.a->rate_ups(), (int)s.a->mac().role(), (int)s.b->mac().role());
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL(1, s.a->rate_ups());
}

static void test_strong_signal_climbs_to_step0_and_stays() {
    Sim s(0, 0, 0, -1);
    Source src(31, 500);
    TEST_ASSERT_EQUAL(kSlowestStep, s.a->step());
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    printf("strong: at step 0 after %.2f s\n", s.air.now() / 1e6);
    const uint32_t changes = s.a->rate_ups() + s.a->rate_downs();
    s.run(s.air.now() + 600000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_EQUAL(changes, s.a->rate_ups() + s.a->rate_downs());
    TEST_ASSERT_TRUE(s.both_at(0));
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_margin_drop_steps_down_no_loss() {
    Sim s(0, 0, 0, -1);
    Source src(32, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    s.path_loss(98);                                   // margin 2 dB at step 0
    const int64_t t0 = s.air.now();
    while (s.air.now() < t0 + 2000000 && !(s.a->step() >= 1 && s.b->step() >= 1))
        s.run(s.air.now() + 10000, &src, nullptr);
    printf("margin drop: step %d/%d after %.2f s\n", s.a->step(), s.b->step(), (s.air.now() - t0) / 1e6);
    TEST_ASSERT_TRUE(s.a->step() >= 1 && s.b->step() >= 1);
    s.run(s.air.now() + 5000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
}

static void test_margin_return_climbs_with_at_most_one_failed_trial_per_step() {
    Sim s(0, 0, 0, -1);
    Source src(33, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    s.path_loss(98);
    s.run(s.air.now() + 20000000, &src, nullptr);
    TEST_ASSERT_TRUE(s.a->step() >= 1);
    s.path_loss(70);
    // A step lost soon after climbing into it waits for ten minutes of margin history.
    TEST_ASSERT_TRUE(s.run_until_step(0, s.air.now() + 700000000, nullptr));
    printf("margin return: back at step 0 at %.0f s, failed trials %u\n", s.air.now() / 1e6,
           (unsigned)s.a->rate_up_fails());
    TEST_ASSERT_TRUE(s.a->rate_up_fails() <= 1);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_climb_that_loses_the_link_counts_as_failed() {
    // Review 2026-12-18: the fall-back to the slowest step cleared the trial before the
    // policy saw it, so a dead faster step was retried every ~30 s with no hold-off.
    Sim s(0, 0, 0, -1);
    s.air.set_dead_step(1, 0);            // the slave cannot be heard at step 0
    Source src(33, 500);
    s.run(s.air.now() + 300000000, &src, nullptr);   // 5 min
    printf("dead step 0: fallbacks %u, failed trials %u\n", (unsigned)s.a->rate_fallbacks(),
           (unsigned)s.a->rate_up_fails());
    TEST_ASSERT_TRUE(s.a->rate_up_fails() >= 1);
    // Hold-off doubles from 60 s: at most 3 tries in 5 min (0, 60, 180 s).
    TEST_ASSERT_TRUE(s.a->rate_fallbacks() <= 3);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_v1_peer_is_counted_while_unlinked() {
    // Review 2026-12-18: a v1 board beacons at 1.3 Mbaud (step 0) while v2 rendezvous
    // listens at step 3, so neither hears the other and pkt_unknown stayed 0. A v2
    // board that is not linked must listen at step 0 now and then and count it.
    Sim s(0, 0, 0, -1);
    SimRadio& v1 = s.air.radio(1);
    v1.set_step(0);
    v1.set_freq(2460);
    uint8_t beacon[41] = {0x00};                    // v1 control: type CONTROL, version byte 1
    beacon[1] = 1;
    const uint8_t* pk[1] = {beacon};
    const uint8_t len[1] = {41};
    int64_t next_beacon = 0;
    Link& a = *s.a;
    while (s.air.now() < 20000000) {
        int64_t t = a.next_deadline_us();
        if (next_beacon < t) t = next_beacon;
        if (s.air.radio(0).next_arrival() < t) t = s.air.radio(0).next_arrival();
        s.air.advance_to(t);
        if (s.air.now() >= next_beacon) {
            v1.tx_burst(pk, len, 1);
            next_beacon = s.air.now() + 50000;
            v1.flush();
        }
        if (s.air.radio(0).next_arrival() <= s.air.now()) a.on_radio_event(s.air.now());
        if (a.next_deadline_us() <= s.air.now()) a.on_tick(s.air.now());
    }
    Stats st{};
    a.fill_stats(st);
    printf("v1 peer: pkt_unknown %u\n", (unsigned)st.pkt_unknown);
    TEST_ASSERT_TRUE(st.pkt_unknown >= 2);
    TEST_ASSERT_FALSE(a.mac().link_up());
}

static void test_interferer_moves_channel_not_rate() {
    Sim s(0, 0, 0, -1);
    Source src(34, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);   // all known, equal
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    TEST_ASSERT_EQUAL_UINT16(2460, s.a->current_freq());
    const uint32_t downs = s.a->rate_downs();
    s.air.set_interferer(2460, 1, -70, 0.5);           // Wi-Fi-like, heard by the slave only
    s.run(s.air.now() + 10000000, &src, nullptr);
    printf("interferer: now on %u/%u, step %d, rate downs +%u, fallbacks %u/%u, switches %u/%u, "
           "chan reverts %u, chan fallbacks %u/%u\n", s.a->current_freq(), s.air.radio(1).freq(), s.a->step(),
           (unsigned)(s.a->rate_downs() - downs), (unsigned)s.a->rate_fallbacks(), (unsigned)s.b->rate_fallbacks(),
           (unsigned)s.a->chan_switches(), (unsigned)s.b->chan_switches(), (unsigned)s.b->chan_reverts(),
           (unsigned)s.a->chan_fallbacks(), (unsigned)s.b->chan_fallbacks());
    TEST_ASSERT_NOT_EQUAL(2460, s.a->current_freq());
    TEST_ASSERT_EQUAL_UINT16(s.air.radio(0).freq(), s.air.radio(1).freq());
    TEST_ASSERT_EQUAL(downs, s.a->rate_downs());
    TEST_ASSERT_TRUE(s.both_at(0));
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

static void test_fade_on_clean_channel_steps_down_no_move() {
    Sim s(0, 0, 0, -1);
    Source src(35, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);
    s.path_loss(90);                                   // margin 10 dB at step 0
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    s.path_loss(98);                                   // +8 dB fade for 20 s
    s.run(s.air.now() + 20000000, &src, nullptr);
    s.path_loss(90);
    s.run(s.air.now() + 5000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("fade: rate downs %u, channel switches %u\n", (unsigned)s.a->rate_downs(),
           (unsigned)s.a->chan_switches());
    TEST_ASSERT_TRUE(s.a->rate_downs() >= 1);
    TEST_ASSERT_EQUAL(0, s.a->chan_switches());
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_missed_rate_announce_reverts_link_stays_up() {
    Sim s(0, 0, 0, -1);
    Source src(36, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    s.a->set_rate_pin(2);
    const int64_t t0 = s.air.now();
    // Stop right after the master's first announcing burst, before the slave answers it.
    while (!s.a->switch_pending() && s.air.now() < t0 + 2000000) s.run(s.air.now() + 1, &src, nullptr);
    TEST_ASSERT_TRUE(s.a->switch_pending());
    s.air.channel(1).set_loss(1.0);                    // the slave's echoes never arrive
    s.run(s.air.now() + 120000, &src, nullptr);
    s.air.channel(1).set_loss(0.0);
    s.run(s.air.now() + 5000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("missed announce: slave rate reverts %u, steps %d/%d, fallbacks %u/%u\n",
           (unsigned)s.b->rate_reverts(), s.a->step(), s.b->step(), (unsigned)s.a->rate_fallbacks(),
           (unsigned)s.b->rate_fallbacks());
    TEST_ASSERT_TRUE(s.b->rate_reverts() >= 1);
    TEST_ASSERT_TRUE(s.both_at(2));
    TEST_ASSERT_EQUAL(0, s.a->rate_fallbacks() + s.b->rate_fallbacks());
    TEST_ASSERT_EQUAL(0, s.a->chan_fallbacks() + s.b->chan_fallbacks());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_lost_at_step0_both_slowest_within_1s() {
    Sim s(0, 0, 0, -1);
    Source src(37, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    const int64_t t0 = s.air.now();
    s.air.channel(0).set_loss(1.0);
    s.air.channel(1).set_loss(1.0);
    s.run(t0 + 400000, &src, nullptr);
    s.air.channel(0).set_loss(0.0);
    s.air.channel(1).set_loss(0.0);
    TEST_ASSERT_TRUE(s.run_until_step(kSlowestStep, t0 + 1000000, &src));
    printf("blackout: both slowest after %.2f s\n", (s.air.now() - t0) / 1e6);
    s.run(s.air.now() + 4000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_EQUAL(0, s.a->chan_fallbacks());
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_drifting_margin_under_6_changes_per_hour() {
    Sim s(0, 0, 0, -1);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, nullptr));
    const uint32_t c0 = s.a->rate_ups() + s.a->rate_downs();
    const int64_t t0 = s.air.now();
    // Signal 4 dB either side of the step-0 step-down boundary (margin 3 dB), 10 min period.
    for (int sec = 0; sec < 3600; sec++) {
        s.path_loss(97 - 4 * std::sin(2 * 3.14159265 * sec / 600.0));
        s.run(t0 + (int64_t)(sec + 1) * 1000000, nullptr, nullptr);
    }
    const uint32_t changes = s.a->rate_ups() + s.a->rate_downs() - c0;
    printf("drift 1 h: %u rate changes, failed trials %u\n", (unsigned)changes, (unsigned)s.a->rate_up_fails());
    TEST_ASSERT_TRUE(changes < 6);
    TEST_ASSERT_TRUE(s.a->mac().link_up());
}

static void test_rate_change_during_stall_no_loss() {
    Sim s(0, 0, 0, -1);
    Source src(38, 500);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 6000000, &src, nullptr);
    s.nb.refuse_until = s.air.now() + 3000000;         // receiver host stalls 3 s
    s.run(s.air.now() + 1000000, &src, nullptr);
    s.a->set_rate_pin(2);                              // forced step change mid-stall
    s.run(s.air.now() + 8000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("stall + rate change: steps %d/%d, abandoned %u\n", s.a->step(), s.b->step(), (unsigned)st.abandoned);
    TEST_ASSERT_TRUE(s.both_at(2));
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_peer_restart_at_step2_relinks() {
    Sim s(0, 0, 0, -1);
    Source src(39, 500);
    s.a->set_rate_pin(2);
    TEST_ASSERT_TRUE(s.run_until_step(2, 5000000, &src));
    s.run(s.air.now() + 3000000, &src, nullptr);
    s.restart_b(0x3333);
    const int64_t t0 = s.air.now();
    while (s.air.now() < t0 + 5000000 && !(s.a->mac().link_up() && s.b->mac().link_up()))
        s.run(s.air.now() + 10000, &src, nullptr);
    printf("restart at step 2: link up after %.2f s\n", (s.air.now() - t0) / 1e6);
    TEST_ASSERT_TRUE(s.b->mac().link_up());
    TEST_ASSERT_TRUE(s.run_until_step(2, t0 + 8000000, &src));
    s.run(s.air.now() + 3000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    TEST_ASSERT_EQUAL(0, st.abandoned);
    // No acknowledged loss: at most the record cut by the restart, and it is counted
    // (re-sent duplicates of records the old peer had not acknowledged are allowed).
    const size_t missing = missing_before_highest(s.nb.got, src.sent);
    TEST_ASSERT_TRUE(missing <= 1);
    TEST_ASSERT_TRUE(missing <= st.sdu_drop_restart);   // every loss is counted
}

static void test_slave_pin_is_ignored() {
    Sim s(0, 0, 0, -1);
    Source src(40, 500);
    s.b->set_rate_pin(1);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.run(s.air.now() + 20000000, &src, nullptr);
    TEST_ASSERT_TRUE(s.both_at(0));
}

// --- survey slots (spec 5.4) ---
static void test_survey_covers_all_channels_in_45s_both_ends() {
    Sim s(0, 0, 0);
    s.run(45000000, nullptr, nullptr);
    int missing[2] = {0, 0};
    float avg, peak;
    for (uint16_t f = ChanScores::kFirst; f <= ChanScores::kLast; f += ChanScores::kStep)
        for (int end = 0; end < 2; end++)
            if (!s.a->scores().end_noise(f, end, 0, avg, peak)) missing[end]++;
    printf("survey 45 s: %u slots, channels missing master %d slave %d\n", (unsigned)s.a->survey_count(),
           missing[0], missing[1]);
    TEST_ASSERT_EQUAL(0, missing[0]);
    TEST_ASSERT_EQUAL(0, missing[1]);
    TEST_ASSERT_TRUE(s.b->survey_count() > 0);
}

static void test_survey_costs_under_2_percent_goodput() {
    Sim on(0, 0, 0), off(0, 0, 0);
    off.a->set_survey_enabled(false);
    off.b->set_survey_enabled(false);
    Source s1(41, 500), s2(41, 500);
    on.run(60000000, &s1, nullptr);
    off.run(60000000, &s2, nullptr);
    const double ratio = (double)on.nb.got_bytes / (double)off.nb.got_bytes;
    printf("survey cost: %.0f vs %.0f kbps (%.2f %%), %u slots\n", kbps(on.nb.got_bytes, 60000000),
           kbps(off.nb.got_bytes, 60000000), 100.0 * (1 - ratio), (unsigned)on.a->survey_count());
    TEST_ASSERT_TRUE(on.a->survey_count() >= 100);
    TEST_ASSERT_EQUAL(0, off.a->survey_count());
    TEST_ASSERT_TRUE(ratio >= 0.98);
    TEST_ASSERT_TRUE(exact_prefix(on.nb.got, s1.sent));
}

static void test_survey_waits_for_pending_switch() {
    Sim s(0, 0, 0);
    Source src(42, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, -90);
    s.a->seed_noise(2420, -100);                       // forces a move off the rendezvous channel
    int pending_samples = 0;
    for (int64_t t = 1000; t <= 5000000; t += 1000) {
        s.run(t, &src, nullptr);
        if (s.a->switch_pending() || s.b->switch_pending()) pending_samples++;
    }
    printf("survey vs switch: switches %u, pending samples %d, slots %u/%u, conflicts %u/%u\n",
           (unsigned)s.a->chan_switches(), pending_samples, (unsigned)s.a->survey_count(),
           (unsigned)s.b->survey_count(), (unsigned)s.a->survey_conflicts(), (unsigned)s.b->survey_conflicts());
    TEST_ASSERT_TRUE(s.a->chan_switches() >= 1);
    TEST_ASSERT_TRUE(pending_samples > 0);
    TEST_ASSERT_TRUE(s.a->survey_count() > 0);
    TEST_ASSERT_EQUAL(0, s.a->survey_conflicts() + s.b->survey_conflicts());
}

static void test_missed_survey_announce_costs_only_a_sample() {
    Sim s(0, 0, 0);
    Source src(43, 500);
    s.run(2000000, &src, nullptr);
    for (int k = 0; k < 5; k++) {
        while (!s.a->survey_armed()) s.run(s.air.now() + 1000, &src, nullptr);
        s.air.drop_next_ctrl(0, 3);                    // the slave misses the slot's whole announcement
        s.run(s.air.now() + 600000, &src, nullptr);
    }
    s.run(s.air.now() + 3000000, &src, nullptr);
    Stats st{};
    s.a->fill_stats(st);
    printf("missed survey announce: slots master %u, slave %u\n", (unsigned)s.a->survey_count(),
           (unsigned)s.b->survey_count());
    TEST_ASSERT_TRUE(s.b->survey_count() < s.a->survey_count());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_EQUAL(0, st.abandoned);
    TEST_ASSERT_TRUE(exact_prefix(s.nb.got, src.sent));
}

static void test_survey_finds_quiet_channel_for_move() {
    Sim s(0, 0, 0);
    Source src(44, 500);
    s.air.set_noise(2430, -110);                       // one quiet channel; the rest read -100
    s.run(50000000, &src, nullptr);                    // surveys cover every channel
    TEST_ASSERT_EQUAL_UINT16(2460, s.a->current_freq());
    s.air.set_interferer(2460, -1, -70, 0.5);          // Wi-Fi-like at both ends
    s.run(s.air.now() + 15000000, &src, nullptr);
    printf("survey move: now on %u/%u\n", s.a->current_freq(), s.air.radio(1).freq());
    TEST_ASSERT_EQUAL_UINT16(2430, s.a->current_freq());
    TEST_ASSERT_EQUAL_UINT16(2430, s.air.radio(1).freq());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

static bool in_list(uint16_t f, std::initializer_list<uint16_t> l) {
    for (uint16_t x : l) if (x == f) return true;
    return false;
}

static void test_link_stays_in_allowed_channels() {
    Sim s(0, 0, 0);
    const uint64_t allowed = (1ULL << 19) | (1ULL << 29) | (1ULL << 34);   // 2440, 2460, 2470
    s.a->set_allowed(allowed);
    s.b->set_allowed(allowed);
    Source src(45, 500);
    s.air.set_noise(2430, -110);                       // the quietest channel lies outside the list
    s.air.set_noise(2440, -95);
    s.air.set_noise(2470, -95);
    bool stayed = true;
    auto run_checked = [&](int64_t until) {
        while (s.air.now() < until) {
            s.run(s.air.now() + 10000, &src, nullptr);
            for (int i = 0; i < 2; i++)
                if (!in_list(s.air.radio(i).freq(), {2440, 2460, 2470})) stayed = false;
        }
    };
    run_checked(50000000);
    s.air.set_interferer(2460, -1, -70, 0.5);          // Wi-Fi-like at both ends
    run_checked(s.air.now() + 15000000);
    printf("allowed list: now on %u/%u, switches %u\n", s.a->current_freq(), s.air.radio(1).freq(),
           (unsigned)s.a->chan_switches());
    TEST_ASSERT_TRUE(stayed);
    TEST_ASSERT_TRUE(in_list(s.a->current_freq(), {2440, 2470}));   // still moved off the interference
    TEST_ASSERT_EQUAL_UINT16(s.air.radio(0).freq(), s.air.radio(1).freq());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

static void test_slave_refuses_forbidden_switch() {
    Sim s(0, 0, 0, -1);
    s.b->set_allowed(1ULL << 29);                      // slave: 2460 only; master: all
    Source src(46, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.air.set_interferer(2460, 1, -70, 0.5);           // the master wants to move away
    bool stayed = true;
    const int64_t until = s.air.now() + 20000000;
    while (s.air.now() < until) {
        s.run(s.air.now() + 10000, &src, nullptr);
        if (s.air.radio(0).freq() != 2460 || s.air.radio(1).freq() != 2460) stayed = false;
    }
    Stats st{};
    s.a->fill_stats(st);
    printf("refused switch: on %u/%u, sw_refused %u, step %d\n", s.air.radio(0).freq(),
           s.air.radio(1).freq(), (unsigned)st.sw_refused, s.a->step());
    TEST_ASSERT_TRUE(stayed);
    TEST_ASSERT_TRUE(st.sw_refused >= 1);
    TEST_ASSERT_TRUE(st.sw_refused <= 2);              // the master learns, it does not keep asking
    TEST_ASSERT_EQUAL_UINT32(0, st.rate_refused);      // channel give-ups are not counted as rate ones
    TEST_ASSERT_EQUAL(0, s.b->chan_switches());
    s.a->set_rate_pin(2);                              // later switches are not blocked
    TEST_ASSERT_TRUE(s.run_until_step(2, s.air.now() + 5000000, &src));
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(in_order_subsequence(s.nb.got, src.sent));
}

// The slave widens its list without a restart (same session), then the link drops and
// comes back: the master must not keep the old, narrower set it learned from refusals.
static void test_master_relearns_after_link_loss() {
    Sim s(0, 0, 0, -1);
    s.b->set_allowed(1ULL << 29);                      // slave: 2460 only
    Source src(47, 500);
    for (uint16_t f = 2402; f <= 2480; f += 2) s.a->seed_noise(f, kQuietNoiseDbm);
    TEST_ASSERT_TRUE(s.run_until_step(0, 3000000, &src));
    s.air.set_interferer(2460, 1, -70, 0.5);
    s.run(s.air.now() + 20000000, &src, nullptr);      // the master learns "2460 only"
    TEST_ASSERT_EQUAL_UINT16(2460, s.air.radio(0).freq());
    s.b->set_allowed(kChanAll);                        // widened, no restart
    s.air.channel(0).set_loss(1.0);
    s.air.channel(1).set_loss(1.0);
    s.run(s.air.now() + 10000000, &src, nullptr);      // long enough for the link to drop
    TEST_ASSERT_FALSE(s.a->mac().link_up());
    s.air.channel(0).set_loss(0.0);
    s.air.channel(1).set_loss(0.0);
    s.run(s.air.now() + 30000000, &src, nullptr);
    printf("relearn: on %u/%u\n", s.air.radio(0).freq(), s.air.radio(1).freq());
    TEST_ASSERT_TRUE(s.a->mac().link_up() && s.b->mac().link_up());
    TEST_ASSERT_TRUE(s.air.radio(0).freq() != 2460);   // moved off the interference again
    TEST_ASSERT_EQUAL_UINT16(s.air.radio(0).freq(), s.air.radio(1).freq());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_link_stays_in_allowed_channels);
    RUN_TEST(test_slave_refuses_forbidden_switch);
    RUN_TEST(test_master_relearns_after_link_loss);
    RUN_TEST(test_step_mismatch_never_links);
    RUN_TEST(test_margin_loss_curve);
    RUN_TEST(test_interferer_gives_crc_fail_at_true_rssi);
    RUN_TEST(test_prop_delay_28km_links);
    RUN_TEST(test_strong_signal_climbs_to_step0_and_stays);
    RUN_TEST(test_margin_drop_steps_down_no_loss);
    RUN_TEST(test_margin_return_climbs_with_at_most_one_failed_trial_per_step);
    RUN_TEST(test_climb_that_loses_the_link_counts_as_failed);
    RUN_TEST(test_v1_peer_is_counted_while_unlinked);
    RUN_TEST(test_interferer_moves_channel_not_rate);
    RUN_TEST(test_fast_climb_survives_first_link_channel_move);
    RUN_TEST(test_fast_climb_after_both_boards_rebuild_apart);
    RUN_TEST(test_decision_during_pending_switch_is_not_lost);
    RUN_TEST(test_fast_climb_after_rebuild_apart_auto_roles);
    RUN_TEST(test_fade_on_clean_channel_steps_down_no_move);
    RUN_TEST(test_missed_rate_announce_reverts_link_stays_up);
    RUN_TEST(test_lost_at_step0_both_slowest_within_1s);
    RUN_TEST(test_drifting_margin_under_6_changes_per_hour);
    RUN_TEST(test_rate_change_during_stall_no_loss);
    RUN_TEST(test_peer_restart_at_step2_relinks);
    RUN_TEST(test_slave_pin_is_ignored);
    RUN_TEST(test_survey_covers_all_channels_in_45s_both_ends);
    RUN_TEST(test_survey_costs_under_2_percent_goodput);
    RUN_TEST(test_survey_waits_for_pending_switch);
    RUN_TEST(test_missed_survey_announce_costs_only_a_sample);
    RUN_TEST(test_survey_finds_quiet_channel_for_move);
    RUN_TEST(test_one_way_goodput_at_least_500kbps);
    RUN_TEST(test_bidirectional_both_progress);
    RUN_TEST(test_slave_reports_margin_and_loss);
    RUN_TEST(test_damage_past_radio_crc_never_loses_sdus);
    RUN_TEST(test_5pct_burst_loss_exact_delivery);
    RUN_TEST(test_peer_restart_recovers);
    RUN_TEST(test_local_rebuild_resumes_both_ways);
    RUN_TEST(test_peer_restart_keeps_queued_data);
    RUN_TEST(test_state_reports_required_keys);
    RUN_TEST(test_receiver_host_stall_no_loss);
    RUN_TEST(test_burst_us_matches_packets_sent);
    RUN_TEST(test_lone_lost_segment_retransmitted_master);
    RUN_TEST(test_lone_lost_segment_retransmitted_slave);
    RUN_TEST(test_idle_beacon_rate);
    RUN_TEST(test_idle_beacon_rate_slave_silent);
    RUN_TEST(test_link_moves_off_bad_channel);
    RUN_TEST(test_switch_command_lost_both_rejoin_via_rendezvous);
    RUN_TEST(test_dead_new_channel_both_return_via_rendezvous);
    RUN_TEST(test_short_outage_no_loss);
    RUN_TEST(test_outage_near_give_up_age_no_loss);
    RUN_TEST(test_outage_past_link_down_no_loss);
    RUN_TEST(test_ten_minutes_clean_no_stall);
    RUN_TEST(test_ten_minutes_lossy_no_stall);
    return UNITY_END();
}
