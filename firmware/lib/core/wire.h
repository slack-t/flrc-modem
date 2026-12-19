#pragma once
#include <cstddef>
#include <cstdint>

// Radio packet formats. hdr byte: bits 7..6 type (00 CONTROL, 01 DATA), bit 5 = last in burst.
// Every packet ends in a CRC-16 (LE) over all bytes before it. The radio's own CRC is
// checked before the driver reads the RX buffer, and in continuous RX the next packet
// can overwrite that buffer during a late read (bench 2026-12-19): this one is checked
// after the read, so a torn or damaged packet is dropped like a lost one.
constexpr size_t kPktCrcLen = 2;
constexpr size_t kDataPayload = 121;
constexpr size_t kDataLen = 127;      // hdr 4 + payload 121 + crc 2
constexpr size_t kCtrlLen = 55;
constexpr uint8_t kWireVersion = 3;   // control byte 1; other versions are not decoded
constexpr uint8_t kSduOffNone = 0xFF;
constexpr uint8_t kChanNone = 0xFF;

enum class PktType { DATA, CONTROL, UNKNOWN };
enum class SwKind : uint8_t { NONE = 0, CHANNEL = 1, RATE = 2 };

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
    uint8_t step;          // sender's current rate step
    uint32_t burst_us;     // rest of this burst after this packet (4 µs units on air)
    uint32_t grant_us;     // master only: airtime granted to the slave (4 µs units on air)
    uint16_t ack_base;     // next expected seq
    uint8_t sack[16];      // bit i (LSB first) = seq ack_base+1+i received
    uint16_t discard_to;   // sender abandoned everything before this seq
    uint16_t queue_pkts;
    int8_t rssi;           // peer's last burst as seen here
    uint8_t per_q8;        // peer's last burst loss × 256
    int8_t noise_dbm;      // sender's noise floor on the current channel
    uint8_t busy_q8;       // sender's busy fraction on the current channel × 256
    uint8_t crc_strong_q8; // of the peer's packets lost here: share that were CRC failures at strong RSSI
    SwKind sw_kind;        // pending switch (master: announce, slave: echo)
    uint8_t sw_arg;        // CHANNEL: MHz − 2400, RATE: step
    uint16_t sw_at;        // frame at which to switch
    uint8_t survey_chan;   // master: survey slot channel (MHz − 2400), kChanNone = none
    uint16_t survey_at;    // master: frame of the survey slot
    uint8_t survey_res_chan;               // slave: last survey result channel, kChanNone = none
    int8_t survey_peak_dbm, survey_avg_dbm;
    uint32_t mac_lo;
};

void encode_data(const DataHdr& h, const uint8_t* payload123, uint8_t* out127);
bool decode_data(const uint8_t* in, size_t n, DataHdr& h, const uint8_t** payload);
void encode_control(const Control& c, uint8_t* out55);
bool decode_control(const uint8_t* in, size_t n, Control& c);
PktType pkt_type(const uint8_t* in, size_t n);
// A packet of this version's shape (type, length, control version byte) whose CRC-16
// fails: damaged after the radio checked it. Other packets (old versions, unknown) are not.
bool pkt_damaged(const uint8_t* in, size_t n);
bool pkt_last(const uint8_t* in, size_t n);
// Sets the last-in-burst flag of an encoded packet and updates its CRC-16.
void set_pkt_last(uint8_t* pkt, size_t n);
