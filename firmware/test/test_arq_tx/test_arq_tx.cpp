#include <unity.h>
#include <cstring>
#include <vector>
#include "arq_tx.h"
#include "crc32.h"
#include "wire.h"

void setUp() {}
void tearDown() {}

struct Sent { DataHdr h; std::vector<uint8_t> payload; };

static bool next(ArqTx& tx, Sent& s, int64_t now = 0, uint32_t frame = 1) {
    uint8_t out[kDataLen];
    if (!tx.next_packet(now, frame, out)) return false;
    const uint8_t* p;
    TEST_ASSERT_TRUE(decode_data(out, kDataLen, s.h, &p));
    s.payload.assign(p, p + kDataPayload);
    return true;
}

static std::vector<uint8_t> bytes(size_t n, uint8_t seed) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; i++) v[i] = (uint8_t)(seed + i * 31);
    return v;
}

static void ack_upto(ArqTx& tx, uint16_t ack_base, uint32_t frame) {
    uint8_t sack[16] = {};
    tx.on_ack(ack_base, sack, frame);
}

static void test_push_rejects_0_and_2049() {
    ArqTx tx;
    auto big = bytes(2049, 1);
    TEST_ASSERT_FALSE(tx.push_sdu(big.data(), 0));
    TEST_ASSERT_FALSE(tx.push_sdu(big.data(), 2049));
    TEST_ASSERT_EQUAL(2, tx.stats().sdu_rejected_len);
    Sent s;
    TEST_ASSERT_FALSE(next(tx, s));
}

static void test_push_accepts_1_and_2048() {
    ArqTx tx;
    auto big = bytes(2048, 1);
    TEST_ASSERT_TRUE(tx.push_sdu(big.data(), 1));
    TEST_ASSERT_TRUE(tx.push_sdu(big.data(), 2048));
    TEST_ASSERT_EQUAL(0, tx.stats().sdu_rejected_len);
}

static void test_segments_fill_payload_no_padding_when_queued() {
    ArqTx tx;
    auto d = bytes(500, 7);
    size_t total = 0;
    for (int i = 0; i < 3; i++) { TEST_ASSERT_TRUE(tx.push_sdu(d.data(), 500)); total += 506; }
    std::vector<uint8_t> stream;
    Sent s;
    int pkts = 0;
    while (next(tx, s)) { stream.insert(stream.end(), s.payload.begin(), s.payload.end()); pkts++; }
    TEST_ASSERT_EQUAL((total + kDataPayload - 1) / kDataPayload, pkts);
    // First record intact at the start of the stream: len, bytes, crc32.
    TEST_ASSERT_EQUAL(500, stream[0] | stream[1] << 8);
    TEST_ASSERT_EQUAL_MEMORY(d.data(), &stream[2], 500);
    uint32_t c = crc32(d.data(), 500);
    TEST_ASSERT_EQUAL_MEMORY(&c, &stream[502], 4);
    // Second record follows directly, no padding in between.
    TEST_ASSERT_EQUAL(500, stream[506] | stream[507] << 8);
}

static void test_sdu_off_points_at_record_start() {
    ArqTx tx;
    auto d = bytes(100, 3);
    for (int i = 0; i < 3; i++) tx.push_sdu(d.data(), 100);   // records at 0, 106, 212
    Sent a, b, c;
    TEST_ASSERT_TRUE(next(tx, a));
    TEST_ASSERT_TRUE(next(tx, b));
    TEST_ASSERT_TRUE(next(tx, c));
    TEST_ASSERT_EQUAL(0, a.h.sdu_off);
    TEST_ASSERT_EQUAL(212 - kDataPayload, b.h.sdu_off);
    TEST_ASSERT_EQUAL(kSduOffNone, c.h.sdu_off);   // seg 2 (2 × payload ..) only holds the tail of record 3
    Sent none;
    TEST_ASSERT_FALSE(next(tx, none));
}

static void test_small_sdus_share_one_packet() {
    ArqTx tx;
    auto d = bytes(5, 9);
    for (int i = 0; i < 10; i++) TEST_ASSERT_TRUE(tx.push_sdu(d.data(), 5));
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s));
    TEST_ASSERT_EQUAL(0, s.h.sdu_off);
    // 10 records of 11 bytes, then zero padding (len 0 marks the pad).
    TEST_ASSERT_EQUAL(5, s.payload[99] | s.payload[100] << 8);
    TEST_ASSERT_EQUAL(0, s.payload[110] | s.payload[111] << 8);
    TEST_ASSERT_FALSE(next(tx, s));
    TEST_ASSERT_EQUAL(1, tx.stats().tx_new);
}

static void fill_segments(ArqTx& tx, int segs) {
    const uint16_t n = kDataPayload - 6;        // record = n + 6 = exactly one segment per SDU
    auto d = bytes(n, 1);
    for (int i = 0; i < segs; i++) TEST_ASSERT_TRUE(tx.push_sdu(d.data(), n));
}

static void test_retx_on_sack_gap() {
    ArqTx tx;
    fill_segments(tx, 4);
    Sent s;
    for (int i = 0; i < 4; i++) { TEST_ASSERT_TRUE(next(tx, s, 0, 1)); TEST_ASSERT_EQUAL(i, s.h.seq); }
    uint8_t sack[16] = {0x01};                  // seq 3 received, 2 missing
    tx.on_ack(2, sack, 1);
    TEST_ASSERT_TRUE(next(tx, s, 0, 2));
    TEST_ASSERT_EQUAL(2, s.h.seq);
    TEST_ASSERT_EQUAL(1, tx.stats().tx_retx);
    TEST_ASSERT_FALSE(next(tx, s, 0, 2));       // 3 was acked, nothing else to send
}

static void test_retx_after_3_frames_without_coverage() {
    ArqTx tx;
    fill_segments(tx, 1);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    TEST_ASSERT_FALSE(next(tx, s, 0, 2));
    TEST_ASSERT_FALSE(next(tx, s, 0, 3));
    TEST_ASSERT_TRUE(next(tx, s, 0, 4));
    TEST_ASSERT_EQUAL(0, s.h.seq);
    TEST_ASSERT_EQUAL(1, tx.stats().tx_retx);
}

static void test_abandon_after_16_tx() {
    ArqTx tx;
    fill_segments(tx, 2);
    Sent s;
    uint32_t frame = 1;
    TEST_ASSERT_TRUE(next(tx, s, 0, frame));      // seq 0
    TEST_ASSERT_TRUE(next(tx, s, 0, frame));      // seq 1
    uint8_t sack[16] = {0x01};                    // seq 1 received, 0 never
    tx.on_ack(0, sack, frame);
    int tx0 = 1;
    while (true) {
        frame++;
        tx.on_ack(0, sack, frame);
        if (!next(tx, s, 0, frame)) break;
        TEST_ASSERT_EQUAL(0, s.h.seq);
        tx0++;
        TEST_ASSERT_TRUE(tx0 <= 16);
    }
    TEST_ASSERT_EQUAL(16, tx0);
    TEST_ASSERT_EQUAL(1, tx.stats().abandoned);
    TEST_ASSERT_EQUAL(2, tx.discard_to());        // 0 abandoned, 1 acked
}

static void test_abandon_after_2s_age() {
    ArqTx tx;
    fill_segments(tx, 1);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    TEST_ASSERT_TRUE(next(tx, s, 1000000, 4));    // retx after 3 frames
    TEST_ASSERT_FALSE(next(tx, s, 2000001, 7));   // older than 2 s: abandoned instead
    TEST_ASSERT_EQUAL(1, tx.stats().abandoned);
    TEST_ASSERT_EQUAL(1, tx.discard_to());
}

static void test_age_limit_scales_with_frame_length() {
    // Review 2026-12-18: at the slowest step (80 ms frames) a fixed 2 s age limit left
    // only ~8 attempts instead of 16. The limit keeps the step-0 ratio: 2 s per 20 ms.
    ArqTx tx;
    tx.set_frame_us(80000);
    fill_segments(tx, 1);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    TEST_ASSERT_TRUE(next(tx, s, 7000000, 4));    // 7 s old: still retried at 80 ms frames
    TEST_ASSERT_EQUAL(0, tx.stats().abandoned);
    TEST_ASSERT_FALSE(next(tx, s, 8000001, 7));   // past 8 s: abandoned
    TEST_ASSERT_EQUAL(1, tx.stats().abandoned);
    // Never below 2 s, whatever the frame.
    ArqTx fast;
    fast.set_frame_us(10000);
    fill_segments(fast, 1);
    TEST_ASSERT_TRUE(next(fast, s, 0, 1));
    TEST_ASSERT_TRUE(next(fast, s, 1900000, 4));
}

static void test_window_full_blocks_new_data() {
    ArqTx tx;
    fill_segments(tx, ArqTx::kWindow + 10);
    Sent s;
    for (size_t i = 0; i < ArqTx::kWindow; i++) TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    TEST_ASSERT_FALSE(next(tx, s, 0, 1));
    ack_upto(tx, 5, 1);
    for (int i = 0; i < 5; i++) TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    TEST_ASSERT_FALSE(next(tx, s, 0, 1));
}

static void test_seq_wraparound_65535_to_0() {
    ArqTx tx(65534);
    size_t free0 = tx.free_bytes();
    fill_segments(tx, 4);
    Sent s;
    const uint16_t want[] = {65534, 65535, 0, 1};
    for (uint16_t w : want) { TEST_ASSERT_TRUE(next(tx, s, 0, 1)); TEST_ASSERT_EQUAL(w, s.h.seq); }
    ack_upto(tx, 2, 1);
    TEST_ASSERT_EQUAL(free0, tx.free_bytes());
    TEST_ASSERT_EQUAL(2, tx.discard_to());
    TEST_ASSERT_EQUAL(0, tx.queue_pkts(1));
}

static void test_queue_counts_segment_due_for_timer_retx() {
    // An unacked segment whose retransmit timer has run out is work to do: the MAC
    // must give a slot for it even when nothing new is queued.
    ArqTx tx;
    fill_segments(tx, 1);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 10));
    TEST_ASSERT_EQUAL(0, tx.queue_pkts(10 + ArqTx::kRetxFrames - 1));   // not yet due
    TEST_ASSERT_EQUAL(1, tx.queue_pkts(10 + ArqTx::kRetxFrames));       // due
    ack_upto(tx, 1, 11);
    TEST_ASSERT_EQUAL(0, tx.queue_pkts(10 + ArqTx::kRetxFrames));       // acked: nothing
}

static void test_stream_full_rejects_without_counting() {
    ArqTx tx;
    auto d = bytes(2048, 1);
    int n = 0;
    while (tx.push_sdu(d.data(), 2048)) n++;
    TEST_ASSERT_EQUAL(ArqTx::kSegments * kDataPayload / 2054, n);
    TEST_ASSERT_EQUAL(0, tx.stats().sdu_rejected_len);
}

static void test_length_field_never_straddles_segment() {
    ArqTx tx;
    const uint16_t n = kDataPayload - 7;   // record of payload − 1 bytes leaves exactly 1 byte in seg 0
    auto d = bytes(n, 1);
    tx.push_sdu(d.data(), n);
    tx.push_sdu(d.data(), 10);
    Sent a, b;
    TEST_ASSERT_TRUE(next(tx, a));
    TEST_ASSERT_TRUE(next(tx, b));
    TEST_ASSERT_EQUAL(0, a.payload[kDataPayload - 1]);   // pad byte
    TEST_ASSERT_EQUAL(0, b.h.sdu_off);          // second record starts the next segment
    TEST_ASSERT_EQUAL(10, b.payload[0] | b.payload[1] << 8);
}

static void test_peer_stalled_freezes_abandon_and_new_data() {
    ArqTx tx;
    fill_segments(tx, 3);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 1));                  // seq 0 in flight
    tx.set_peer_stalled(true, 10000);
    uint32_t frame = 2;
    for (int64_t t = 100000; t < 10000000; t += 100000, frame++) {
        if (next(tx, s, t, frame)) TEST_ASSERT_EQUAL(0, s.h.seq);   // only retx of 0, never new data
    }
    TEST_ASSERT_EQUAL(0, tx.stats().abandoned);
    TEST_ASSERT_EQUAL(1, tx.stats().tx_new);
    tx.set_peer_stalled(false, 10000000);
    ack_upto(tx, 1, frame);
    TEST_ASSERT_TRUE(next(tx, s, 10000001, frame));
    TEST_ASSERT_EQUAL(1, s.h.seq);
    TEST_ASSERT_EQUAL(0, tx.stats().abandoned);
}

// A rate switch freezes the give-up limits like a stalled peer: nothing is
// abandoned however long the switch takes, and the limits restart afterwards.
static void test_switching_freezes_give_up_limits() {
    ArqTx tx;
    fill_segments(tx, 2);
    Sent s;
    TEST_ASSERT_TRUE(next(tx, s, 0, 1));
    tx.set_switching(true, 10000);
    uint32_t frame = 2;
    for (int64_t t = 100000; t < 5000000; t += 100000, frame++) next(tx, s, t, frame);
    TEST_ASSERT_EQUAL(0, tx.stats().abandoned);
    tx.set_switching(false, 5000000);
    for (int64_t t = 5000000; t <= 6000000; t += 100000, frame++) next(tx, s, t, frame);
    TEST_ASSERT_EQUAL(0, tx.stats().abandoned);                      // 1 s after: still alive
    for (int64_t t = 6100000; t <= 7500000; t += 100000, frame++) next(tx, s, t, frame);
    TEST_ASSERT_TRUE(tx.stats().abandoned >= 1);                     // limits run again
}

static void test_stream_slot_reused_after_full() {
    ArqTx tx;
    fill_segments(tx, ArqTx::kSegments);                 // exactly full, write offset 0
    auto d = bytes(5, 9);
    TEST_ASSERT_FALSE(tx.push_sdu(d.data(), 5));
    Sent s;
    uint32_t frame = 1;
    uint32_t sent = 0;
    while (sent < ArqTx::kSegments) {
        while (next(tx, s, 0, frame)) sent++;
        ack_upto(tx, (uint16_t)sent, frame);
        frame++;
    }
    TEST_ASSERT_TRUE(tx.push_sdu(d.data(), 5));          // lands in the slot of old seg 0
    TEST_ASSERT_TRUE(next(tx, s, 0, frame));
    TEST_ASSERT_EQUAL(ArqTx::kSegments, s.h.seq);
    TEST_ASSERT_EQUAL(0, s.h.sdu_off);
    TEST_ASSERT_EQUAL(5, s.payload[0] | s.payload[1] << 8);
    TEST_ASSERT_EQUAL(0, s.payload[11] | s.payload[12] << 8);   // padding after the record
    // Not acked: it must come back after 3 frames, not be treated as done.
    TEST_ASSERT_TRUE(next(tx, s, 0, frame + 3));
    TEST_ASSERT_EQUAL(ArqTx::kSegments, s.h.seq);
}


static void test_queued_sdus_counts_until_acked() {
    ArqTx tx;
    auto a = bytes(200, 1), b = bytes(10, 2), c = bytes(400, 3);
    TEST_ASSERT_TRUE(tx.push_sdu(a.data(), 200));
    TEST_ASSERT_TRUE(tx.push_sdu(b.data(), 10));
    TEST_ASSERT_TRUE(tx.push_sdu(c.data(), 400));
    TEST_ASSERT_EQUAL(3, tx.queued_sdus());
    Sent s;
    int n = 0;
    while (next(tx, s)) n++;
    TEST_ASSERT_EQUAL(3, tx.queued_sdus());           // in flight
    ack_upto(tx, 2, 1);                               // a and b done, c's head acked
    TEST_ASSERT_EQUAL(1, tx.queued_sdus());
    ack_upto(tx, (uint16_t)n, 1);
    TEST_ASSERT_EQUAL(0, tx.queued_sdus());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_push_rejects_0_and_2049);
    RUN_TEST(test_push_accepts_1_and_2048);
    RUN_TEST(test_segments_fill_payload_no_padding_when_queued);
    RUN_TEST(test_sdu_off_points_at_record_start);
    RUN_TEST(test_small_sdus_share_one_packet);
    RUN_TEST(test_retx_on_sack_gap);
    RUN_TEST(test_retx_after_3_frames_without_coverage);
    RUN_TEST(test_abandon_after_16_tx);
    RUN_TEST(test_abandon_after_2s_age);
    RUN_TEST(test_age_limit_scales_with_frame_length);
    RUN_TEST(test_window_full_blocks_new_data);
    RUN_TEST(test_seq_wraparound_65535_to_0);
    RUN_TEST(test_queue_counts_segment_due_for_timer_retx);
    RUN_TEST(test_stream_full_rejects_without_counting);
    RUN_TEST(test_length_field_never_straddles_segment);
    RUN_TEST(test_peer_stalled_freezes_abandon_and_new_data);
    RUN_TEST(test_stream_slot_reused_after_full);
    RUN_TEST(test_switching_freezes_give_up_limits);
    RUN_TEST(test_queued_sdus_counts_until_acked);
    return UNITY_END();
}
