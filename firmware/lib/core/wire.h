#pragma once
#include <cstddef>
#include <cstdint>

// Radio packet formats. hdr byte: bits 7..6 type (00 CONTROL, 01 DATA), bit 5 = last in burst.
constexpr size_t kDataPayload = 123;
constexpr size_t kDataLen = 127;
constexpr size_t kCtrlLen = 41;
constexpr uint8_t kSduOffNone = 0xFF;
constexpr uint8_t kChanNone = 0xFF;

enum class PktType { DATA, CONTROL, UNKNOWN };

struct DataHdr {
    bool last;
    uint16_t seq;
    uint8_t sdu_off;   // where the first SDU record starts in the payload, kSduOffNone if none
};

struct Control {
    bool last;
    uint16_t session, frame;
    bool is_master, link_up;
    bool rx_stalled;       // receiver cannot hold a full window: send no new data
    uint16_t burst_us;     // rest of this burst after this packet
    uint16_t grant_us;     // master only: airtime granted to the slave
    uint16_t ack_base;     // next expected seq
    uint8_t sack[16];      // bit i (LSB first) = seq ack_base+1+i received
    uint16_t discard_to;   // sender abandoned everything before this seq
    uint16_t queue_pkts;
    int8_t rssi;           // peer's last burst as seen here
    uint8_t per_q8;        // peer's last burst loss × 256
    uint8_t chan_cmd;      // kChanNone, else MHz − 2400
    uint16_t chan_at;      // frame at which to switch
    uint32_t mac_lo;
};

void encode_data(const DataHdr& h, const uint8_t* payload123, uint8_t* out127);
bool decode_data(const uint8_t* in, size_t n, DataHdr& h, const uint8_t** payload);
void encode_control(const Control& c, uint8_t* out41);
bool decode_control(const uint8_t* in, size_t n, Control& c);
PktType pkt_type(const uint8_t* in, size_t n);
bool pkt_last(const uint8_t* in, size_t n);
