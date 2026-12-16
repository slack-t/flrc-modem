#pragma once
#include <cstddef>
#include <cstdint>
#include "arq_rx.h"
#include "arq_tx.h"
#include "mac.h"
#include "radio_port.h"
#include "stats.h"

// Glue between the radio, the TDD MAC and the ARQ. Portable: the firmware's link
// task and the host simulation drive it the same way.
class Link {
public:
    using Clock = int64_t (*)(void* ctx);

    Link(RadioPort& radio, Role role, uint32_t mac_lo, uint16_t session, SduSink sink, void* ctx,
         MacTiming t = {});
    // The clock is read after each (blocking) burst to timestamp its end.
    void set_clock(Clock c, void* ctx) { clock_ = c; clock_ctx_ = ctx; }
    bool submit_sdu(const uint8_t* d, uint16_t n) { return tx_.push_sdu(d, n); }
    size_t tx_free_bytes() const { return tx_.free_bytes(); }
    void on_radio_event(int64_t now_us);   // drains read_rx
    void on_tick(int64_t now_us);
    int64_t next_deadline_us() const { return mac_.next_deadline_us(); }
    void fill_stats(Stats& s) const;
    // Non-counter state as "key=value ..." for STATS replies.
    size_t format_state(char* out, size_t cap) const;
    const Mac& mac() const { return mac_; }

private:
    void handle_control(const Control& c, const RxPacket& p);
    void close_peer_burst();
    void send_burst(const MacAction& a, int64_t now_us);

    RadioPort& radio_;
    Mac mac_;
    ArqTx tx_;
    ArqRx rx_;
    Clock clock_ = nullptr;
    void* clock_ctx_ = nullptr;
    uint32_t bursts_ = 0;            // our bursts so far: the ARQ's frame counter
    // Quality of the peer's current burst.
    uint32_t peer_expected_ = 0, peer_got_ = 0;
    int8_t peer_rssi_ = 0;
    uint8_t peer_per_q8_ = 0;        // loss of the peer's last complete burst
    uint8_t my_per_q8_ = 0;          // what the peer reports about our bursts
    uint32_t peer_restart_ = 0, ctrl_rx_ = 0, data_rx_ = 0, pkt_unknown_ = 0, peer_lost_ = 0;
};
