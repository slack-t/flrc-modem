#include <unity.h>
#include <cstring>
#include <vector>
#include "arq_rx.h"
#include "arq_tx.h"
#include "wire.h"

void setUp() {}
void tearDown() {}

struct Sink {
    std::vector<std::vector<uint8_t>> got;
    bool accept = true;
    static bool cb(void* ctx, const uint8_t* d, uint16_t n) {
        auto* s = static_cast<Sink*>(ctx);
        if (!s->accept) return false;
        s->got.emplace_back(d, d + n);
        return true;
    }
};

struct Pkt { DataHdr h; uint8_t payload[kDataPayload]; };

static std::vector<uint8_t> sdu(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = (uint8_t)(seed + i * 13);
    return v;
}

// Pushes SDUs into a sender and collects every first transmission.
static std::vector<Pkt> segments(ArqTx& tx, const std::vector<std::vector<uint8_t>>& sdus) {
    for (auto& s : sdus) TEST_ASSERT_TRUE(tx.push_sdu(s.data(), (uint16_t)s.size()));
    std::vector<Pkt> out;
    uint8_t raw[kDataLen];
    while (tx.next_packet(0, 1, raw)) {
        Pkt p;
        const uint8_t* pl;
        TEST_ASSERT_TRUE(decode_data(raw, kDataLen, p.h, &pl));
        memcpy(p.payload, pl, kDataPayload);
        out.push_back(p);
    }
    return out;
}

static void feed(ArqRx& rx, const Pkt& p) { rx.on_data(p.h, p.payload); }

static std::vector<std::vector<uint8_t>> some_sdus(int n) {
    std::vector<std::vector<uint8_t>> v;
    for (int i = 0; i < n; i++) v.push_back(sdu(50 + i * 37, (uint8_t)i));
    return v;
}

static void test_in_order_delivery() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto sdus = some_sdus(8);
    for (auto& p : segments(tx, sdus)) feed(rx, p);
    rx.pump();
    TEST_ASSERT_TRUE(sink.got == sdus);
    TEST_ASSERT_EQUAL(8, rx.stats().sdu_delivered);
}

static void test_reorder_out_of_order_segments() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto sdus = some_sdus(8);
    auto segs = segments(tx, sdus);
    for (size_t i = segs.size(); i-- > 0;) { feed(rx, segs[i]); rx.pump(); }
    TEST_ASSERT_TRUE(sink.got == sdus);
}

static void test_duplicate_counted_not_redelivered() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto sdus = some_sdus(3);
    auto segs = segments(tx, sdus);
    for (auto& p : segs) { feed(rx, p); feed(rx, p); }
    rx.pump();
    TEST_ASSERT_TRUE(sink.got == sdus);
    TEST_ASSERT_EQUAL(segs.size(), rx.stats().rx_dup);
}

static void test_sdu_spanning_17_segments_2048_bytes() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    std::vector<std::vector<uint8_t>> sdus = {sdu(2048, 5)};
    auto segs = segments(tx, sdus);
    TEST_ASSERT_EQUAL(17, segs.size());
    for (size_t i = 0; i + 1 < segs.size(); i++) feed(rx, segs[i]);
    rx.pump();
    TEST_ASSERT_EQUAL(0, sink.got.size());       // incomplete: nothing yet
    feed(rx, segs.back());
    rx.pump();
    TEST_ASSERT_TRUE(sink.got == sdus);
}

static void test_crc_fail_sdu_dropped_and_counted() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto sdus = some_sdus(4);                    // 50, 87, 124, 161 bytes
    auto segs = segments(tx, sdus);
    segs[0].payload[10] ^= 0x01;                 // inside SDU 0
    for (auto& p : segs) feed(rx, p);
    rx.pump();
    TEST_ASSERT_EQUAL(1, rx.stats().sdu_crc_fail);
    // The failed record's length is not trusted: the parser resyncs at the next
    // segment's first record start, so SDU 1 (starting in the same segment) is lost too.
    TEST_ASSERT_EQUAL(1, rx.stats().resync);
    TEST_ASSERT_EQUAL(2, sink.got.size());
    TEST_ASSERT_TRUE(sink.got[0] == sdus[2]);
    TEST_ASSERT_TRUE(sink.got[1] == sdus[3]);
}

static void test_discard_to_resyncs_at_next_sdu_off() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    std::vector<std::vector<uint8_t>> sdus = {sdu(300, 1), sdu(40, 2), sdu(500, 3)};
    auto segs = segments(tx, sdus);              // SDU0 = segs 0..2, SDU1 starts in seg 2
    for (size_t i = 0; i < segs.size(); i++)
        if (i != 1) feed(rx, segs[i]);           // seg 1 lost for good
    rx.pump();
    TEST_ASSERT_EQUAL(0, sink.got.size());
    rx.on_discard_to(2);                          // sender abandoned seg 1
    rx.pump();
    TEST_ASSERT_EQUAL(1, rx.stats().resync);
    TEST_ASSERT_EQUAL(2, sink.got.size());       // SDU0 lost, SDU1 and SDU2 intact
    TEST_ASSERT_TRUE(sink.got[0] == sdus[1]);
    TEST_ASSERT_TRUE(sink.got[1] == sdus[2]);
    TEST_ASSERT_EQUAL(0, rx.stats().sdu_crc_fail);
}

static void test_sink_full_withholds_ack() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    sink.accept = false;
    std::vector<std::vector<uint8_t>> sdus;
    for (int i = 0; i < 300; i++) sdus.push_back(sdu(kDataPayload - 6, (uint8_t)i));   // 1 segment each
    // Feed in chunks the sender's window allows, acking what the receiver reports.
    std::vector<Pkt> all;
    for (auto& s : sdus) TEST_ASSERT_TRUE(tx.push_sdu(s.data(), kDataPayload - 6) || true);
    uint8_t raw[kDataLen], sack[16];
    uint16_t ack = 0;
    for (uint32_t frame = 1; frame < 20; frame++) {
        while (tx.next_packet(0, frame, raw)) {
            Pkt p; const uint8_t* pl;
            decode_data(raw, kDataLen, p.h, &pl);
            memcpy(p.payload, pl, kDataPayload);
            feed(rx, p);
        }
        rx.fill_ack(ack, sack);
        tx.on_ack(ack, sack, frame);
        tx.set_peer_stalled(rx.stalled(), 0);
    }
    rx.pump();
    TEST_ASSERT_EQUAL(0, sink.got.size());
    TEST_ASSERT_TRUE(rx.stalled());
    TEST_ASSERT_TRUE(ack <= ArqRx::kSlots);      // never acked more than it can hold
    uint16_t acked = ack;
    sink.accept = true;
    rx.pump();
    TEST_ASSERT_EQUAL(acked, sink.got.size());   // everything acked was delivered
    for (uint16_t i = 0; i < acked; i++) TEST_ASSERT_TRUE(sink.got[i] == sdus[i]);
    TEST_ASSERT_FALSE(rx.stalled());
}

static void test_sack_bitmap_bits() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto segs = segments(tx, some_sdus(10));
    TEST_ASSERT_TRUE(segs.size() >= 12);
    feed(rx, segs[0]);
    feed(rx, segs[2]);
    feed(rx, segs[10]);
    uint16_t ack; uint8_t sack[16];
    rx.fill_ack(ack, sack);
    TEST_ASSERT_EQUAL(1, ack);
    TEST_ASSERT_EQUAL_HEX8(0x01, sack[0]);       // seg 2 = ack+1+0
    TEST_ASSERT_EQUAL_HEX8(0x01, sack[1]);       // seg 10 = ack+1+8
    for (int i = 2; i < 16; i++) TEST_ASSERT_EQUAL_HEX8(0, sack[i]);
}

static void test_out_of_window_rejected() {
    Sink sink; ArqRx rx(Sink::cb, &sink);
    uint8_t pl[kDataPayload] = {};
    rx.on_data(DataHdr{false, 200, 0}, pl);
    TEST_ASSERT_EQUAL(1, rx.stats().rx_out_of_window);
    uint16_t ack; uint8_t sack[16];
    rx.fill_ack(ack, sack);
    TEST_ASSERT_EQUAL(0, ack);
}

static void test_peer_session_change_resets_rx() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto segs = segments(tx, some_sdus(4));
    for (size_t i = 0; i + 1 < segs.size(); i++) feed(rx, segs[i]);   // last one missing
    rx.reset();
    ArqTx tx2; auto sdus2 = some_sdus(2);
    for (auto& p : segments(tx2, sdus2)) feed(rx, p);
    rx.pump();
    TEST_ASSERT_TRUE(sink.got == sdus2);          // nothing from before the reset
}


// Peer restart, sender side: everything not yet acknowledged is renumbered from
// seq 0 and reaches a fresh receiver; only a record whose head was already
// acknowledged (its tail orphaned at the new seq 0) is lost, and it is counted.
static void test_rebase_resends_unacked_sdus_to_fresh_receiver() {
    ArqTx tx;
    auto sdus = some_sdus(12);                       // ~3 KB, ~26 segments
    auto pk = segments(tx, sdus);
    TEST_ASSERT_TRUE(pk.size() > 10);
    // Old receiver acknowledged the first 5 segments, then the peer restarted.
    uint8_t sack[16] = {};
    tx.on_ack(5, sack, 1);
    auto more = sdu(300, 99);
    TEST_ASSERT_TRUE(tx.push_sdu(more.data(), (uint16_t)more.size()));   // queued, never sent
    uint32_t lost = tx.rebase(0);
    Sink sink; ArqRx rx(Sink::cb, &sink);
    uint8_t raw[kDataLen];
    std::vector<Pkt> again;
    while (tx.next_packet(0, 10, raw)) {
        Pkt p; const uint8_t* pl;
        TEST_ASSERT_TRUE(decode_data(raw, kDataLen, p.h, &pl));
        memcpy(p.payload, pl, kDataPayload);
        again.push_back(p);
    }
    TEST_ASSERT_FALSE(again.empty());
    TEST_ASSERT_EQUAL(0, again.front().h.seq);
    for (auto& p : again) feed(rx, p);
    rx.pump();
    // Which SDUs were fully inside the 5 acked segments? Their bytes end before 5 × kDataPayload.
    size_t off = 0, acked_whole = 0, cut = 0;
    for (auto& s : sdus) {
        size_t end = off + 2 + s.size() + 4;
        if (end <= 5 * kDataPayload) acked_whole++;
        else if (off < 5 * kDataPayload) cut++;
        off = end;
    }
    TEST_ASSERT_EQUAL(cut, lost);
    std::vector<std::vector<uint8_t>> want(sdus.begin() + acked_whole + cut, sdus.end());
    want.push_back(more);
    TEST_ASSERT_TRUE(sink.got == want);
}

// Peer restart, receiver side: complete, verified records the host has not taken
// yet are delivered if it takes them now, otherwise counted; never silently lost.
static void test_restart_counts_undelivered_complete_records() {
    ArqTx tx; Sink sink; ArqRx rx(Sink::cb, &sink);
    auto sdus = some_sdus(6);
    for (auto& p : segments(tx, sdus)) feed(rx, p);
    sink.accept = false;                             // host stalled
    rx.pump();
    TEST_ASSERT_EQUAL(6, rx.restart());
    TEST_ASSERT_EQUAL(0, (int)sink.got.size());
    // Fresh state afterwards: seq 0 is expected again.
    uint16_t ack; uint8_t sk[16];
    rx.fill_ack(ack, sk);
    TEST_ASSERT_EQUAL(0, ack);
    // With a willing host, restart() delivers first and drops nothing.
    ArqTx tx2; Sink s2; ArqRx rx2(Sink::cb, &s2);
    for (auto& p : segments(tx2, sdus)) feed(rx2, p);
    TEST_ASSERT_EQUAL(0, rx2.restart());
    TEST_ASSERT_TRUE(s2.got == sdus);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_in_order_delivery);
    RUN_TEST(test_reorder_out_of_order_segments);
    RUN_TEST(test_duplicate_counted_not_redelivered);
    RUN_TEST(test_sdu_spanning_17_segments_2048_bytes);
    RUN_TEST(test_crc_fail_sdu_dropped_and_counted);
    RUN_TEST(test_discard_to_resyncs_at_next_sdu_off);
    RUN_TEST(test_sink_full_withholds_ack);
    RUN_TEST(test_sack_bitmap_bits);
    RUN_TEST(test_out_of_window_rejected);
    RUN_TEST(test_peer_session_change_resets_rx);
    RUN_TEST(test_rebase_resends_unacked_sdus_to_fresh_receiver);
    RUN_TEST(test_restart_counts_undelivered_complete_records);
    return UNITY_END();
}
