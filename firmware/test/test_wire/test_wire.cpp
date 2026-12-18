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
    c.step = 2;
    c.burst_us = 80000;
    c.grant_us = 8002;
    c.ack_base = 0xFFF0;
    memset(c.sack, 0xA5, sizeof c.sack);
    c.sack[15] = 0x3C;
    c.discard_to = 0x0102;
    c.queue_pkts = 300;
    c.rssi = -73;
    c.per_q8 = 200;
    c.noise_dbm = -97;
    c.busy_q8 = 33;
    c.crc_strong_q8 = 190;
    c.sw_kind = SwKind::RATE;
    c.sw_arg = 3;
    c.sw_at = 0x0F0E;
    c.survey_chan = 44;
    c.survey_at = 0x1213;
    c.survey_res_chan = 12;
    c.survey_peak_dbm = -81;
    c.survey_avg_dbm = -99;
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
    TEST_ASSERT_EQUAL(c.step, d.step);
    TEST_ASSERT_UINT32_WITHIN(4, c.burst_us, d.burst_us);
    TEST_ASSERT_UINT32_WITHIN(4, c.grant_us, d.grant_us);
    TEST_ASSERT_TRUE(d.grant_us >= c.grant_us);      // rounded up, never short
    TEST_ASSERT_EQUAL_HEX16(c.ack_base, d.ack_base);
    TEST_ASSERT_EQUAL_MEMORY(c.sack, d.sack, 16);
    TEST_ASSERT_EQUAL_HEX16(c.discard_to, d.discard_to);
    TEST_ASSERT_EQUAL(c.queue_pkts, d.queue_pkts);
    TEST_ASSERT_EQUAL(c.rssi, d.rssi);
    TEST_ASSERT_EQUAL(c.per_q8, d.per_q8);
    TEST_ASSERT_EQUAL(c.noise_dbm, d.noise_dbm);
    TEST_ASSERT_EQUAL(c.busy_q8, d.busy_q8);
    TEST_ASSERT_EQUAL(c.crc_strong_q8, d.crc_strong_q8);
    TEST_ASSERT_TRUE(c.sw_kind == d.sw_kind);
    TEST_ASSERT_EQUAL(c.sw_arg, d.sw_arg);
    TEST_ASSERT_EQUAL_HEX16(c.sw_at, d.sw_at);
    TEST_ASSERT_EQUAL(c.survey_chan, d.survey_chan);
    TEST_ASSERT_EQUAL_HEX16(c.survey_at, d.survey_at);
    TEST_ASSERT_EQUAL(c.survey_res_chan, d.survey_res_chan);
    TEST_ASSERT_EQUAL(c.survey_peak_dbm, d.survey_peak_dbm);
    TEST_ASSERT_EQUAL(c.survey_avg_dbm, d.survey_avg_dbm);
    TEST_ASSERT_EQUAL_HEX32(c.mac_lo, d.mac_lo);
    TEST_ASSERT_EQUAL(PktType::CONTROL, pkt_type(out, kCtrlLen));
}

static void test_control_rejects_wrong_len() {
    uint8_t out[kCtrlLen + 1] = {};
    encode_control(sample(), out);
    Control d{};
    TEST_ASSERT_EQUAL(53, kCtrlLen);
    TEST_ASSERT_FALSE(decode_control(out, kCtrlLen - 1, d));
    TEST_ASSERT_FALSE(decode_control(out, kCtrlLen + 1, d));
}

static void test_v1_control_rejected() {
    uint8_t v1[41] = {0x00};               // type CONTROL, old length
    Control c;
    TEST_ASSERT_FALSE(decode_control(v1, 41, c));
    TEST_ASSERT_EQUAL(PktType::CONTROL, pkt_type(v1, 41));   // still classified, so Link counts it as unknown
}

static void test_wrong_version_rejected() {
    Control c{};
    uint8_t b[kCtrlLen];
    encode_control(c, b);
    TEST_ASSERT_EQUAL(kWireVersion, b[1]);
    b[1] = 1;                               // version byte
    TEST_ASSERT_FALSE(decode_control(b, kCtrlLen, c));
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
    RUN_TEST(test_control_rejects_wrong_len);
    RUN_TEST(test_v1_control_rejected);
    RUN_TEST(test_wrong_version_rejected);
    RUN_TEST(test_pkt_type_unknown_for_type_bits_10_11);
    RUN_TEST(test_last_flag_independent_of_type);
    RUN_TEST(test_control_flags_are_independent);
    return UNITY_END();
}
