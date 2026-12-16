#include <unity.h>
#include <cstring>
#include "wire.h"

void setUp() {}
void tearDown() {}

static void test_data_roundtrip() {
    uint8_t payload[kDataPayload], out[kDataLen];
    for (size_t i = 0; i < kDataPayload; i++) payload[i] = (uint8_t)(i * 3 + 1);
    DataHdr h{true, 0xBEEF, 17};
    encode_data(h, payload, out);
    DataHdr g{};
    const uint8_t* p = nullptr;
    TEST_ASSERT_TRUE(decode_data(out, kDataLen, g, &p));
    TEST_ASSERT_TRUE(g.last);
    TEST_ASSERT_EQUAL_HEX16(0xBEEF, g.seq);
    TEST_ASSERT_EQUAL(17, g.sdu_off);
    TEST_ASSERT_EQUAL_MEMORY(payload, p, kDataPayload);
    TEST_ASSERT_EQUAL(PktType::DATA, pkt_type(out, kDataLen));
}

static void test_data_rejects_wrong_len() {
    uint8_t payload[kDataPayload] = {}, out[kDataLen + 1] = {};
    encode_data(DataHdr{false, 1, 0xFF}, payload, out);
    DataHdr g{};
    const uint8_t* p;
    TEST_ASSERT_FALSE(decode_data(out, 126, g, &p));
    TEST_ASSERT_FALSE(decode_data(out, 128, g, &p));
}

static Control sample() {
    Control c{};
    c.last = true;
    c.session = 0x1234;
    c.frame = 0xABCD;
    c.is_master = true;
    c.link_up = true;
    c.rx_stalled = true;
    c.burst_us = 19000;
    c.grant_us = 8000;
    c.ack_base = 0xFFF0;
    memset(c.sack, 0xA5, sizeof c.sack);
    c.sack[15] = 0x3C;
    c.discard_to = 0x0102;
    c.queue_pkts = 300;
    c.rssi = -73;
    c.per_q8 = 200;
    c.chan_cmd = 60;
    c.chan_at = 0x0F0E;
    c.mac_lo = 0xDEADBEEF;
    return c;
}

static void test_control_roundtrip_all_fields() {
    Control c = sample();
    uint8_t out[kCtrlLen];
    encode_control(c, out);
    Control d{};
    TEST_ASSERT_TRUE(decode_control(out, kCtrlLen, d));
    TEST_ASSERT_EQUAL(c.last, d.last);
    TEST_ASSERT_EQUAL_HEX16(c.session, d.session);
    TEST_ASSERT_EQUAL_HEX16(c.frame, d.frame);
    TEST_ASSERT_EQUAL(c.is_master, d.is_master);
    TEST_ASSERT_EQUAL(c.link_up, d.link_up);
    TEST_ASSERT_EQUAL(c.rx_stalled, d.rx_stalled);
    TEST_ASSERT_EQUAL(c.burst_us, d.burst_us);
    TEST_ASSERT_EQUAL(c.grant_us, d.grant_us);
    TEST_ASSERT_EQUAL_HEX16(c.ack_base, d.ack_base);
    TEST_ASSERT_EQUAL_MEMORY(c.sack, d.sack, 16);
    TEST_ASSERT_EQUAL_HEX16(c.discard_to, d.discard_to);
    TEST_ASSERT_EQUAL(c.queue_pkts, d.queue_pkts);
    TEST_ASSERT_EQUAL(c.rssi, d.rssi);
    TEST_ASSERT_EQUAL(c.per_q8, d.per_q8);
    TEST_ASSERT_EQUAL(c.chan_cmd, d.chan_cmd);
    TEST_ASSERT_EQUAL_HEX16(c.chan_at, d.chan_at);
    TEST_ASSERT_EQUAL_HEX32(c.mac_lo, d.mac_lo);
    TEST_ASSERT_EQUAL(PktType::CONTROL, pkt_type(out, kCtrlLen));
}

static void test_control_rejects_40_and_42() {
    uint8_t out[kCtrlLen + 1] = {};
    encode_control(sample(), out);
    Control d{};
    TEST_ASSERT_FALSE(decode_control(out, 40, d));
    TEST_ASSERT_FALSE(decode_control(out, 42, d));
}

static void test_pkt_type_unknown_for_type_bits_10_11() {
    uint8_t p[kDataLen] = {};
    p[0] = 0x80;
    TEST_ASSERT_EQUAL(PktType::UNKNOWN, pkt_type(p, kDataLen));
    p[0] = 0xC0;
    TEST_ASSERT_EQUAL(PktType::UNKNOWN, pkt_type(p, kDataLen));
    TEST_ASSERT_EQUAL(PktType::UNKNOWN, pkt_type(p, 0));
}

static void test_last_flag_independent_of_type() {
    uint8_t payload[kDataPayload] = {}, d[kDataLen], c[kCtrlLen];
    encode_data(DataHdr{false, 5, 0}, payload, d);
    Control ctl = sample();
    ctl.last = false;
    encode_control(ctl, c);
    TEST_ASSERT_EQUAL(PktType::DATA, pkt_type(d, kDataLen));
    TEST_ASSERT_EQUAL(PktType::CONTROL, pkt_type(c, kCtrlLen));
    TEST_ASSERT_FALSE(pkt_last(d, kDataLen));
    TEST_ASSERT_FALSE(pkt_last(c, kCtrlLen));
    encode_data(DataHdr{true, 5, 0}, payload, d);
    TEST_ASSERT_TRUE(pkt_last(d, kDataLen));
}

static void test_control_flags_are_independent() {
    Control c = sample();
    c.is_master = false; c.link_up = false; c.rx_stalled = true;
    uint8_t out[kCtrlLen];
    encode_control(c, out);
    Control d{};
    TEST_ASSERT_TRUE(decode_control(out, kCtrlLen, d));
    TEST_ASSERT_FALSE(d.is_master);
    TEST_ASSERT_FALSE(d.link_up);
    TEST_ASSERT_TRUE(d.rx_stalled);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_data_roundtrip);
    RUN_TEST(test_data_rejects_wrong_len);
    RUN_TEST(test_control_roundtrip_all_fields);
    RUN_TEST(test_control_rejects_40_and_42);
    RUN_TEST(test_pkt_type_unknown_for_type_bits_10_11);
    RUN_TEST(test_last_flag_independent_of_type);
    RUN_TEST(test_control_flags_are_independent);
    return UNITY_END();
}
