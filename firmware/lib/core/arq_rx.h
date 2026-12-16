#pragma once
#include <cstddef>
#include <cstdint>
#include "wire.h"

// Returns false when there is no room; delivery stops and is retried on pump().
using SduSink = bool (*)(void* ctx, const uint8_t* d, uint16_t n);

struct ArqRxStats {
    uint32_t rx_seg, rx_dup, rx_out_of_window, sdu_delivered, sdu_crc_fail, resync;
    uint64_t bytes_delivered;
};

// Selective-repeat receiver: stores segments in a reorder ring, walks the SDU
// record stream in order and delivers SDUs whose CRC32 checks. A segment is
// acknowledged only once stored; nothing is freed before its SDUs are delivered.
class ArqRx {
public:
    static constexpr uint32_t kSlots = 256;
    static constexpr uint32_t kWindow = 129;     // must match ArqTx::kWindow

    ArqRx(SduSink sink, void* ctx) : sink_(sink), ctx_(ctx) { reset(); }
    void on_data(const DataHdr& h, const uint8_t* payload123);
    void on_discard_to(uint16_t seq);
    void pump();
    void fill_ack(uint16_t& ack_base, uint8_t sack[16]) const;
    // Fewer free slots than a full window: the sender must stop sending new data.
    bool stalled() const { return (ack_ - deliver_) + kWindow > kSlots; }
    void reset();
    // Peer restarted: hand complete records to the sink while it takes them, count
    // the rest (returned), then start over at seq 0.
    uint32_t restart();
    const ArqRxStats& stats() const { return stats_; }

private:
    struct Slot { bool present, skipped; uint8_t sdu_off; uint8_t data[kDataPayload]; };
    Slot& slot(uint32_t k) { return slots_[k % kSlots]; }
    const Slot& slot(uint32_t k) const { return slots_[k % kSlots]; }
    void lose_sync(bool count);
    void free_segment();

    SduSink sink_;
    void* ctx_;
    Slot slots_[kSlots];
    uint32_t deliver_ = 0;  // segment the parser is in; all before it are freed
    uint32_t ack_ = 0;      // next expected: everything in [deliver_, ack_) is present or skipped
    uint32_t poff_ = 0;     // parser offset inside segment deliver_
    bool synced_ = false;
    bool in_record_ = false;
    bool pending_ = false;  // complete record waiting for the sink
    uint16_t rec_len_ = 0;
    uint32_t rec_got_ = 0;  // bytes of len+payload+crc collected (after the len field)
    uint8_t rec_[2048 + 4];
    ArqRxStats stats_{};
};
