#pragma once
#include <cstddef>
#include <cstdint>
#include "wire.h"

struct ArqTxStats { uint32_t tx_new, tx_retx, abandoned, sdu_rejected_len, seg_acked; };

// Selective-repeat sender over a byte stream of SDU records
// (len u16 LE | bytes | crc32 LE). Segment k is stream bytes [k*kDataPayload, (k+1)*kDataPayload).
// A record never starts with only one byte left in a segment (a 0 pad byte is
// written instead), and len 0 means "padding to the end of this segment".
class ArqTx {
public:
    static constexpr size_t kSegments = 256;        // stream buffer, in segments
    static constexpr size_t kWindow = 129;          // ack_base + 128-bit SACK
    static constexpr uint32_t kMaxTx = 16;
    static constexpr int64_t kMaxAgeUs = 2000000;
    static constexpr uint32_t kRetxFrames = 3;

    explicit ArqTx(uint16_t first_seq = 0) { reset(first_seq); }
    // False if n is 0 or > 2048 (counted) or the stream has no room (not counted).
    bool push_sdu(const uint8_t* d, uint16_t n);
    size_t free_bytes() const;
    // Retransmissions first, then new data. Header `last` is left false.
    bool next_packet(int64_t now_us, uint32_t frame, uint8_t* out127);
    void on_ack(uint16_t ack_base, const uint8_t sack[16], uint32_t frame);
    // Peer's receive buffer cannot take a full window: no new data, and the
    // abandon limits are frozen until it clears.
    void set_peer_stalled(bool stalled, int64_t now_us);
    // Whether the peer is currently heard. While it is not (outage, re-sync, channel
    // fallback) the abandon limits are frozen too: data waits, it is not dropped.
    void set_peer_heard(bool heard, int64_t now_us);
    // A rate or channel switch is under way: hold the give-up limits like a silent peer.
    void set_switching(bool on, int64_t now_us);
    // Frame length of the current step. The age limit keeps kMaxAgeUs per 20 ms frame
    // (16 attempts fit at any step) and is never below kMaxAgeUs.
    void set_frame_us(uint32_t frame_us);
    uint16_t discard_to() const { return (uint16_t)base_; }
    // Packets the sender wants to send in burst `frame`: new data, segments the
    // peer reported missing, and unacked segments whose retransmit timer has run out.
    uint16_t queue_pkts(uint32_t frame) const;
    void reset(uint16_t first_seq);
    // Peer restarted: renumber everything not yet acknowledged from first_seq and
    // send it again. Returns the SDUs lost (a record whose head was acknowledged).
    uint32_t rebase(uint16_t first_seq);
    // SDUs with bytes still in the buffer (queued, in flight or partly acked).
    uint32_t queued_sdus() const;
    const ArqTxStats& stats() const { return stats_; }

private:
    struct Seg {
        uint8_t tx_count;
        bool acked, needs_retx;
        uint8_t first_rec;
        uint8_t rec_starts;   // records whose len field is in this segment
        uint32_t last_tx_frame;
        int64_t first_tx_us;
    };
    Seg& seg(uint32_t k) { return segs_[k % kSegments]; }
    int64_t max_age_us_ = kMaxAgeUs;
    void put_byte(uint8_t b);
    void open_segment(uint32_t k);
    void ensure_open();
    void advance_base();
    bool base_is_orphan_tail() const;
    void emit(uint32_t k, uint8_t* out);

    uint8_t buf_[kSegments * kDataPayload];
    Seg segs_[kSegments];
    uint32_t base_ = 0;      // oldest segment not yet acked or abandoned
    uint32_t next_new_ = 0;  // next segment never sent
    uint32_t wseg_ = 0;      // write position: segment and offset
    uint32_t woff_ = 0;
    bool wopen_ = false;     // slot of wseg_ initialised for writing
    bool peer_stalled_ = false;
    bool peer_heard_ = true;
    bool switching_ = false;
    bool held() const { return peer_stalled_ || !peer_heard_ || switching_; }
    void hold(bool stalled, bool heard, bool switching, int64_t now_us);
    ArqTxStats stats_{};
};
