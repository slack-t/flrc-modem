#include <unity.h>
#include <cstring>
#include <random>
#include <vector>
#include "arq_rx.h"
#include "arq_tx.h"
#include "channel_sim.h"
#include "wire.h"

void setUp() {}
void tearDown() {}

namespace {
struct Result {
    std::vector<std::vector<uint8_t>> sent, got;
    ArqTxStats tx;
    ArqRxStats rx;
    bool finished;
};

struct Sink {
    std::vector<std::vector<uint8_t>>* got;
    uint32_t refuse_until_step = 0;
    uint32_t step = 0;
    static bool cb(void* c, const uint8_t* d, uint16_t n) {
        auto* s = static_cast<Sink*>(c);
        if (s->step < s->refuse_until_step) return false;
        s->got->emplace_back(d, d + n);
        return true;
    }
};

// One sender, one receiver, lossy channels both ways. Each step is a 20 ms frame:
// the sender sends a control packet (discard_to) and up to 15 data packets, the
// receiver answers with its ack.
Result run(ChannelSim fwd, ChannelSim back, int nsdu, uint32_t refuse_steps = 0,
           uint32_t max_steps = 200000) {
    Result r;
    std::mt19937 rng(1234);
    for (int i = 0; i < nsdu; i++) {
        std::vector<uint8_t> s(1 + rng() % 2048);
        for (auto& b : s) b = (uint8_t)rng();
        r.sent.push_back(std::move(s));
    }
    Sink sink{&r.got, refuse_steps};
    ArqTx tx;
    ArqRx rx(Sink::cb, &sink);
    size_t pushed = 0;
    int64_t now = 0;
    uint8_t pkt[kDataLen];
    r.finished = false;
    for (uint32_t step = 1; step < max_steps; step++) {
        sink.step = step;
        now += 20000;
        while (pushed < r.sent.size() &&
               tx.push_sdu(r.sent[pushed].data(), (uint16_t)r.sent[pushed].size()))
            pushed++;
        uint8_t ctl[2] = {(uint8_t)tx.discard_to(), (uint8_t)(tx.discard_to() >> 8)};
        if (fwd.pass(ctl, sizeof ctl)) rx.on_discard_to((uint16_t)(ctl[0] | ctl[1] << 8));
        for (int i = 0; i < 15 && tx.next_packet(now, step, pkt); i++) {
            if (!fwd.pass(pkt, kDataLen)) continue;
            DataHdr h; const uint8_t* p;
            if (decode_data(pkt, kDataLen, h, &p)) rx.on_data(h, p);
        }
        rx.pump();
        uint8_t ack[19];
        uint16_t ab;
        rx.fill_ack(ab, ack + 2);
        ack[0] = (uint8_t)ab; ack[1] = (uint8_t)(ab >> 8); ack[18] = rx.stalled();
        if (back.pass(ack, sizeof ack)) {
            tx.on_ack((uint16_t)(ack[0] | ack[1] << 8), ack + 2, step);
            tx.set_peer_stalled(ack[18] != 0, now);
        }
        if (pushed == r.sent.size() && tx.queue_pkts(step) == 0 && tx.discard_to() == (uint16_t)tx.stats().tx_new &&
            step > refuse_steps) {
            rx.pump();
            r.finished = true;
            break;
        }
    }
    r.tx = tx.stats();
    r.rx = rx.stats();
    return r;
}

// Every delivered SDU equals an original, in the original order (a subsequence).
bool in_order_subsequence(const Result& r) {
    size_t j = 0;
    for (auto& g : r.got) {
        while (j < r.sent.size() && r.sent[j] != g) j++;
        if (j == r.sent.size()) return false;
        j++;
    }
    return true;
}
}  // namespace

static void test_clean_channel_exact_delivery() {
    Result r = run(ChannelSim(1, 0, 0, 0, 0), ChannelSim(2, 0, 0, 0, 0), 5000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_TRUE(r.got == r.sent);
    TEST_ASSERT_EQUAL(0, r.tx.tx_retx);
}

static void test_10pct_random_loss_exact_delivery() {
    Result r = run(ChannelSim(3, 0.10, 0, 0, 0), ChannelSim(4, 0.10, 0, 0, 0), 5000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_EQUAL(0, r.tx.abandoned);
    TEST_ASSERT_TRUE(r.got == r.sent);
}

static void test_burst_loss_exact_delivery() {
    Result r = run(ChannelSim(5, 0, 0.01, 30, 0), ChannelSim(6, 0, 0.01, 30, 0), 5000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_EQUAL(0, r.tx.abandoned);
    TEST_ASSERT_TRUE(r.got == r.sent);
}

static void test_corruption_never_delivered() {
    // Detected corruption (radio CRC catches it): behaves like loss.
    Result r = run(ChannelSim(7, 0, 0, 0, 0.02), ChannelSim(8, 0, 0, 0, 0.02), 5000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_TRUE(r.got == r.sent);
}

static void test_undetected_corruption_caught_by_sdu_crc() {
    // Corruption the radio CRC misses: the SDU CRC32 must catch it; never deliver garbage.
    ChannelSim fwd(9, 0, 0, 0, 0);
    fwd.set_undetected(0.005);
    Result r = run(fwd, ChannelSim(10, 0, 0, 0, 0), 3000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_TRUE(in_order_subsequence(r));
    TEST_ASSERT_TRUE(r.rx.sdu_crc_fail + r.rx.resync > 0);
    TEST_ASSERT_TRUE(r.got.size() < r.sent.size());
}

static void test_host_stall_no_loss() {
    Result r = run(ChannelSim(11, 0.02, 0, 0, 0), ChannelSim(12, 0.02, 0, 0, 0), 5000, 2000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_EQUAL(0, r.tx.abandoned);
    TEST_ASSERT_TRUE(r.got == r.sent);
}

static void test_extreme_loss_abandons_counted() {
    Result r = run(ChannelSim(13, 0.60, 0, 0, 0), ChannelSim(14, 0.60, 0, 0, 0), 1000);
    TEST_ASSERT_TRUE(r.finished);
    TEST_ASSERT_TRUE(in_order_subsequence(r));
    TEST_ASSERT_EQUAL(0, r.rx.sdu_crc_fail);
    if (r.got.size() < r.sent.size()) TEST_ASSERT_TRUE(r.tx.abandoned > 0);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_clean_channel_exact_delivery);
    RUN_TEST(test_10pct_random_loss_exact_delivery);
    RUN_TEST(test_burst_loss_exact_delivery);
    RUN_TEST(test_corruption_never_delivered);
    RUN_TEST(test_undetected_corruption_caught_by_sdu_crc);
    RUN_TEST(test_host_stall_no_loss);
    RUN_TEST(test_extreme_loss_abandons_counted);
    return UNITY_END();
}
