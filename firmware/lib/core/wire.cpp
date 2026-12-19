#include "wire.h"
#include <cstring>
#include "crc16.h"

namespace {
constexpr uint8_t kTypeCtrl = 0x00, kTypeData = 0x40, kLast = 0x20;

struct W {
    uint8_t* p;
    void u8(uint8_t v) { *p++ = v; }
    void u16(uint16_t v) { u8((uint8_t)v); u8((uint8_t)(v >> 8)); }
    void u32(uint32_t v) { u16((uint16_t)v); u16((uint16_t)(v >> 16)); }
};
struct R {
    const uint8_t* p;
    uint8_t u8() { return *p++; }
    uint16_t u16() { uint16_t v = u8(); return (uint16_t)(v | (uint16_t)u8() << 8); }
    uint32_t u32() { uint32_t v = u16(); return v | (uint32_t)u16() << 16; }
};
}  // namespace

PktType pkt_type(const uint8_t* in, size_t n) {
    if (n == 0) return PktType::UNKNOWN;
    switch (in[0] & 0xC0) {
        case kTypeCtrl: return PktType::CONTROL;
        case kTypeData: return PktType::DATA;
        default: return PktType::UNKNOWN;
    }
}

bool pkt_last(const uint8_t* in, size_t n) { return n > 0 && (in[0] & kLast); }

namespace {
void put_crc(uint8_t* pkt, size_t n) {
    const uint16_t c = crc16(pkt, n - kPktCrcLen);
    pkt[n - 2] = (uint8_t)c;
    pkt[n - 1] = (uint8_t)(c >> 8);
}
bool crc_ok(const uint8_t* pkt, size_t n) {
    return n > kPktCrcLen && crc16(pkt, n - kPktCrcLen) == (uint16_t)(pkt[n - 2] | pkt[n - 1] << 8);
}
bool current_shape(const uint8_t* in, size_t n) {
    switch (pkt_type(in, n)) {
        case PktType::DATA: return n == kDataLen;
        case PktType::CONTROL: return n == kCtrlLen && in[1] == kWireVersion;
        default: return false;
    }
}
}  // namespace

void set_pkt_last(uint8_t* pkt, size_t n) {
    pkt[0] |= kLast;
    put_crc(pkt, n);
}

bool pkt_damaged(const uint8_t* in, size_t n) { return current_shape(in, n) && !crc_ok(in, n); }

void encode_data(const DataHdr& h, const uint8_t* payload, uint8_t* out) {
    W w{out};
    w.u8(kTypeData | (h.last ? kLast : 0));
    w.u16(h.seq);
    w.u8(h.sdu_off);
    memcpy(w.p, payload, kDataPayload);
    put_crc(out, kDataLen);
}

bool decode_data(const uint8_t* in, size_t n, DataHdr& h, const uint8_t** payload) {
    if (n != kDataLen || pkt_type(in, n) != PktType::DATA || !crc_ok(in, n)) return false;
    R r{in};
    h.last = r.u8() & kLast;
    h.seq = r.u16();
    h.sdu_off = r.u8();
    *payload = r.p;
    return true;
}

namespace {
uint16_t to_4us(uint32_t us) {
    uint32_t v = (us + 3) / 4;                      // round up: never announce too little
    return (uint16_t)(v > 0xFFFF ? 0xFFFF : v);
}
}  // namespace

void encode_control(const Control& c, uint8_t* out) {
    W w{out};
    w.u8(kTypeCtrl | (c.last ? kLast : 0));
    w.u8(kWireVersion);
    w.u16(c.session);
    w.u16(c.frame);
    w.u8((uint8_t)((c.is_master ? 1 : 0) | (c.link_up ? 2 : 0) | (c.rx_stalled ? 4 : 0)));
    w.u8(c.step);
    w.u16(to_4us(c.burst_us));
    w.u16(to_4us(c.grant_us));
    w.u16(c.ack_base);
    memcpy(w.p, c.sack, 16);
    w.p += 16;
    w.u16(c.discard_to);
    w.u16(c.queue_pkts);
    w.u8((uint8_t)c.rssi);
    w.u8(c.per_q8);
    w.u8((uint8_t)c.noise_dbm);
    w.u8(c.busy_q8);
    w.u8(c.crc_strong_q8);
    w.u8((uint8_t)c.sw_kind);
    w.u8(c.sw_arg);
    w.u16(c.sw_at);
    w.u8(c.survey_chan);
    w.u16(c.survey_at);
    w.u8(c.survey_res_chan);
    w.u8((uint8_t)c.survey_peak_dbm);
    w.u8((uint8_t)c.survey_avg_dbm);
    w.u32(c.mac_lo);
    put_crc(out, kCtrlLen);
}

bool decode_control(const uint8_t* in, size_t n, Control& c) {
    if (n != kCtrlLen || pkt_type(in, n) != PktType::CONTROL || in[1] != kWireVersion || !crc_ok(in, n))
        return false;
    R r{in};
    c.last = r.u8() & kLast;
    r.u8();
    c.session = r.u16();
    c.frame = r.u16();
    uint8_t f = r.u8();
    c.is_master = f & 1;
    c.link_up = f & 2;
    c.rx_stalled = f & 4;
    c.step = r.u8();
    c.burst_us = (uint32_t)r.u16() * 4;
    c.grant_us = (uint32_t)r.u16() * 4;
    c.ack_base = r.u16();
    memcpy(c.sack, r.p, 16);
    r.p += 16;
    c.discard_to = r.u16();
    c.queue_pkts = r.u16();
    c.rssi = (int8_t)r.u8();
    c.per_q8 = r.u8();
    c.noise_dbm = (int8_t)r.u8();
    c.busy_q8 = r.u8();
    c.crc_strong_q8 = r.u8();
    uint8_t k = r.u8();
    c.sw_kind = k <= 2 ? (SwKind)k : SwKind::NONE;
    c.sw_arg = r.u8();
    c.sw_at = r.u16();
    c.survey_chan = r.u8();
    c.survey_at = r.u16();
    c.survey_res_chan = r.u8();
    c.survey_peak_dbm = (int8_t)r.u8();
    c.survey_avg_dbm = (int8_t)r.u8();
    c.mac_lo = r.u32();
    return true;
}
